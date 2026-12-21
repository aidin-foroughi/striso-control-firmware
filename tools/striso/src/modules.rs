//! Engine modules: install-modules (the console's Stci, Stco, Stce, Stcv; doc/install_modules.md).
//!
//! A guarded one-shot install of engine packages (.awvapkg) into the board's module slots. Before
//! it writes anything it checks every package (its checksums, the board's image in it, its ABI and
//! sizes against the board's slot limits), that the board runs the strisy-plus-modules image (no
//! awva engine built in), and what each slot will hold; it writes only with --yes and a firmware
//! backup. The board picks the slot itself (module_store.cpp: the slot that holds the same engine,
//! else the first empty or unfinished one); the plan predicts it and the install is stopped if the
//! board takes another. Each package is checked on the way in (the board's running crc32 of what it
//! got against the package's own) and after it (the board's reply, then its slot listing: Stco reads
//! the slot back and checks its image's crc). The first failure stops the run. New modules run from
//! the next boot: then `install-modules <dir> --verify` reads the slots, the engines and the voice
//! list.
use std::collections::BTreeMap;
use std::path::{Path, PathBuf};
use std::sync::LazyLock;
use std::time::Duration;

use awva_package as pkg;
use regex::Regex;
use striso_proto::modules::{
	ModuleLine, ModuleSlot, SlotLimits, SlotState, crc32, module_install_head, parse_module_line, parse_module_slots,
};
use striso_proto::protocol::parse_voice_line;

use crate::error::{Error, Result};
use crate::link::{Link, latin1};
use striso_proto::client::ClientError;

/// The board's image tag (armv7e-m, FPv5-D16, soft-float calling).
pub const BOARD_TAG: &str = pkg::BOARD_TAG;
/// The order of the old image's voice list with every engine built in (strisy, then va ...
/// clarinet), then reed and sine: slots 0..9 on an empty board.
pub const DEFAULT_ORDER: [&str; 10] = ["va", "modal", "bowed", "wind", "ep", "brass", "accordion", "clarinet", "reed", "sine"];

/// What happens after a stopped install (`slot`: the one it went to, and what that held before).
pub fn install_recovery(why: &str, slot: Option<i32>, was: Option<&ModuleSlot>) -> String {
	let lost = match (slot, was) {
		(Some(k), Some(w)) if matches!(w.state, SlotState::Ok | SlotState::Disabled) => format!(
			" Slot {k} held {} {}: if the stop came after its erase (program failed, read-back crc, erase failed), that module is gone and the slot lists as 'partial'.",
			w.id.as_deref().unwrap_or("-"),
			w.version.as_deref().unwrap_or("-")
		),
		_ => String::new(),
	};
	let sector = if why.contains("erase failed") {
		" Its sector's other two slots are programmed back from RAM after an erase; one that couldn't be is retired and lists as 'partial'."
	} else {
		""
	};
	format!(
		"recovery: nothing else was written.{lost}{sector} A slot whose install stopped lists as 'partial' (or 'disabled: ...') and is never run; the other slots keep their modules. Fix the cause and run the same command again: it replaces a slot that holds the same engine and fills partial ones first."
	)
}

/// A firmware backup that stands for this board's bank 2, which an install erases: CURRENT.UF2 of
/// the board's drive (every byte of bank 2: the preset store, the slots, the devspec), of the
/// firmware the board runs (its version exactly) and of this board (the devspec's UID is the one
/// StcV reports). Ok: the backup's version.
pub fn check_backup(data: &[u8], stcv: &str) -> Result<String> {
	use crate::uf2::{FLASH_END, PRESETS_START, SETTINGS_START};
	let refused = |s: &str| Error::Refused(s.into());
	let version = crate::uf2::uf2_version(data).ok_or_else(|| refused("it isn't a firmware UF2 (no version in it)"))?;
	let board = striso_proto::protocol::parse_version(stcv);
	if version != board.fw {
		return Err(Error::Refused(format!(
			"the backup is {version}, the board runs {}",
			if board.fw.is_empty() { "?" } else { &board.fw }
		)));
	}
	let bank2 = crate::uf2::flash_range(data, PRESETS_START, FLASH_END).ok_or_else(|| {
		refused("it doesn't hold all of bank 2 (0x08100000-0x08200000): back the board up with striso backup (its CURRENT.UF2)")
	})?;
	let d = &bank2[(SETTINGS_START - PRESETS_START) as usize..];
	let uid = |i: usize| u32::from_le_bytes([d[4 * i], d[4 * i + 1], d[4 * i + 2], d[4 * i + 3]]);
	let backup_uid = format!("{:08X}{:08X}{:08X}", uid(2), uid(1), uid(0));
	let board_uid = board.line.split_whitespace().nth(1).unwrap_or("");
	if !backup_uid.eq_ignore_ascii_case(board_uid) {
		return Err(Error::Refused(format!(
			"the backup is of the board {backup_uid}, this one is {}",
			if board_uid.is_empty() { "?" } else { board_uid }
		)));
	}
	Ok(version)
}

/// An engine package's checked fields.
#[derive(Clone, Debug)]
pub struct Package {
	pub id: String,
	pub version: String,
	pub abi: u32,
	pub image_size: u32,
	pub hot: u32,
	pub stream: u32,
	pub bulk: u32,
	pub stack: u32,
	pub max_voices: i32,
	/// The manifest's presets (None: it doesn't say).
	pub presets: Option<usize>,
	pub bytes: Vec<u8>,
	pub path: PathBuf,
}

/// The largest image a board's slot holds (src/synth/module_host.hpp kSlotImage).
const SLOT_IMAGE: u32 = 43360;

/// Reads and checks an engine package with awva's package crate (the format's one reader, the
/// board's checks in the board's words: nsc/package.h is its C++ side): the container, every
/// section's crc and the manifest (Package::parse), then the image for `tag` (Package::image): its
/// module header against the board (integrity, ABI, architecture, float ABI, entry, channels, the
/// image against a slot), its payload's crc and its relocation list. Err names what is wrong.
pub fn read_package(path: &Path, tag: &str) -> Result<Package> {
	let data = std::fs::read(path).map_err(Error::file(path))?;
	parse_package(data, tag, path)
}

/// The target a package's image is checked against: the board's (or a virtual board's PC image:
/// its tag is its arch); the board's other limits come with its slot listing (Stco), checked by
/// the plan.
fn target(tag: &str) -> pkg::Target {
	if tag == BOARD_TAG {
		pkg::Target {
			tag: tag.into(),
			arch: "armv7em".into(),
			fpu: "fpv5-d16".into(),
			float_abi: "softfp".into(),
			hot_max: u32::MAX,
			stream_max: u32::MAX,
			bulk_max: u32::MAX,
			stack_max: u32::MAX,
			voices: 1,
			image_max: SLOT_IMAGE,
		}
	} else {
		pkg::Target::pc(tag)
	}
}

