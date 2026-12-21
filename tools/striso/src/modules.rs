//! Engine modules: install-modules (the console's Stci, Stco, Stce, Stcv; doc/install_modules.md).
//!
//! A guarded one-shot install of engine packages (.awvapkg) into the board's module slots. Before
//! it writes anything it checks every package (its checksums, the board's image in it, its ABI and
//! sizes against the board's slot limits) and that the board runs the strisy-plus-modules image
//! (no awva engine built in); it states what an install can lose (striso-proto's INSTALL_RISK, the
//! policy Striso Live states too) and writes only with --yes. The board picks each slot itself
//! (module_store.cpp pick_slot) and says which (`m write <slot>`) before it erases anything; the
//! tool only reports it. Each package is checked on the way in (the board's running crc32 of what
//! it got against the package's own) and after it (the board's reply, then its slot listing: Stco
//! reads the slot back and checks its image's crc). The first failure stops the run, with
//! striso-proto's install_recovery. New modules run from the next boot: then
//! `install-modules <dir> --verify` reads the slots, the engines and the voice list.
use std::collections::BTreeMap;
use std::path::{Path, PathBuf};
use std::sync::LazyLock;
use std::time::Duration;

use awva_package as pkg;
use regex::Regex;
use striso_proto::modules::{
	INSTALL_RISK, ModuleLine, ModuleSlot, SlotLimits, SlotState, crc32, install_recovery, module_install_head, parse_module_line,
	parse_module_slots,
};
use striso_proto::protocol::VoiceEntry;

use crate::error::{Error, Result};
use crate::link::{Link, latin1};
use striso_proto::client::ClientError;

/// How an install stopped, as striso-proto's install_recovery takes it: the board's own answer, a
/// link that ended (Closed: as an unplug), else a reply that didn't read
fn client_error(e: &Error) -> ClientError {
	match e {
		Error::Board { error, .. } => error.clone(),
		Error::Link(_) => ClientError::Closed,
		other => ClientError::Malformed(other.to_string()),
	}
}

/// The board's image tag (armv7e-m, FPv5-D16, soft-float calling).
pub const BOARD_TAG: &str = pkg::BOARD_TAG;
/// The file of a packages folder that gives the install's order when --order doesn't: one engine id
/// a line. The firmware build writes it beside the board's packages (build/firmware/modules), from
/// the one factory list (cmake/factory.cmake STRISO_FACTORY_MODULES).
pub const ORDER_FILE: &str = "order.txt";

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
/// its tag is its arch); the board's limits, the image's size among them, come with its slot
/// listing (Stco's "slot limits"), checked by the plan: no copy of them here.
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
			image_max: u32::MAX,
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

/// Stci of one package, with its checks on the way and after. `written` is set to the slot the
/// board writes as soon as it says so (`m write <slot>`, before its erase): a stop after it may have
/// cost what that slot held. Err: why it stopped.
pub fn install_one(link: &mut dyn Link, p: &Package, written: &mut Option<i32>, out: &mut dyn std::io::Write) -> Result<()> {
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
				Some(ModuleLine::Write(w)) => *written = Some(w.slot),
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
	if *written != Some(done.slot) {
		return Err(Error::malformed(STCI, format!("m ok {} without its m write first: {}", done.slot, tail())));
	}
	// read back: the slot as the board lists it now (Stco inspects it: its header, record, image crc)
	let slots = parse_slots(&link.list(b"o", "slot end", Duration::from_secs(1))?).map(|(_, s)| s).unwrap_or_default();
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
	let (slots, engines, voices) = match board_lists(link) {
		Ok(l) => l,
		Err(e) => return vec![format!("the board's lists: {e}")],
	};
	let (engines, errs) = engines;
	let slots = slots.1;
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
	/// The packages' image tag (the board's, or this PC's for the virtual board).
	pub tag: String,
}