/// [`read_package`] of its bytes; Err: Refused, with awva-package's words.
pub fn parse_package(data: Vec<u8>, tag: &str, path: &Path) -> Result<Package> {
	let p = pkg::Package::parse(&data).map_err(|e| Error::Refused(e.to_string()))?;
	let image = p.image(&target(tag)).map_err(|e| match e {
		pkg::Error::NoImage(t) => Error::Refused(format!("no image for this board ({t})")),
		e => Error::Refused(e.to_string()),
	})?;
	let presets = match p.manifest().get("presets") {
		Some(pkg::json::Value::Arr(a)) => Some(a.len()),
		_ => None,
	};
	let h = image.header;
	let image_size = image.code.len() as u32; // (a checked package's: its sizes are u32s)
	Ok(Package {
		id: h.id,
		version: h.version,
		abi: h.abi,
		image_size,
		stack: h.stack_bytes,
		hot: h.hot_bytes,
		stream: h.stream_bytes,
		bulk: h.bulk_bytes,
		max_voices: h.max_voices,
		presets,
		bytes: data,
		path: path.to_path_buf(),
	})
}

/// Stco: the slot limits and the slots by number (striso-proto's ModuleSlots); None: no slot
/// listing (a firmware without a module store).
pub fn parse_slots(reply: &str) -> Option<(SlotLimits, BTreeMap<i32, ModuleSlot>)> {
	let lines: Vec<&str> = reply.lines().map(str::trim).filter(|l| !l.is_empty()).collect();
	let m = parse_module_slots(&lines)?;
	Some((m.limits, m.slots.into_iter().map(|s| (s.slot, s)).collect()))
}

/// The limits as Stco's first line says them.
pub fn limits_text(l: &SlotLimits) -> String {
	format!("hot {} stream {} bulk {} stack {} voices {} abi {} image {}", l.hot, l.stream, l.bulk, l.stack, l.voices, l.abi, l.image)
}

/// A loaded engine module as Stce lists it.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Engine {
	pub id: String,
	pub slot: i32,
	pub first: i32,
	pub entries: i32,
}

/// Stce: the loaded engines, and the error lines (a slot that did not load, and why).
pub fn parse_engines(reply: &str) -> (Vec<Engine>, Vec<String>) {
	static OK: LazyLock<Regex> = LazyLock::new(|| Regex::new(r"^e ok (\d+) (\d+) \S+ (\S+) slot(\d+)").expect("a regex"));
	let (mut ok, mut err) = (Vec::new(), Vec::new());
	for line in reply.lines() {
		let l = line.trim();
		if let Some(m) = OK.captures(l) {
			ok.push(Engine {
				id: m[3].to_string(),
				slot: m[4].parse().unwrap_or(-1),
				first: m[1].parse().unwrap_or(0),
				entries: m[2].parse().unwrap_or(0),
			});
		} else if l.starts_with("e err") {
			err.push(l.to_string());
		}
	}
	(ok, err)
}

/// Whether a slot's reason says its module faulted when it ran (the fault handler's mark: it is
/// never run again until a new install replaces it).
pub fn faulted(s: &ModuleSlot) -> bool {
	s.state == SlotState::Disabled && s.reason.as_deref().is_some_and(|r| r.starts_with("faulted"))
}

/// A slot as the plan prints it.
pub fn slot_text(s: &ModuleSlot) -> String {
	match s.state {
		SlotState::Empty | SlotState::Partial => s.state.name().into(),
		_ => {
			let reason = s.reason.as_deref().filter(|r| !r.is_empty()).map_or(String::new(), |r| format!(" {r}"));
			format!("{} {} {}{reason}", s.id.as_deref().unwrap_or("-"), s.version.as_deref().unwrap_or("-"), s.state.name())
		}
	}
}

/// The slots each package goes into, as the board's installer picks them one after another
/// (module_store.cpp start_image): the slot of the same engine, else the first empty or partial
/// one. (package, slot, what the slot holds now).
pub fn predict_slots<'a>(slots: &BTreeMap<i32, ModuleSlot>, pkgs: &'a [Package]) -> Vec<(&'a Package, Option<i32>, Option<ModuleSlot>)> {
	let mut held = slots.clone();
	let mut plan = Vec::new();
	for p in pkgs {
		let same = held
			.iter()
			.filter(|(_, s)| matches!(s.state, SlotState::Ok | SlotState::Disabled) && s.id.as_deref() == Some(&p.id))
			.map(|(k, _)| *k)
			.next();
		let pick = same.or_else(|| held.iter().find(|(_, s)| matches!(s.state, SlotState::Empty | SlotState::Partial)).map(|(k, _)| *k));
		plan.push((p, pick, pick.and_then(|k| held.get(&k).cloned())));
		if let Some(k) = pick {
			held.insert(
				k,
				ModuleSlot {
					slot: k,
					state: SlotState::Ok,
					id: Some(p.id.clone()),
					version: Some(p.version.clone()),
					abi: Some(p.abi as i32),
					bytes: Some(i64::from(p.image_size)),
					reason: None,
				},
			);
		}
	}
	plan
}

/// What in a package the board refuses (its slot limits, Stco's first line); empty if nothing.
pub fn check_fits(p: &Package, l: &SlotLimits) -> Vec<String> {
	let mut why = Vec::new();
	if p.abi != l.abi {
		why.push(format!("ABI {}, the board's is {}", p.abi, l.abi));
	}
	for (v, name, max) in [
		(p.image_size, "image", l.image),
		(p.hot, "hot", l.hot),
		(p.stream, "stream", l.stream),
		(p.bulk, "bulk", l.bulk),
		(p.stack, "stack", l.stack),
	] {
		if v > max {
			why.push(format!("{name} {v} over the board's {max}"));
		}
	}
	if i64::from(p.max_voices) < i64::from(l.voices) {
		why.push(format!("{} voices, the board plays {}", p.max_voices, l.voices));
	}
	why
}

/// The complete lines of `text` from `*seen` on (a line ends in '\n').
fn new_lines<'a>(text: &'a str, seen: &mut usize) -> Vec<&'a str> {
	let mut out = Vec::new();
	while let Some(i) = text[*seen..].find('\n') {
		out.push(text[*seen..*seen + i].trim());
		*seen += i + 1;
	}
	out
}

/// Stci of one package, with its checks on the way and after. Err: why it stopped.
pub fn install_one(link: &mut dyn Link, p: &Package, slot: Option<i32>, out: &mut dyn std::io::Write) -> Result<()> {
	const STCI: &str = "Stci";
	let data = &p.bytes;
	link.write(&module_install_head(data.len()))?;
	let (mut text, mut seen) = (String::new(), 0usize);
	let (mut begun, mut refused) = (false, None::<String>);
	let t0 = link.clock();
	while link.clock() - t0 < Duration::from_secs(5) && !begun && refused.is_none() {
		text += &latin1(&link.read(Duration::from_millis(250)));
		for l in new_lines(&text, &mut seen) {
			match parse_module_line(l) {
				Some(ModuleLine::Begin(_)) => begun = true,
				Some(ModuleLine::Error(e)) => refused = Some(e.reason),
				_ => {}
			}
		}
	}
	if !begun {
		// (the board takes the announced bytes whatever it answers: in step again)
		let _ = link.write(data);
		link.read(Duration::from_secs(1));
		return Err(match refused {
			Some(why) => Error::board_refused(STCI, why),
			None if text.trim().is_empty() => Error::no_reply(STCI),
			None => Error::malformed(STCI, format!("{:?}", text.trim())),
		});
	}
	// the package, 4 KB at a time (all of it after an "m err" too: the board drops the rest; but not
	// after "m err timeout": the board took the stream as ended and would read the rest as commands)
	let mut end: Option<ModuleLine> = None;
	let mut progress = Vec::new();
	let mut take = |text: &str, seen: &mut usize, end: &mut Option<ModuleLine>| {
		for l in new_lines(text, seen) {
			match parse_module_line(l) {
				Some(ModuleLine::Progress(g)) => progress.push(g),
				Some(m @ (ModuleLine::Done(_) | ModuleLine::Error(_))) if end.is_none() => *end = Some(m),
				_ => {}
			}
		}
	};
	for piece in data.chunks(4096) {
		link.write(piece)?;
		text += &latin1(&link.read(Duration::from_millis(50)));
		take(&text, &mut seen, &mut end);
		if matches!(&end, Some(ModuleLine::Error(e)) if e.reason.starts_with("timeout")) {
			break;
		}
	}
	// the end: every byte checked (m write), the slot's sector erased (its neighbours staged and
	// written back) and the image written
	let t1 = link.clock();
	while end.is_none() && link.clock() - t1 < Duration::from_secs(60) {
		text += &latin1(&link.read(Duration::from_millis(500)));
		take(&text, &mut seen, &mut end);
	}
	if let Some(ModuleLine::Error(e)) = &end {
		return Err(Error::board_refused(STCI, e.reason.clone()));
	}
	// the board's crc32 of what it got, at every 4 KB boundary before the last byte (its hex is
	// upper case: chprintf's)
	for g in &progress {
		let n = g.bytes.clamp(0, data.len() as i64) as usize;
		let want = crc32(data, 0, 0, Some(n));
		if g.bytes as usize > data.len() || g.crc != want {
			return Err(Error::Failed(format!(
				"the board's crc32 of its first {} bytes is {:08X}, the package's {want:08X}",
				g.bytes, g.crc
			)));
		}
	}
	let tail = || {
		let t = text.trim();
		format!("{:?}", &t[t.floor_char_boundary(t.len().saturating_sub(200))..])
	};
	let Some(ModuleLine::Done(done)) = end else {
		return Err(Error::malformed(STCI, format!("no answer after the package: {}", tail())));
	};
	let steps = (data.len() - 1) / 4096;
	if progress.len() != steps {
		return Err(Error::malformed(STCI, format!("the board reported {} crc32s of the {steps} 4 KB steps: {}", progress.len(), tail())));
	}
	if (done.id.as_str(), done.version.as_str(), done.abi) != (p.id.as_str(), p.version.as_str(), p.abi as i32) {
		return Err(Error::Failed(format!(
			"the board installed {} {} ABI {}, the package is {} {} ABI {}",
			done.id, done.version, done.abi, p.id, p.version, p.abi
		)));
	}
	if let Some(k) = slot
		&& done.slot != k
	{
		return Err(Error::Failed(format!("the board took slot {}, the plan said {k}", done.slot)));
	}
	// read back: the slot as the board lists it now (Stco inspects it: its header, record, image crc)
	let slots = parse_slots(&link.command(b"o", Duration::from_secs(1))).map(|(_, s)| s).unwrap_or_default();
	let s = slots.get(&done.slot);
	let ok = s.is_some_and(|s| {
		s.state == SlotState::Ok
			&& s.id.as_deref() == Some(&p.id)
			&& s.version.as_deref() == Some(&p.version)
			&& s.abi == Some(p.abi as i32)
			&& s.bytes == Some(i64::from(p.image_size))
	});
	if !ok {
		let now = s.map_or("not listed".into(), slot_text);
		return Err(Error::Failed(format!("slot {} lists as {now} after the install, not {} {} ok", done.slot, p.id, p.version)));
	}
	let _ = writeln!(
		out,
		"  slot {:2}: {} {} ok ({} bytes, crc checked on the way, slot read back ok)",
		done.slot,
		p.id,
		p.version,
		data.len()
	);
	Ok(())
}

/// After a boot: every package's engine is in its slot (Stco ok), loaded (Stce ok, with its
/// entries) and in the voice list (Stcv). The problems (empty when none).
pub fn verify_installed(link: &mut dyn Link, pkgs: &[Package], out: &mut dyn std::io::Write) -> Vec<String> {
	let mut bad = Vec::new();
	let slots = parse_slots(&link.command(b"o", Duration::from_secs(1))).map(|(_, s)| s).unwrap_or_default();
	let (engines, errs) = parse_engines(&link.command(b"e", Duration::from_secs(1)));
	let voices: Vec<_> = link.command(b"v", Duration::from_secs(1)).lines().filter_map(parse_voice_line).collect();
	for p in pkgs {
		let held = slots.values().find(|s| s.id.as_deref() == Some(&p.id));
		let Some(s) = held.filter(|s| s.state == SlotState::Ok && s.version.as_deref() == Some(&p.version)) else {
			let what = match held {
				Some(s) if faulted(s) => {
					format!("slot {} is {}: its module faulted when it ran; install it again to replace it", s.slot, slot_text(s))
				}
				Some(s) => format!("slot {} is {}", s.slot, slot_text(s)),
				None => "slot - is not there".into(),
			};
			bad.push(format!("{}: {what}", p.id));
			continue;
		};
		let Some(e) = engines.iter().find(|e| e.id == p.id) else {
			let why = if errs.is_empty() { "no line".to_string() } else { errs.join("; ") };
			bad.push(format!("{}: in slot {} but not loaded (Stce: {why}; power-cycle the board after an install)", p.id, s.slot));
			continue;
		};
		let n = voices.iter().filter(|v| v.engine == p.id).count() as i32;
		if n != e.entries || p.presets.is_some_and(|k| e.entries != (k as i32).max(1)) {
			let presets = p.presets.map_or(String::new(), |k| format!(", the package has {k} presets"));
			bad.push(format!("{}: {} entries loaded, {n} in the voice list{presets}", p.id, e.entries));
			continue;
		}
		let _ =
			writeln!(out, "  {:10} slot {:2} {}: loaded, voice entries {}..{}", p.id, s.slot, p.version, e.first, e.first + e.entries - 1);
	}
	bad.extend(errs.iter().map(|l| format!("the board: {l}")));
	bad
}

/// install-modules' options.
#[derive(Clone, Debug, Default)]
pub struct InstallOptions {
	pub dir: PathBuf,
	pub order: Option<Vec<String>>,
	pub dry_run: bool,
	pub verify: bool,
	pub yes: bool,
	pub backup: Option<PathBuf>,
	pub backup_done: bool,
	/// The packages' image tag (the board's, or this PC's for the virtual board).
	pub tag: String,
	/// On the virtual board: no firmware backup is needed.
	pub virtual_board: bool,
}