/// The install's order: `--order`, else the folder's order file (ORDER_FILE). Err: Refused.
pub fn install_order(o: &InstallOptions) -> Result<Vec<String>> {
	if let Some(order) = &o.order {
		return Ok(order.clone());
	}
	let f = o.dir.join(ORDER_FILE);
	let text = std::fs::read_to_string(&f).map_err(|e| {
		Error::Refused(format!(
			"nothing written: no order: --order <id,id,...>, or {} (the firmware build writes it beside the board's packages, build/firmware/modules): {e}",
			f.display()
		))
	})?;
	let order: Vec<String> = text.lines().map(str::trim).filter(|l| !l.is_empty()).map(str::to_string).collect();
	if order.is_empty() {
		return Err(Error::Refused(format!("nothing written: {} names no engine", f.display())));
	}
	Ok(order)
}

/// The packages of `o.dir` in the install's order, each checked (no board needed). Err: Refused.
pub fn load_packages(o: &InstallOptions, out: &mut dyn std::io::Write) -> Result<Vec<Package>> {
	let order = install_order(o)?;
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

/// install-modules: the checks, the plan, the install (with --yes), the verify.
pub fn install_modules(o: &InstallOptions, link: &mut dyn FnMut() -> Result<Box<dyn Link>>, out: &mut dyn std::io::Write) -> Result<()> {
	let pkgs = load_packages(o, out)?;
	if o.dry_run {
		let ids: Vec<&str> = pkgs.iter().map(|p| p.id.as_str()).collect();
		let _ = writeln!(out, "to install, in this order: {}", ids.join(", "));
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
	let ((limits, slots), (engines, _), voices) = board_lists(link).map_err(|e| Error::Refused(format!("nothing written: {e}")))?;
	let _ = writeln!(out, "slot limits: {}", limits_text(&limits));
	// the image: strisy built in, every other engine a module (an engine in the voice list that no
	// slot gives is built in)
	let from_slots: Vec<String> = engines.into_iter().map(|e| e.id).collect();
	let mut built_in: Vec<String> = voices.into_iter().map(|v| v.engine).filter(|e| !from_slots.contains(e)).collect();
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
	let _ = writeln!(out, "slots now:");
	for (k, s) in &slots {
		let _ = writeln!(out, "  slot {k:2}: {}{}", slot_text(s), if faulted(s) { "  !! its module faulted when it ran" } else { "" });
	}
	let ids: Vec<&str> = pkgs.iter().map(|p| p.id.as_str()).collect();
	let _ = writeln!(
		out,
		"to install, in this order: {}\n(the board picks each slot: the one that holds the same engine, else the first empty or partial one)",
		ids.join(", ")
	);
	let _ = writeln!(out, "\n!! {INSTALL_RISK}\n!! Keep the board powered and connected throughout.");
	if !o.yes {
		return Err(Error::Refused("nothing written: run again with --yes".into()));
	}
	let mut slots = slots;
	let mut done: Vec<&str> = Vec::new();
	for p in &pkgs {
		let mut k = None;
		if let Err(why) = install_one(link, p, &mut k, out) {
			let diag = link.command(b"b", Duration::from_millis(500));
			let erase_failed = matches!(&why, Error::Board { error: ClientError::Refused(r), .. } if r.starts_with("erase failed"));
			if erase_failed && done.is_empty() && diag.contains("bank2 writes off") {
				return Err(Error::Refused(format!(
					"nothing was changed: at {}: {why}\nthis firmware doesn't write bank 2 (built without STRISO_BANK2_WRITES): flash the image with bank-2 writes on, then run this again.",
					p.id
				)));
			}
			let _ = writeln!(out, "STOPPED at {} (slot {}): {why}", p.id, k.map_or("-".into(), |k| k.to_string()));
			let rest: Vec<&str> = pkgs[done.len()..].iter().map(|q| q.id.as_str()).collect();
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
			let was = k.and_then(|k| slots.get(&k));
			return Err(Error::Stopped(format!("recovery: {}", install_recovery(&client_error(&why), k, was))));
		}
		if let Some(k) = k {
			slots.insert(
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

/// The board's slots (Stco), the engines loaded from them (Stce) and the voice list (Stcv), each
/// whole (ended by its end line).
type Lists = ((SlotLimits, BTreeMap<i32, ModuleSlot>), (Vec<Engine>, Vec<String>), Vec<VoiceEntry>);
fn board_lists(link: &mut dyn Link) -> Result<Lists> {
	let slots = parse_slots(&link.list(b"o", "slot end", Duration::from_secs(1))?)
		.ok_or_else(|| Error::malformed("Stco", "no slot limits: a firmware without a module store"))?;
	let engines = parse_engines(&link.list(b"e", "e end", Duration::from_secs(1))?);
	Ok((slots, engines, crate::board::voices(link)?))
}

/// slots: the board's module slots (Stco) and the engines loaded from them (Stce), read only.
pub fn show_slots(link: &mut dyn Link, out: &mut dyn std::io::Write) -> Result<()> {
	let Some((limits, slots)) = parse_slots(&link.list(b"o", "slot end", Duration::from_secs(1))?) else {
		return Err(Error::malformed("Stco", "no slot limits: a firmware without a module store"));
	};
	let (engines, errs) = parse_engines(&link.list(b"e", "e end", Duration::from_secs(1))?);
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

	#[derive(Clone, Copy, PartialEq, Eq, Debug, Default)]
	pub enum Mode {
		#[default]
		Ok,
		EraseFailed,
		BadCrc,
		Timeout,
		NoProgress,
		/// a new engine into the last empty slot, not the first (the tool must take the board's word)
		LastFree,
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
			let same = self.slots.iter().find(|(_, s)| s.as_ref().is_some_and(|s| s.0 == eid)).map(|(k, _)| *k);
			let mut free = self.slots.iter().filter(|(_, s)| s.is_none()).map(|(k, _)| *k);
			let free = if self.mode == Mode::LastFree { free.next_back() } else { free.next() };
			let Some(k) = same.or(free) else {
				self.out += "m err no free slot (erase one: Stcz<slot>)\r\n";
				return;
			};
			if self.mode == Mode::EraseFailed {
				self.out += &format!("m write {k}\r\nm err erase failed\r\n");
				return;
			}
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
				self.out += "v end\r\n";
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
		run_install_out(board, args, ids, &mut Vec::new())
	}

	fn run_install_out(board: &Shared, args: InstallOptions, ids: &[&str], out: &mut Vec<u8>) -> Result<()> {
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
		install_modules(&o, &mut || Ok(Box::new(b.clone()) as Box<dyn Link>), out)
	}

	fn yes() -> InstallOptions {
		InstallOptions { yes: true, ..Default::default() }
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
	fn the_risk_is_stated_and_nothing_is_written_without_yes() {
		let b = board(|_| {});
		let mut out = Vec::new();
		let r = run_install_out(&b, InstallOptions::default(), &IDS, &mut out).unwrap_err();
		assert!(matches!(r, Error::Refused(_)) && r.to_string().contains("run again with --yes") && b.0.borrow().installs == 0, "{r}");
		assert!(String::from_utf8(out).unwrap().contains(INSTALL_RISK));
		// --yes is all it takes: no firmware backup (an install never writes the presets, settings or
		// devspec; what it can lose is INSTALL_RISK's, reinstalled from the packages)
		let mut out = Vec::new();
		run_install_out(&b, yes(), &IDS, &mut out).unwrap(); // (before: refused, "no firmware backup")
		let out = String::from_utf8(out).unwrap();
		assert!(out.find(INSTALL_RISK) < out.find("slot  0: va"), "{out}");
	}

	#[test]
	fn the_order_is_the_option_else_the_folders_order_file() {
		let tmp = tempfile::Builder::new().prefix("striso_cli_order_").tempdir().unwrap();
		for i in ["va", "modal"] {
			std::fs::write(tmp.path().join(format!("{i}.awvapkg")), make_package(i, "6e18fbb", ABI, 9000, BOARD_TAG)).unwrap();
		}
		let o = InstallOptions { dir: tmp.path().into(), dry_run: true, tag: BOARD_TAG.into(), ..Default::default() };
		let dry = |o: &InstallOptions| {
			let mut out = Vec::new();
			install_modules(o, &mut || Err(crate::link::not_found()), &mut out).map(|()| String::from_utf8(out).unwrap())
		};
		// no order: refused, nothing guessed (before: a built-in list of awva's engine ids)
		let r = dry(&o).unwrap_err();
		assert!(matches!(r, Error::Refused(_)) && r.to_string().contains("no order") && r.to_string().contains(ORDER_FILE), "{r}");
		std::fs::write(tmp.path().join(ORDER_FILE), "modal\nva\n\n").unwrap();
		assert!(dry(&o).unwrap().contains("to install, in this order: modal, va"));
		let o = InstallOptions { order: Some(vec!["va".into()]), ..o };
		assert!(dry(&o).unwrap().contains("to install, in this order: va\n"));
		std::fs::write(tmp.path().join(ORDER_FILE), "\n").unwrap();
		let o = InstallOptions { order: None, ..o };
		assert!(dry(&o).unwrap_err().to_string().contains("names no engine"));
	}

	#[test]
	fn refuses_a_firmware_with_engines_built_in_and_a_package_over_the_slot() {
		let b = board(|b| b.built_in = vec!["strisy".into(), "va".into(), "modal".into()]);
		let r = run_install(&b, yes(), &IDS).unwrap_err();
		assert!(matches!(r, Error::Refused(_)) && r.to_string().contains("built into") && b.0.borrow().installs == 0, "{r}");
		let b = board(|b| b.image_limit = 8000);
		let r = run_install(&b, yes(), &IDS).unwrap_err();
		assert!(matches!(r, Error::Refused(_)) && r.to_string().contains("image 9000 over") && b.0.borrow().installs == 0, "{r}");
		// no room for the third: the board refuses it before it writes anything
		let b = board(|b| b.slots = (0..2).map(|k| (k, None)).collect());
		let r = run_install(&b, yes(), &IDS).unwrap_err();
		assert!(matches!(r, Error::Stopped(_)) && r.to_string().contains("recovery:") && !r.to_string().contains("held"), "{r}");
		assert_eq!((slot_ids(&b, &[0, 1]), b.0.borrow().installs), (vec![Some("va".into()), Some("modal".into())], 3));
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
	fn the_slot_is_the_boards_word() {
		// the board takes the last empty slot: the tool reports it (before: "the board took slot 14,
		// the plan said 0", stopped)
		let b = board(|b| b.mode = Mode::LastFree);
		let mut out = Vec::new();
		run_install_out(&b, yes(), &["va"], &mut out).unwrap();
		assert!(String::from_utf8(out).unwrap().contains("slot 14: va 6e18fbb ok"));
		// a stop after the board's m write names what that slot held
		let b = board(|b| b.slots.insert(3, Some(("va".into(), "old".into(), ABI as i32, 9000))).map(|_| ()).unwrap_or(()));
		b.0.borrow_mut().mode = Mode::EraseFailed;
		let r = run_install(&b, yes(), &["va"]).unwrap_err();
		assert!(r.to_string().contains("Slot 3 held va old"), "{r}");
	}

	#[test]
	fn the_recovery_names_the_module_a_stopped_reinstall_took() {
		let r = install_recovery(&ClientError::Refused("read-back crc".into()), Some(1), Some(&slot(1, Some("modal"))));
		assert!(r.to_string().contains("Slot 1 held modal 6e18fbb") && r.to_string().contains("is gone"), "{r}"); // (before: "the board keeps working with what it had")
		let r = install_recovery(&ClientError::Refused("crc".into()), Some(4), Some(&slot(4, None)));
		assert!(!r.to_string().contains("held") && r.to_string().contains("keep their modules"), "{r}"); // (a refusal: the neighbours were programmed back)
		let r = install_recovery(
			&client_error(&Error::Link(striso_proto::UsbError::new(striso_proto::transport::UsbErrorCode::Unplugged, "unplugged"))),
			Some(4),
			Some(&slot(4, None)),
		);
		assert!(r.to_string().contains("staged in RAM"), "{r}"); // (the link ended: as an unplug, the neighbours at risk)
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
		assert!(String::from_utf8(out).unwrap().contains("to install, in this order: va, modal"));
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
	fn a_faulted_slot_is_told_by_its_reason() {
		let (_, slots) = parse_slots(
			"slot limits hot 24576 stream 102400 bulk 163840 stack 3072 voices 10 abi 9 image 43360\r\nslot 0 va 1 9 100 ok\r\nslot 2 modal 1 9 100 disabled: faulted (pc 0x1, cfsr 0x2)\r\nslot end\r\n",
		)
		.unwrap();
		assert!(faulted(&slots[&2]) && !faulted(&slots[&0]));
	}
}