/// The packages of `o.dir` in the install's order, each checked (no board needed). Err: Refused.
pub fn load_packages(o: &InstallOptions, out: &mut dyn std::io::Write) -> Result<Vec<Package>> {
	let order: Vec<String> = o.order.clone().unwrap_or_else(|| DEFAULT_ORDER.iter().map(|s| s.to_string()).collect());
	let (mut pkgs, mut problems) = (Vec::new(), Vec::new());
	for eid in &order {
		let path = o.dir.join(format!("{eid}.awvapkg"));
		if !path.exists() {
			problems.push(format!("{}: not there", path.display()));
			continue;
		}
		match read_package(&path, &o.tag) {
			Ok(p) => {
				if &p.id != eid {
					problems.push(format!("{eid}.awvapkg: its engine is {}, not {eid}", p.id));
				}
				pkgs.push(p);
			}
			Err(Error::Refused(why)) => problems.push(format!("{eid}.awvapkg: {why}")),
			Err(e) => problems.push(format!("{eid}.awvapkg: {e}")),
		}
	}
	let mut extra: Vec<String> = std::fs::read_dir(&o.dir)
		.map(|rd| {
			rd.flatten()
				.filter_map(|e| e.file_name().to_str().and_then(|n| n.strip_suffix(".awvapkg")).map(str::to_string))
				.filter(|n| !order.contains(n))
				.collect()
		})
		.unwrap_or_default();
	extra.sort();
	let _ = writeln!(out, "packages ({}) in {}:", o.tag, o.dir.display());
	for p in &pkgs {
		let _ = writeln!(
			out,
			"  {:10} {:16} ABI {}  image {:6}  hot {:6}  stream {:6}  bulk {:6}  stack {:4}  voices {}",
			p.id, p.version, p.abi, p.image_size, p.hot, p.stream, p.bulk, p.stack, p.max_voices
		);
	}
	if !extra.is_empty() {
		let _ = writeln!(out, "  (not in the order, left out: {})", extra.join(", "));
	}
	if !problems.is_empty() {
		return Err(Error::Refused(format!("nothing written:\n  {}", problems.join("\n  "))));
	}
	Ok(pkgs)
}

/// install-modules: the checks, the plan, the install (with --yes and a backup), the verify.
pub fn install_modules(o: &InstallOptions, link: &mut dyn FnMut() -> Result<Box<dyn Link>>, out: &mut dyn std::io::Write) -> Result<()> {
	let pkgs = load_packages(o, out)?;
	if o.dry_run {
		let plan: Vec<String> = pkgs.iter().enumerate().map(|(i, p)| format!("slot {i}: {}", p.id)).collect();
		let _ = writeln!(out, "plan on an empty board: {}", plan.join(", "));
		let _ = writeln!(out, "(dry run: no board touched)");
		return Ok(());
	}
	let mut link = link()?;
	let link = link.as_mut();
	let ver = link.command(b"V", Duration::from_millis(500));
	let ver = ver.trim().lines().next().unwrap_or("").to_string();
	let _ = writeln!(out, "board: {}", if ver.is_empty() { "(no version reply)" } else { &ver });
	if o.verify {
		let bad = verify_installed(link, &pkgs, out);
		if !bad.is_empty() {
			return Err(Error::Failed(format!("VERIFY FAILED:\n  {}", bad.join("\n  "))));
		}
		let _ = writeln!(out, "verified: {} engines installed, loaded and in the voice list", pkgs.len());
		return Ok(());
	}
	let Some((limits, slots)) = parse_slots(&link.command(b"o", Duration::from_secs(1))) else {
		return Err(Error::Refused("nothing written: the board doesn't list module slots (Stco): its firmware has no module store".into()));
	};
	let _ = writeln!(out, "slot limits: {}", limits_text(&limits));
	// the image: strisy built in, every other engine a module (an engine in the voice list that no
	// slot gives is built in)
	let from_slots: Vec<String> = parse_engines(&link.command(b"e", Duration::from_secs(1))).0.into_iter().map(|e| e.id).collect();
	let mut built_in: Vec<String> = link
		.command(b"v", Duration::from_secs(1))
		.lines()
		.filter_map(parse_voice_line)
		.map(|v| v.engine)
		.filter(|e| !from_slots.contains(e))
		.collect();
	built_in.sort();
	built_in.dedup();
	if built_in != ["strisy"] {
		return Err(Error::Refused(format!(
			"nothing written: engines built into this firmware: {built_in:?}. Flash the strisy image (strisy built in, every engine a module) first"
		)));
	}
	let bad: Vec<String> = pkgs.iter().flat_map(|p| check_fits(p, &limits).into_iter().map(move |w| format!("{}: {w}", p.id))).collect();
	if !bad.is_empty() {
		return Err(Error::Refused(format!("nothing written: the board's limits:\n  {}", bad.join("\n  "))));
	}
	let plan = predict_slots(&slots, &pkgs);
	let _ = writeln!(out, "slots now and the plan:");
	for (k, s) in &slots {
		let now = slot_text(s);
		let new = plan
			.iter()
			.find(|(_, kk, _)| *kk == Some(*k))
			.map(|(p, _, was)| {
				let replaces = was.as_ref().is_some_and(|w| w.id.as_deref() == Some(&p.id));
				format!("<- {} {}{}", p.id, p.version, if replaces { " (replaces it)" } else { "" })
			})
			.unwrap_or_else(|| if matches!(s.state, SlotState::Empty | SlotState::Partial) { String::new() } else { "(kept)".into() });
		let _ = writeln!(out, "  slot {k:2}: {now:40} {new}{}", if faulted(s) { "  !! its module faulted when it ran" } else { "" });
	}
	let short: Vec<&str> = plan.iter().filter(|(_, k, _)| k.is_none()).map(|(p, _, _)| p.id.as_str()).collect();
	if !short.is_empty() {
		return Err(Error::Refused(format!(
			"nothing written: not enough free slots for {} (erase one with: striso cmd z<NN>)",
			short.join(", ")
		)));
	}
	let _ = writeln!(
		out,
		"\n!! This WRITES THE BOARD'S FLASH: bank 2, sectors 2-6 (the module slots), with the firmware's own flash\n!! driver. A slot's sector holds three slots: its neighbours are staged in RAM and written back. The preset\n!! store (sectors 0-1) and devspec (sector 7: serial, calibration) are never touched. Back up the board's\n!! firmware first (striso backup: CURRENT.UF2) and keep the board powered and connected throughout."
	);
	if !o.yes {
		return Err(Error::Refused("nothing written: run again with --yes and --backup <CURRENT.UF2 backup> (or --backup-done)".into()));
	}
	if !o.virtual_board {
		if let Some(b) = &o.backup {
			let data = std::fs::read(b).map_err(|e| Error::Refused(format!("nothing written: {}: {e}", b.display())))?;
			let bv = check_backup(&data, &ver).map_err(|e| match e {
				Error::Refused(why) => Error::Refused(format!("nothing written: {}: {why}", b.display())),
				e => e,
			})?;
			let _ = writeln!(out, "backup: {} ({bv})", b.display());
		} else if !o.backup_done {
			return Err(Error::Refused("nothing written: no firmware backup: --backup <CURRENT.UF2 backup> or --backup-done".into()));
		}
	}
	let mut done: Vec<&str> = Vec::new();
	for (p, k, was) in &plan {
		if let Err(why) = install_one(link, p, *k, out) {
			let diag = link.command(b"b", Duration::from_millis(500));
			let erase_failed = matches!(&why, Error::Board { error: ClientError::Refused(r), .. } if r.starts_with("erase failed"));
			if erase_failed && done.is_empty() && diag.contains("bank2 writes off") {
				return Err(Error::Refused(format!(
					"nothing was changed: at {}: {why}\nthis firmware doesn't write bank 2 (built without STRISO_BANK2_WRITES): flash the image with bank-2 writes on, then run this again.",
					p.id
				)));
			}
			let _ = writeln!(out, "STOPPED at {} (slot {}): {why}", p.id, k.map_or("-".into(), |k| k.to_string()));
			let rest: Vec<&str> = plan[done.len()..].iter().map(|(q, _, _)| q.id.as_str()).collect();
			let _ = writeln!(
				out,
				"installed before it: {}; not installed: {}",
				if done.is_empty() { "none".into() } else { done.join(", ") },
				rest.join(", ")
			);
			let _ = writeln!(
				out,
				"bank 2's flash controller now (read only, Stcb):\n  {}",
				diag.trim().lines().collect::<Vec<_>>().join("\n  ")
			);
			return Err(Error::Stopped(install_recovery(&why.to_string(), *k, was.as_ref())));
		}
		done.push(&p.id);
	}
	let _ = writeln!(out, "installed {}: {}", done.len(), done.join(", "));
	if link.reboot()? {
		let bad = verify_installed(link, &pkgs, out);
		if !bad.is_empty() {
			return Err(Error::Failed(format!("VERIFY FAILED after the reboot:\n  {}", bad.join("\n  "))));
		}
		let _ = writeln!(out, "verified after a reboot: every engine loaded and in the voice list");
	} else {
		let order = o.order.as_ref().map_or(String::new(), |v| format!(" --order {}", v.join(",")));
		let _ = writeln!(
			out,
			"the modules run from the next boot: power-cycle the board (unplug and replug USB), then run\n  striso install-modules {} --verify{order}",
			o.dir.display()
		);
	}
	Ok(())
}

/// slots: the board's module slots (Stco) and the engines loaded from them (Stce), read only.
pub fn show_slots(link: &mut dyn Link, out: &mut dyn std::io::Write) -> Result<()> {
	let Some((limits, slots)) = parse_slots(&link.command(b"o", Duration::from_secs(1))) else {
		return Err(Error::no_reply("Stco (the module slots: a firmware without a module store has none)"));
	};
	let (engines, errs) = parse_engines(&link.command(b"e", Duration::from_secs(1)));
	let _ = writeln!(out, "slot limits: {}", limits_text(&limits));
	for (k, s) in &slots {
		let loaded = engines
			.iter()
			.find(|e| e.slot == *k)
			.map_or(String::new(), |e| format!("loaded, voice entries {}..{}", e.first, e.first + e.entries - 1));
		let fault = if faulted(s) { "  !! its module faulted when it ran: not run until it is installed again" } else { "" };
		let _ = writeln!(out, "  slot {k:2}: {:40} {loaded}{fault}", slot_text(s));
	}
	for e in &errs {
		let _ = writeln!(out, "  {e}");
	}
	Ok(())
}

#[cfg(test)]
pub mod tests {
	use super::*;
	use std::cell::RefCell;
	use std::rc::Rc;

	/// The board's ABI (awva's NSC_ABI): the packages' and the fake board's.
	pub const ABI: u32 = 9;

	/// An engine package with one image section for `tag`, written by awva's package crate.
	pub fn make_package(eid: &str, version: &str, abi: u32, image_size: u32, tag: &str) -> Vec<u8> {
		let header = pkg::ModuleHeader {
			abi,
			arch: "armv7em".into(),
			fpu: "fpv5-d16".into(),
			float_abi: "softfp".into(),
			entry_offset: 1,
			stack_bytes: 400,
			hot_bytes: 4000,
			max_voices: 10,
			channels: 1,
			id: eid.into(),
			version: version.into(),
			..Default::default()
		};
		let code: Vec<u8> = (0..image_size).map(|i| (i.wrapping_mul(7) & 0xFF) as u8).collect();
		let image = pkg::Image { header, relocs: Vec::new(), code: &code };
		let manifest = pkg::Manifest {
			label: eid.into(),
			id: eid.into(),
			awva: None,
			engine: vec![("presets".into(), pkg::json::Value::Arr(Vec::new()))],
		};
		pkg::Package::write(&manifest, &[(tag, &image)], &[]).expect("a package")
	}

	/// The fake board's UID, as StcV prints it (uid[2], uid[1], uid[0]).
	const FAKE_UID: &str = "000000030000000200000001";

	/// A board's CURRENT.UF2: the app's version, and all of bank 2 with the devspec's UID (words 0..2).
	fn current_uf2(version: &str, uid: [u32; 3]) -> Vec<u8> {
		use crate::uf2::{APP_START, FLASH_END, PRESETS_START, SETTINGS_START};
		use striso_proto::uf2::FAMILY;
		let n = 1 + (FLASH_END - PRESETS_START) / 256;
		let mut out = crate::uf2::tests::block(APP_START, format!("striso_control_{version}\r\n").as_bytes(), 0, n, FAMILY);
		for (i, a) in (PRESETS_START..FLASH_END).step_by(256).enumerate() {
			let mut p = vec![0xFF; 256];
			if a == SETTINGS_START {
				for (k, w) in uid.iter().enumerate() {
					p[4 * k..4 * k + 4].copy_from_slice(&w.to_le_bytes());
				}
			}
			out.extend(crate::uf2::tests::block(a, &p, i as u32 + 1, n, FAMILY));
		}
		out
	}

	#[derive(Clone, Copy, PartialEq, Eq, Debug, Default)]
	pub enum Mode {
		#[default]
		Ok,
		EraseFailed,
		BadCrc,
		Timeout,
		NoProgress,
	}

	/// The console's Stci / Stco / Stce / Stcv / StcV / Stcb as the firmware answers them
	/// (src/app/console.cpp).
	#[derive(Default)]
	pub struct FakeBoard {
		pub slots: BTreeMap<i32, Option<(String, String, i32, u32)>>,
		pub loaded: Vec<(String, i32)>,
		pub built_in: Vec<String>,
		pub mode: Mode,
		pub image_limit: u32,
		out: String,
		rx: Vec<u8>,
		need: usize,
		pub installs: usize,
		pub writes: usize,
		/// bytes written after a stream the board ended (it reads them as commands)
		pub stray: usize,
		pub faulted: Option<i32>,
		/// a firmware built without bank-2 writes (Stcb says so)
		pub writes_off: bool,
		t: Duration,
	}

	impl FakeBoard {
		pub fn new() -> Self {
			Self { slots: (0..15).map(|k| (k, None)).collect(), built_in: vec!["strisy".into()], image_limit: 43360, ..Default::default() }
		}

		fn finish(&mut self) {
			let (eid, ver, size) = {
				let p = pkg::Package::parse(&self.rx).expect("a package");
				let s = p.sections().iter().find(|s| s.kind == pkg::Kind::Image).expect("an image");
				let image = pkg::Image::parse(s.bytes).expect("an image");
				(image.header.id, image.header.version, image.code.len() as u32)
			};
			if self.mode == Mode::EraseFailed {
				self.out += "m write 0\r\nm err erase failed\r\n";
				return;
			}
			let k = self.slots.iter().find(|(_, s)| s.as_ref().is_some_and(|s| s.0 == eid)).map(|(k, _)| *k);
			let k = k.unwrap_or_else(|| *self.slots.iter().find(|(_, s)| s.is_none()).expect("a free slot").0);
			if self.mode == Mode::BadCrc && self.installs == 2 {
				return; // (stopped before: the tool saw the crc)
			}
			// every byte came and was checked: now the slot is erased and written
			self.out += &format!("m write {k}\r\n");
			self.slots.insert(k, Some((eid.clone(), ver.clone(), ABI as i32, size)));
			if self.faulted == Some(k) {
				self.faulted = None; // (a new install replaces the fault mark)
			}
			self.writes += 1;
			self.out += &format!("m ok {k} {eid} {ver} {ABI}\r\n");
		}
	}

	impl Link for FakeBoard {
		fn write(&mut self, b: &[u8]) -> Result<()> {
			if self.need > 0 && self.mode == Mode::Timeout {
				// (the first install's: the stream cut off)
				self.out += &format!("m err timeout: no byte for 2201 ms at 2304 of {}\r\n", self.need);
				self.need = 0;
				return Ok(());
			}
			if self.need > 0 {
				let before = self.rx.len();
				self.rx.extend_from_slice(b);
				let got = self.rx.len();
				if got / 4096 != before / 4096 && got < self.need && self.mode != Mode::NoProgress {
					let mut c = pkg::crc32(0, &self.rx[..got]);
					if self.mode == Mode::BadCrc && self.installs == 2 {
						c ^= 1;
					}
					self.out += &format!("m {got} {c:08X}\r\n"); // (chprintf's hex: upper case)
				}
				if got >= self.need {
					self.need = 0;
					self.finish();
				}
				return Ok(());
			}
			if b.starts_with(b"Stcis") {
				self.need = u32::from_le_bytes(b[5..9].try_into().expect("Stci's size")) as usize;
				self.rx.clear();
				self.installs += 1;
				self.out += "m begin ok armv7em-fpv5-d16-softfp 15\r\n";
			} else if !b.starts_with(b"Stc") {
				self.stray += b.len();
			} else if b == b"StcV" {
				self.out += &format!("Striso_v2.2.4-strisy {FAKE_UID} virtual\r\n");
			} else if b == b"Stco" {
				self.out += &format!(
					"slot limits hot 24576 stream 102400 bulk 163840 stack 3072 voices 10 abi {ABI} image {}\r\n",
					self.image_limit
				);
				for (k, s) in &self.slots {
					self.out += &match s {
						None => format!("slot {k} empty\r\n"),
						Some(s) if self.faulted == Some(*k) => {
							format!("slot {k} {} {} {} {} disabled: faulted (pc 0x00001234, cfsr 0x00005678)\r\n", s.0, s.1, s.2, s.3)
						}
						Some(s) => format!("slot {k} {} {} {} {} ok\r\n", s.0, s.1, s.2, s.3),
					};
				}
				self.out += "slot end\r\n";
			} else if b == b"Stce" {
				for (n, (eid, k)) in (self.built_in.len()..).zip(&self.loaded) {
					self.out += &format!("e ok {n} 1 102030 {eid} slot{k}\r\n");
				}
				self.out += "e end\r\n";
			} else if b == b"Stcv" {
				let names: Vec<String> = self.built_in.iter().cloned().chain(self.loaded.iter().map(|l| l.0.clone())).collect();
				for (n, eid) in names.iter().enumerate() {
					self.out += &format!("{} {n} {eid}\r\n", if n == 0 { '*' } else { ' ' });
				}
			} else if b == b"Stcb" {
				self.out += &format!("bank2 writes {} cr2 00000031\r\n", if self.writes_off { "off" } else { "on" });
			}
			Ok(())
		}

		fn read(&mut self, _timeout: Duration) -> Vec<u8> {
			self.t += Duration::from_millis(10);
			std::mem::take(&mut self.out).into_bytes()
		}

		fn sleep(&mut self, d: Duration) {
			self.t += d;
		}

		fn present(&mut self) -> Result<bool> {
			Ok(true)
		}

		fn drive(&mut self) -> Result<Option<PathBuf>> {
			Ok(None)
		}

		fn disconnect(&mut self) {}

		fn reboot(&mut self) -> Result<bool> {
			self.loaded =
				self.slots.iter().filter_map(|(k, s)| s.as_ref().filter(|_| self.faulted != Some(*k)).map(|s| (s.0.clone(), *k))).collect();
			Ok(true)
		}

		fn label(&self) -> String {
			"fake".into()
		}

		fn clock(&mut self) -> Duration {
			self.t
		}
	}

	/// A shared fake board: the install's link (each run connects to the same board).
	#[derive(Clone)]
	pub struct Shared(pub Rc<RefCell<FakeBoard>>);

	impl Link for Shared {
		fn write(&mut self, b: &[u8]) -> Result<()> {
			self.0.borrow_mut().write(b)
		}
		fn read(&mut self, t: Duration) -> Vec<u8> {
			self.0.borrow_mut().read(t)
		}
		fn sleep(&mut self, d: Duration) {
			self.0.borrow_mut().sleep(d)
		}
		fn present(&mut self) -> Result<bool> {
			Ok(true)
		}
		fn drive(&mut self) -> Result<Option<PathBuf>> {
			Ok(None)
		}
		fn disconnect(&mut self) {}
		fn reboot(&mut self) -> Result<bool> {
			self.0.borrow_mut().reboot()
		}
		fn label(&self) -> String {
			"fake".into()
		}
		fn clock(&mut self) -> Duration {
			self.0.borrow_mut().clock()
		}
	}

	fn run_install(board: &Shared, args: InstallOptions, ids: &[&str]) -> Result<()> {
		let tmp = tempfile::Builder::new().prefix("striso_cli_install_").tempdir().unwrap();
		for i in ids {
			std::fs::write(
				tmp.path().join(format!("{i}.awvapkg")),
				make_package(i, "6e18fbb", ABI, if *i == "huge" { 50000 } else { 9000 }, BOARD_TAG),
			)
			.unwrap();
		}
		let o = InstallOptions {
			dir: tmp.path().to_path_buf(),
			order: Some(ids.iter().map(|s| s.to_string()).collect()),
			tag: BOARD_TAG.into(),
			..args
		};
		let b = board.clone();
		install_modules(&o, &mut || Ok(Box::new(b.clone()) as Box<dyn Link>), &mut Vec::new())
	}

	fn yes() -> InstallOptions {
		InstallOptions { yes: true, backup_done: true, ..Default::default() }
	}

	fn board(f: impl FnOnce(&mut FakeBoard)) -> Shared {
		let mut b = FakeBoard::new();
		f(&mut b);
		Shared(Rc::new(RefCell::new(b)))
	}

	const IDS: [&str; 3] = ["va", "modal", "bowed"];

	fn slot_ids(b: &Shared, ks: &[i32]) -> Vec<Option<String>> {
		ks.iter().map(|k| b.0.borrow().slots[k].as_ref().map(|s| s.0.clone())).collect()
	}

	#[test]
	fn installs_verifies_and_replaces_in_place() {
		let b = board(|_| {});
		run_install(&b, yes(), &IDS).unwrap();
		assert_eq!(slot_ids(&b, &[0, 1, 2]), [Some("va".into()), Some("modal".into()), Some("bowed".into())]);
		run_install(&b, InstallOptions { verify: true, ..Default::default() }, &IDS).unwrap();
		run_install(&b, yes(), &IDS).unwrap();
		assert_eq!(slot_ids(&b, &[3]), [None], "replaced in their slots");
		assert_eq!(b.0.borrow().installs, 6);
	}

	#[test]
	fn nothing_is_written_without_yes_and_a_backup() {
		let b = board(|_| {});
		let r = run_install(&b, InstallOptions::default(), &IDS).unwrap_err();
		assert!(matches!(r, Error::Refused(_)) && r.to_string().contains("run again with --yes") && b.0.borrow().installs == 0, "{r}");
		let r = run_install(&b, InstallOptions { yes: true, ..Default::default() }, &IDS).unwrap_err();
		assert!(matches!(r, Error::Refused(_)) && r.to_string().contains("backup") && b.0.borrow().installs == 0, "{r}");
		let tmp = tempfile::Builder::new().prefix("striso_cli_notuf2_").tempdir().unwrap();
		let f = tmp.path().join("x.uf2");
		std::fs::write(&f, b"not a uf2").unwrap();
		let r = run_install(&b, InstallOptions { yes: true, backup: Some(f), ..Default::default() }, &IDS).unwrap_err();
		assert!(matches!(r, Error::Refused(_)) && b.0.borrow().installs == 0, "{r}");
		let f = tmp.path().join("other.uf2");
		let refused_with = |data: Vec<u8>, why: &str| {
			std::fs::write(&f, data).unwrap();
			let r = run_install(&b, InstallOptions { yes: true, backup: Some(f.clone()), ..Default::default() }, &IDS).unwrap_err();
			assert!(matches!(r, Error::Refused(_)) && r.to_string().contains(why) && b.0.borrow().installs == 0, "{r}");
		};
		// a backup of another firmware than the board's
		refused_with(current_uf2("2026-01-01_v1.0.0", [1, 2, 3]), "the backup is 2026-01-01_v1.0.0");
		// the board's version, but one its prefix: no longer taken for it
		refused_with(current_uf2("Striso_v2.2.4-strisy-dirty", [1, 2, 3]), "the board runs Striso_v2.2.4-strisy");
		// the version alone (the release image, the build's UF2): not this board's bank 2
		refused_with(
			crate::uf2::tests::block(crate::uf2::APP_START, b"striso_control_Striso_v2.2.4-strisy\r\n", 0, 1, striso_proto::uf2::FAMILY),
			"doesn't hold all of bank 2",
		);
		// another board's CURRENT.UF2
		refused_with(current_uf2("Striso_v2.2.4-strisy", [9, 2, 3]), "the backup is of the board 000000030000000200000009");
		// the board's own
		std::fs::write(&f, current_uf2("Striso_v2.2.4-strisy", [1, 2, 3])).unwrap();
		run_install(&b, InstallOptions { yes: true, backup: Some(f), ..Default::default() }, &IDS).unwrap();
	}

	#[test]
	fn refuses_a_firmware_with_engines_built_in_and_a_package_over_the_slot() {
		let b = board(|b| b.built_in = vec!["strisy".into(), "va".into(), "modal".into()]);
		let r = run_install(&b, yes(), &IDS).unwrap_err();
		assert!(matches!(r, Error::Refused(_)) && r.to_string().contains("built into") && b.0.borrow().installs == 0, "{r}");
		let b = board(|b| b.image_limit = 8000);
		let r = run_install(&b, yes(), &IDS).unwrap_err();
		assert!(matches!(r, Error::Refused(_)) && r.to_string().contains("image 9000 over") && b.0.borrow().installs == 0, "{r}");
		let b = board(|b| b.slots = (0..2).map(|k| (k, None)).collect());
		let r = run_install(&b, yes(), &IDS).unwrap_err();
		assert!(
			matches!(r, Error::Refused(_)) && r.to_string().contains("not enough free slots for bowed") && b.0.borrow().installs == 0,
			"{r}"
		);
	}

	#[test]
	fn stops_at_the_first_error() {
		let b = board(|b| {
			b.mode = Mode::EraseFailed;
			b.writes_off = true;
		});
		let r = run_install(&b, yes(), &IDS).unwrap_err();
		assert!(r.to_string().contains("STRISO_BANK2_WRITES") && r.to_string().contains("nothing was changed"), "{r}");
		assert_eq!((b.0.borrow().installs, b.0.borrow().writes), (1, 0));
		// with the writes on, an erase that failed may have taken modules: never "nothing changed"
		let b = board(|b| b.mode = Mode::EraseFailed);
		let r = run_install(&b, yes(), &IDS).unwrap_err();
		assert!(
			matches!(r, Error::Stopped(_))
				&& r.to_string().starts_with("recovery:")
				&& !r.to_string().contains("nothing was changed")
				&& r.to_string().contains("programmed back"),
			"{r}"
		);
		let b = board(|b| b.mode = Mode::BadCrc);
		let r = run_install(&b, yes(), &IDS).unwrap_err();
		assert!(matches!(r, Error::Stopped(_)) && r.to_string().starts_with("recovery:"), "{r}");
		assert_eq!(slot_ids(&b, &[0, 1]), [Some("va".into()), None]);
		assert_eq!(b.0.borrow().installs, 2);
		// m err timeout: no more of the package (the board would read it as commands)
		let b = board(|b| b.mode = Mode::Timeout);
		let r = run_install(&b, yes(), &IDS).unwrap_err();
		assert!(matches!(r, Error::Stopped(_)) && r.to_string().starts_with("recovery:"), "{r}");
		assert_eq!((slot_ids(&b, &[0]), b.0.borrow().installs, b.0.borrow().stray), (vec![None], 1, 0));
		// the board's crc32 reports missing: none checked is no check
		let b = board(|b| b.mode = Mode::NoProgress);
		let r = run_install(&b, yes(), &IDS).unwrap_err();
		assert!(matches!(r, Error::Stopped(_)) && r.to_string().starts_with("recovery:") && b.0.borrow().installs == 1, "{r}");
	}

	fn slot(k: i32, id: Option<&str>) -> ModuleSlot {
		ModuleSlot {
			slot: k,
			state: if id.is_some() { SlotState::Ok } else { SlotState::Empty },
			id: id.map(str::to_string),
			version: id.map(|_| "6e18fbb".to_string()),
			abi: id.map(|_| ABI as i32),
			bytes: id.map(|_| 9000),
			reason: None,
		}
	}

	#[test]
	fn the_plan_takes_the_slot_the_firmware_takes_among_duplicates() {
		// (module_store.cpp pick_slot: the first slot that holds the engine)
		let slots: BTreeMap<i32, ModuleSlot> =
			[slot(0, None), slot(2, Some("va")), slot(5, Some("va"))].into_iter().map(|s| (s.slot, s)).collect();
		let tmp = tempfile::Builder::new().prefix("striso_cli_dup_").tempdir().unwrap();
		let f = tmp.path().join("va.awvapkg");
		std::fs::write(&f, make_package("va", "6e18fbb", ABI, 9000, BOARD_TAG)).unwrap();
		let p = parse_package(std::fs::read(&f).unwrap(), BOARD_TAG, &f).unwrap();
		let plan = predict_slots(&slots, std::slice::from_ref(&p));
		assert_eq!(plan[0].1, Some(2)); // (before: 5)
	}

	#[test]
	fn the_recovery_names_the_module_a_stopped_reinstall_took() {
		let r = install_recovery("m err read-back crc", Some(1), Some(&slot(1, Some("modal"))));
		assert!(r.to_string().contains("Slot 1 held modal 6e18fbb") && r.to_string().contains("is gone"), "{r}"); // (before: "the board keeps working with what it had")
		let r = install_recovery("m err crc", Some(4), Some(&slot(4, None)));
		assert!(!r.to_string().contains("held") && !r.to_string().contains("programmed back"), "{r}");
	}

	#[test]
	fn a_faulted_module_is_named_and_replaced_by_its_install() {
		let b = board(|_| {});
		run_install(&b, yes(), &IDS).unwrap();
		b.0.borrow_mut().faulted = Some(1);
		b.0.borrow_mut().reboot().unwrap();
		let r = run_install(&b, InstallOptions { verify: true, ..Default::default() }, &IDS).unwrap_err();
		assert!(
			matches!(r, Error::Failed(_))
				&& r.to_string().starts_with("VERIFY FAILED")
				&& r.to_string().contains("modal: slot 1 is modal 6e18fbb disabled faulted (pc 0x00001234")
				&& r.to_string().contains("faulted when it ran"),
			"{r}"
		);
		let mut out = Vec::new();
		show_slots(&mut b.clone(), &mut out).unwrap();
		let out = String::from_utf8(out).unwrap();
		assert!(out.contains("slot  1: modal 6e18fbb disabled faulted") && out.contains("!! its module faulted"), "{out}");
		// the same engine's install goes into its slot and replaces the mark
		run_install(&b, yes(), &["modal"]).unwrap();
		assert_eq!((slot_ids(&b, &[1, 3]), b.0.borrow().faulted), (vec![Some("modal".into()), None], None));
		run_install(&b, InstallOptions { verify: true, ..Default::default() }, &IDS).unwrap();
	}

	#[test]
	fn a_dry_run_reads_the_packages_only() {
		let tmp = tempfile::Builder::new().prefix("striso_cli_dry_").tempdir().unwrap();
		std::fs::write(tmp.path().join("va.awvapkg"), make_package("va", "6e18fbb", ABI, 20000, BOARD_TAG)).unwrap();
		let mut bad = make_package("modal", "6e18fbb", ABI, 20000, BOARD_TAG);
		let n = bad.len();
		bad[n - 100] ^= 0xFF; // (in the image: the last section)
		std::fs::write(tmp.path().join("modal.awvapkg"), &bad).unwrap();
		let o = InstallOptions {
			dir: tmp.path().into(),
			order: Some(vec!["va".into(), "modal".into()]),
			dry_run: true,
			tag: BOARD_TAG.into(),
			..Default::default()
		};
		let r = install_modules(&o, &mut || Err(crate::link::not_found()), &mut Vec::new()).unwrap_err();
		assert!(matches!(r, Error::Refused(_)) && r.to_string().contains("modal.awvapkg: section armv7em-fpv5-d16-softfp: crc"), "{r}");
		std::fs::write(tmp.path().join("modal.awvapkg"), make_package("modal", "6e18fbb", ABI, 20000, BOARD_TAG)).unwrap();
		let mut out = Vec::new();
		install_modules(&o, &mut || Err(crate::link::not_found()), &mut out).unwrap();
		assert!(String::from_utf8(out).unwrap().contains("plan on an empty board: slot 0: va, slot 1: modal"));
		// another board's image only
		let o = InstallOptions { tag: "x86_64-windows".into(), ..o };
		let r = install_modules(&o, &mut || Err(crate::link::not_found()), &mut Vec::new()).unwrap_err();
		assert!(r.to_string().contains("no image for this board (x86_64-windows)"), "{r}");
	}

	#[test]
	fn a_package_is_read_and_checked() {
		let d = make_package("va", "6e18fbb", ABI, 20000, BOARD_TAG);
		let p = parse_package(d.clone(), BOARD_TAG, Path::new("va.awvapkg")).unwrap();
		assert_eq!(
			(p.id.as_str(), p.version.as_str(), p.abi, p.image_size, p.stack, p.hot, p.max_voices),
			("va", "6e18fbb", ABI, 20000, 400, 4000, 10)
		);
		let mut short = d.clone();
		short.pop();
		assert!(parse_package(short, BOARD_TAG, Path::new("x")).unwrap_err().to_string().contains(", header says"));
		let mut head = d.clone();
		head[10] ^= 1;
		assert!(matches!(parse_package(head, BOARD_TAG, Path::new("x")).unwrap_err(), Error::Refused(w) if w == "package header crc"));
		assert!(
			matches!(parse_package(b"nothing".to_vec(), BOARD_TAG, Path::new("x")).unwrap_err(), Error::Refused(w) if w == "not a package (short)")
		);
		assert!(
			parse_package(make_package("va", "1", 7, 100, BOARD_TAG), BOARD_TAG, Path::new("x"))
				.unwrap_err()
				.to_string()
				.starts_with("REFUSED: abi 7")
		);
	}

	#[test]
	fn the_plan_is_the_boards_pick() {
		let (_, slots) = parse_slots(
			"slot limits hot 24576 stream 102400 bulk 163840 stack 3072 voices 10 abi 9 image 43360\r\nslot 0 va 1 9 100 ok\r\nslot 1 partial\r\nslot 2 modal 1 9 100 disabled: faulted (pc 0x1, cfsr 0x2)\r\nslot 3 empty\r\nslot end\r\n",
		)
		.unwrap();
		let pkgs: Vec<Package> = ["modal", "bowed", "wind", "va", "ep"]
			.iter()
			.map(|i| parse_package(make_package(i, "2", ABI, 100, BOARD_TAG), BOARD_TAG, Path::new(i)).unwrap())
			.collect();
		let plan: Vec<Option<i32>> = predict_slots(&slots, &pkgs).iter().map(|x| x.1).collect();
		assert_eq!(plan, [Some(2), Some(1), Some(3), Some(0), None]);
		assert!(faulted(&slots[&2]) && !faulted(&slots[&0]));
	}
}
