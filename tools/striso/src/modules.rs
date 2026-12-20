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

use regex::Regex;
use striso_proto::modules::{ModuleLine, ModuleSlot, SlotState, crc32, module_install_head, parse_module_line, parse_module_slot};
use striso_proto::protocol::parse_voice_line;

use crate::link::{Link, latin1};

/// The board's image tag (armv7e-m, FPv5-D16, soft-float calling).
pub const BOARD_TAG: &str = "armv7em-fpv5-d16-softfp";
/// The order of the old image's voice list with every engine built in (strisy, then va ...
/// clarinet), then reed and sine: slots 0..9 on an empty board.
pub const DEFAULT_ORDER: [&str; 10] = ["va", "modal", "bowed", "wind", "ep", "brass", "accordion", "clarinet", "reed", "sine"];
const MODULE_MAGIC: u32 = 0x4D43_534E;
const PACKAGE_MAGIC: u32 = 0x5043_534E;

/// What happens after a stopped install.
pub const INSTALL_RECOVERY: &str = "recovery: nothing else was written. A slot whose install stopped lists as 'partial' (or 'disabled: ...') and is never run; the board keeps working with what it had. Fix the cause and run the same command again: it replaces a slot that holds the same engine and fills partial ones first.";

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

fn u32_at(d: &[u8], o: usize) -> u32 {
	u32::from_le_bytes([d[o], d[o + 1], d[o + 2], d[o + 3]])
}

fn crc(d: &[u8]) -> u32 {
	crc32fast::hash(d)
}

/// A C string field (up to its first NUL).
fn c_str(b: &[u8]) -> String {
	latin1(b.split(|&c| c == 0).next().unwrap_or(&[]))
}

/// Reads and checks an engine package (nsc/package.h): its header and section table crcs, every
/// section's crc, the module image for `tag` and its header. Err names what is wrong.
pub fn read_package(path: &Path, tag: &str) -> Result<Package, String> {
	let data = std::fs::read(path).map_err(|e| e.to_string())?;
	parse_package(data, tag, path)
}

pub fn parse_package(data: Vec<u8>, tag: &str, path: &Path) -> Result<Package, String> {
	if data.len() < 64 || u32_at(&data, 0) != PACKAGE_MAGIC {
		return Err("not an engine package (no NSCP header)".into());
	}
	if crc(&data[..60]) != u32_at(&data, 60) {
		return Err("package header crc".into());
	}
	let abi = u32_at(&data, 8);
	let (n, table, size, table_crc) =
		(u32_at(&data, 16) as usize, u32_at(&data, 20) as usize, u32_at(&data, 24) as usize, u32_at(&data, 28));
	if size != data.len() {
		return Err(format!("the file has {} bytes, its header says {size}", data.len()));
	}
	if !(1..=32).contains(&n) || table + 48 * n > data.len() || crc(&data[table..table + 48 * n]) != table_crc {
		return Err("section table".into());
	}
	let (mut image, mut manifest) = (None, None);
	for i in 0..n {
		let e = table + 48 * i;
		let kind = u32_at(&data, e);
		let stag = c_str(&data[e + 4..e + 36]);
		let (off, sz, scrc) = (u32_at(&data, e + 36) as usize, u32_at(&data, e + 40) as usize, u32_at(&data, e + 44));
		if off.checked_add(sz).is_none_or(|end| end > data.len()) || crc(&data[off..off + sz]) != scrc {
			return Err(format!("section {i} ({stag}) crc"));
		}
		if kind == 2 && stag == tag {
			image = Some((off, sz));
		} else if kind == 1 {
			manifest = serde_json::from_slice::<serde_json::Value>(&data[off..off + sz]).ok();
		}
	}
	let Some((off, sz)) = image else { return Err(format!("no image for this board ({tag})")) };
	let h = &data[off..off + sz.min(256)];
	if h.len() < 256 || u32_at(h, 0) != MODULE_MAGIC || crc(&h[..252]) != u32_at(h, 252) {
		return Err("module header".into());
	}
	let m_abi = u32_at(h, 8);
	if m_abi != abi {
		return Err(format!("its module says ABI {m_abi}, the package {abi}"));
	}
	let presets = manifest.as_ref().and_then(|m| m.get("presets")).and_then(|p| p.as_array()).map(Vec::len);
	Ok(Package {
		id: c_str(&h[116..148]),
		version: c_str(&h[212..244]),
		abi: m_abi,
		image_size: u32_at(h, 72),
		stack: u32_at(h, 84),
		hot: u32_at(h, 88),
		stream: u32_at(h, 92),
		bulk: u32_at(h, 96),
		max_voices: u32_at(h, 100) as i32,
		presets,
		bytes: data,
		path: path.to_path_buf(),
	})
}

/// Stco: the slot limits (its first line, in its order) and the slots.
pub fn parse_slots(reply: &str) -> (Vec<(String, i64)>, BTreeMap<i32, ModuleSlot>) {
	let mut limits = Vec::new();
	let mut slots = BTreeMap::new();
	for line in reply.lines() {
		let line = line.trim();
		if let Some(rest) = line.strip_prefix("slot limits ") {
			let w: Vec<&str> = rest.split_whitespace().collect();
			limits = w.chunks(2).filter(|c| c.len() == 2).filter_map(|c| Some((c[0].to_string(), c[1].parse().ok()?))).collect();
		} else if let Some(s) = parse_module_slot(line) {
			slots.insert(s.slot, s);
		}
	}
	(limits, slots)
}

fn limit(limits: &[(String, i64)], name: &str) -> Option<i64> {
	limits.iter().find(|(k, _)| k == name).map(|(_, v)| *v)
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
			.next_back();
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
pub fn check_fits(p: &Package, limits: &[(String, i64)]) -> Vec<String> {
	let mut why = Vec::new();
	if let Some(a) = limit(limits, "abi")
		&& i64::from(p.abi) != a
	{
		why.push(format!("ABI {}, the board's is {a}", p.abi));
	}
	for (v, name) in [(p.image_size, "image"), (p.hot, "hot"), (p.stream, "stream"), (p.bulk, "bulk"), (p.stack, "stack")] {
		if let Some(l) = limit(limits, name)
			&& i64::from(v) > l
		{
			why.push(format!("{name} {v} over the board's {l}"));
		}
	}
	if let Some(n) = limit(limits, "voices")
		&& i64::from(p.max_voices) < n
	{
		why.push(format!("{} voices, the board plays {n}", p.max_voices));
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
pub fn install_one(link: &mut dyn Link, p: &Package, slot: Option<i32>, out: &mut dyn std::io::Write) -> Result<(), String> {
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
				Some(ModuleLine::Error(_)) => refused = Some(l.to_string()),
				_ => {}
			}
		}
	}
	if !begun {
		// (the board takes the announced bytes whatever it answers: in step again)
		let _ = link.write(data);
		link.read(Duration::from_secs(1));
		return Err(refused.unwrap_or_else(|| format!("no answer to Stci: {:?}", text.trim())));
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
		return Err(format!("m err {}", e.reason));
	}
	// the board's crc32 of what it got, at every 4 KB boundary before the last byte (its hex is
	// upper case: chprintf's)
	for g in &progress {
		let n = g.bytes.clamp(0, data.len() as i64) as usize;
		let want = crc32(data, 0, 0, Some(n));
		if g.bytes as usize > data.len() || g.crc != want {
			return Err(format!("the board's crc32 of its first {} bytes is {:08X}, the package's {want:08X}", g.bytes, g.crc));
		}
	}
	let tail = || {
		let t = text.trim();
		format!("{:?}", &t[t.floor_char_boundary(t.len().saturating_sub(200))..])
	};
	let Some(ModuleLine::Done(done)) = end else { return Err(format!("no answer after the package: {}", tail())) };
	let steps = (data.len() - 1) / 4096;
	if progress.len() != steps {
		return Err(format!("the board reported {} crc32s of the {steps} 4 KB steps: {}", progress.len(), tail()));
	}
	if (done.id.as_str(), done.version.as_str(), done.abi) != (p.id.as_str(), p.version.as_str(), p.abi as i32) {
		return Err(format!(
			"the board installed {} {} ABI {}, the package is {} {} ABI {}",
			done.id, done.version, done.abi, p.id, p.version, p.abi
		));
	}
	if let Some(k) = slot
		&& done.slot != k
	{
		return Err(format!("the board took slot {}, the plan said {k}", done.slot));
	}
	// read back: the slot as the board lists it now (Stco inspects it: its header, record, image crc)
	let (_, slots) = parse_slots(&link.command(b"o", Duration::from_secs(1)));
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
		return Err(format!("slot {} lists as {now} after the install, not {} {} ok", done.slot, p.id, p.version));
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
	let (_, slots) = parse_slots(&link.command(b"o", Duration::from_secs(1)));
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

/// The packages of `o.dir` in the install's order, each checked (no board needed). Err: REFUSED.
pub fn load_packages(o: &InstallOptions, out: &mut dyn std::io::Write) -> Result<Vec<Package>, String> {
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
		return Err(format!("REFUSED, nothing written:\n  {}", problems.join("\n  ")));
	}
	Ok(pkgs)
}

/// install-modules: the checks, the plan, the install (with --yes and a backup), the verify.
pub fn install_modules(
	o: &InstallOptions,
	link: &mut dyn FnMut() -> Result<Box<dyn Link>, String>,
	out: &mut dyn std::io::Write,
) -> Result<(), String> {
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
			return Err(format!("VERIFY FAILED:\n  {}", bad.join("\n  ")));
		}
		let _ = writeln!(out, "verified: {} engines installed, loaded and in the voice list", pkgs.len());
		return Ok(());
	}
	let (limits, slots) = parse_slots(&link.command(b"o", Duration::from_secs(1)));
	if limits.is_empty() {
		return Err("REFUSED, nothing written: the board doesn't list module slots (Stco): its firmware has no module store".into());
	}
	let _ = writeln!(out, "slot limits: {}", limits.iter().map(|(k, v)| format!("{k} {v}")).collect::<Vec<_>>().join(" "));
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
		return Err(format!(
			"REFUSED, nothing written: engines built into this firmware: {built_in:?}. Flash the strisy image (strisy built in, every engine a module) first"
		));
	}
	let bad: Vec<String> = pkgs.iter().flat_map(|p| check_fits(p, &limits).into_iter().map(move |w| format!("{}: {w}", p.id))).collect();
	if !bad.is_empty() {
		return Err(format!("REFUSED, nothing written: the board's limits:\n  {}", bad.join("\n  ")));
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
		return Err(format!("REFUSED, nothing written: not enough free slots for {} (erase one with: striso cmd z<NN>)", short.join(", ")));
	}
	let _ = writeln!(
		out,
		"\n!! This WRITES THE BOARD'S FLASH: bank 2, sectors 2-6 (the module slots), with the firmware's own flash\n!! driver. A slot's sector holds three slots: its neighbours are staged in RAM and written back. The preset\n!! store (sectors 0-1) and devspec (sector 7: serial, calibration) are never touched. Back up the board's\n!! firmware first (striso backup: CURRENT.UF2) and keep the board powered and connected throughout."
	);
	if !o.yes {
		return Err("not written: run again with --yes and --backup <CURRENT.UF2 backup> (or --backup-done)".into());
	}
	if !o.virtual_board {
		if let Some(b) = &o.backup {
			let bv = if b.is_file() { std::fs::read(b).ok().and_then(|d| crate::uf2::uf2_version(&d)) } else { None };
			let Some(bv) = bv else { return Err(format!("REFUSED, nothing written: {} isn't a firmware UF2 backup", b.display())) };
			if ver.is_empty() || !ver.contains(&bv) {
				return Err(format!(
					"REFUSED, nothing written: the backup is {bv}, the board runs {}",
					if ver.is_empty() { "?" } else { &ver }
				));
			}
			let _ = writeln!(out, "backup: {} ({bv})", b.display());
		} else if !o.backup_done {
			return Err("REFUSED, nothing written: no firmware backup: --backup <CURRENT.UF2 backup> or --backup-done".into());
		}
	}
	let mut done: Vec<&str> = Vec::new();
	for (p, k, _) in &plan {
		if let Err(why) = install_one(link, p, *k, out) {
			if why.starts_with("m err erase failed") && done.is_empty() {
				return Err(format!(
					"STOPPED at {}: {why}\nthis firmware doesn't write bank 2 (built without STRISO_BANK2_WRITES): flash the image with bank-2 writes on, then run this again. Nothing was changed.",
					p.id
				));
			}
			let _ = writeln!(out, "STOPPED at {} (slot {}): {why}", p.id, k.map_or("-".into(), |k| k.to_string()));
			let rest: Vec<&str> = plan[done.len()..].iter().map(|(q, _, _)| q.id.as_str()).collect();
			let _ = writeln!(
				out,
				"installed before it: {}; not installed: {}",
				if done.is_empty() { "none".into() } else { done.join(", ") },
				rest.join(", ")
			);
			let diag = link.command(b"b", Duration::from_millis(500));
			let _ = writeln!(
				out,
				"bank 2's flash controller now (read only, Stcb):\n  {}",
				diag.trim().lines().collect::<Vec<_>>().join("\n  ")
			);
			return Err(INSTALL_RECOVERY.into());
		}
		done.push(&p.id);
	}
	let _ = writeln!(out, "installed {}: {}", done.len(), done.join(", "));
	if link.reboot()? {
		let bad = verify_installed(link, &pkgs, out);
		if !bad.is_empty() {
			return Err(format!("VERIFY FAILED after the reboot:\n  {}", bad.join("\n  ")));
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
pub fn show_slots(link: &mut dyn Link, out: &mut dyn std::io::Write) -> Result<(), String> {
	let (limits, slots) = parse_slots(&link.command(b"o", Duration::from_secs(1)));
	if limits.is_empty() && slots.is_empty() {
		return Err("the board doesn't list module slots (Stco): its firmware has no module store".into());
	}
	let (engines, errs) = parse_engines(&link.command(b"e", Duration::from_secs(1)));
	let _ = writeln!(out, "slot limits: {}", limits.iter().map(|(k, v)| format!("{k} {v}")).collect::<Vec<_>>().join(" "));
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

	/// An engine package (nsc/package.h) with one image section for `tag`.
	pub fn make_package(eid: &str, version: &str, abi: u32, image_size: u32, tag: &str) -> Vec<u8> {
		let mut h = vec![0u8; 256];
		h[0..4].copy_from_slice(&MODULE_MAGIC.to_le_bytes());
		h[4..6].copy_from_slice(&1u16.to_le_bytes());
		h[6..8].copy_from_slice(&256u16.to_le_bytes());
		h[8..12].copy_from_slice(&abi.to_le_bytes());
		for (k, v) in [image_size, 0, 1, 400, 4000, 0, 0].iter().enumerate() {
			h[72 + 4 * k..76 + 4 * k].copy_from_slice(&v.to_le_bytes());
		}
		h[100..104].copy_from_slice(&10i32.to_le_bytes());
		h[116..116 + eid.len()].copy_from_slice(eid.as_bytes());
		h[212..212 + version.len()].copy_from_slice(version.as_bytes());
		let c = crc(&h[..252]);
		h[252..256].copy_from_slice(&c.to_le_bytes());
		let mut image = h;
		image.extend((0..image_size).map(|i| (i.wrapping_mul(7) & 0xFF) as u8));
		let (table_at, data_at) = (64u32, 64u32 + 48);
		let mut sec = Vec::new();
		sec.extend_from_slice(&2u32.to_le_bytes());
		let mut t = [0u8; 32];
		t[..tag.len()].copy_from_slice(tag.as_bytes());
		sec.extend_from_slice(&t);
		for v in [data_at, image.len() as u32, crc(&image)] {
			sec.extend_from_slice(&v.to_le_bytes());
		}
		let mut head = vec![0u8; 64];
		head[0..4].copy_from_slice(&PACKAGE_MAGIC.to_le_bytes());
		head[4..6].copy_from_slice(&1u16.to_le_bytes());
		head[6..8].copy_from_slice(&64u16.to_le_bytes());
		for (k, v) in [abi, 0, 1, table_at, data_at + image.len() as u32, crc(&sec)].iter().enumerate() {
			head[8 + 4 * k..12 + 4 * k].copy_from_slice(&v.to_le_bytes());
		}
		let c = crc(&head[..60]);
		head[60..64].copy_from_slice(&c.to_le_bytes());
		[head, sec, image].concat()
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
		t: Duration,
	}

	impl FakeBoard {
		pub fn new() -> Self {
			Self { slots: (0..15).map(|k| (k, None)).collect(), built_in: vec!["strisy".into()], image_limit: 43360, ..Default::default() }
		}

		fn finish(&mut self) {
			let h = &self.rx[112..112 + 256];
			let (eid, ver, size) = (c_str(&h[116..148]), c_str(&h[212..244]), u32_at(h, 72));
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
			self.slots.insert(k, Some((eid.clone(), ver.clone(), 8, size)));
			if self.faulted == Some(k) {
				self.faulted = None; // (a new install replaces the fault mark)
			}
			self.writes += 1;
			self.out += &format!("m ok {k} {eid} {ver} 8\r\n");
		}
	}

	impl Link for FakeBoard {
		fn write(&mut self, b: &[u8]) -> Result<(), String> {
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
					let mut c = crc(&self.rx[..got]);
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
				self.need = u32_at(b, 5) as usize;
				self.rx.clear();
				self.installs += 1;
				self.out += "m begin ok armv7em-fpv5-d16-softfp 15\r\n";
			} else if !b.starts_with(b"Stc") {
				self.stray += b.len();
			} else if b == b"StcV" {
				self.out += "Striso_v2.2.4-strisy\r\n";
			} else if b == b"Stco" {
				self.out +=
					&format!("slot limits hot 24576 stream 102400 bulk 163840 stack 3072 voices 10 abi 8 image {}\r\n", self.image_limit);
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
				self.out += "bank2 writes on cr2 00000031\r\n";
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

		fn present(&mut self) -> bool {
			true
		}

		fn drive(&mut self) -> Result<Option<PathBuf>, String> {
			Ok(None)
		}

		fn disconnect(&mut self) {}

		fn reboot(&mut self) -> Result<bool, String> {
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
		fn write(&mut self, b: &[u8]) -> Result<(), String> {
			self.0.borrow_mut().write(b)
		}
		fn read(&mut self, t: Duration) -> Vec<u8> {
			self.0.borrow_mut().read(t)
		}
		fn sleep(&mut self, d: Duration) {
			self.0.borrow_mut().sleep(d)
		}
		fn present(&mut self) -> bool {
			true
		}
		fn drive(&mut self) -> Result<Option<PathBuf>, String> {
			Ok(None)
		}
		fn disconnect(&mut self) {}
		fn reboot(&mut self) -> Result<bool, String> {
			self.0.borrow_mut().reboot()
		}
		fn label(&self) -> String {
			"fake".into()
		}
		fn clock(&mut self) -> Duration {
			self.0.borrow_mut().clock()
		}
	}

	fn run_install(board: &Shared, args: InstallOptions, ids: &[&str]) -> Result<(), String> {
		let tmp = crate::testing::TempDir::new("install");
		for i in ids {
			std::fs::write(
				tmp.path().join(format!("{i}.awvapkg")),
				make_package(i, "6e18fbb", 8, if *i == "huge" { 50000 } else { 9000 }, BOARD_TAG),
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
		assert!(r.starts_with("not written") && b.0.borrow().installs == 0, "{r}");
		let r = run_install(&b, InstallOptions { yes: true, ..Default::default() }, &IDS).unwrap_err();
		assert!(r.starts_with("REFUSED") && r.contains("backup") && b.0.borrow().installs == 0, "{r}");
		let tmp = crate::testing::TempDir::new("notuf2");
		let f = tmp.path().join("x.uf2");
		std::fs::write(&f, b"not a uf2").unwrap();
		let r = run_install(&b, InstallOptions { yes: true, backup: Some(f), ..Default::default() }, &IDS).unwrap_err();
		assert!(r.starts_with("REFUSED") && b.0.borrow().installs == 0, "{r}");
		// a backup of another firmware than the board's
		let f = tmp.path().join("other.uf2");
		std::fs::write(
			&f,
			crate::uf2::tests::block(crate::uf2::APP_START, b"striso_control_2026-01-01_v1.0.0\r\n", 0, 1, crate::uf2::FAMILY),
		)
		.unwrap();
		let r = run_install(&b, InstallOptions { yes: true, backup: Some(f.clone()), ..Default::default() }, &IDS).unwrap_err();
		assert!(r.starts_with("REFUSED") && r.contains("the backup is 2026-01-01_v1.0.0") && b.0.borrow().installs == 0, "{r}");
		// the board's own
		std::fs::write(
			&f,
			crate::uf2::tests::block(crate::uf2::APP_START, b"striso_control_Striso_v2.2.4-strisy\r\n", 0, 1, crate::uf2::FAMILY),
		)
		.unwrap();
		run_install(&b, InstallOptions { yes: true, backup: Some(f), ..Default::default() }, &IDS).unwrap();
	}

	#[test]
	fn refuses_a_firmware_with_engines_built_in_and_a_package_over_the_slot() {
		let b = board(|b| b.built_in = vec!["strisy".into(), "va".into(), "modal".into()]);
		let r = run_install(&b, yes(), &IDS).unwrap_err();
		assert!(r.starts_with("REFUSED") && r.contains("built into") && b.0.borrow().installs == 0, "{r}");
		let b = board(|b| b.image_limit = 8000);
		let r = run_install(&b, yes(), &IDS).unwrap_err();
		assert!(r.starts_with("REFUSED") && r.contains("image 9000 over") && b.0.borrow().installs == 0, "{r}");
		let b = board(|b| b.slots = (0..2).map(|k| (k, None)).collect());
		let r = run_install(&b, yes(), &IDS).unwrap_err();
		assert!(r.starts_with("REFUSED") && r.contains("not enough free slots for bowed") && b.0.borrow().installs == 0, "{r}");
	}

	#[test]
	fn stops_at_the_first_error() {
		let b = board(|b| b.mode = Mode::EraseFailed);
		let r = run_install(&b, yes(), &IDS).unwrap_err();
		assert!(r.contains("STRISO_BANK2_WRITES") && r.contains("Nothing was changed"), "{r}");
		assert_eq!((b.0.borrow().installs, b.0.borrow().writes), (1, 0));
		let b = board(|b| b.mode = Mode::BadCrc);
		let r = run_install(&b, yes(), &IDS).unwrap_err();
		assert!(r.starts_with("recovery:"), "{r}");
		assert_eq!(slot_ids(&b, &[0, 1]), [Some("va".into()), None]);
		assert_eq!(b.0.borrow().installs, 2);
		// m err timeout: no more of the package (the board would read it as commands)
		let b = board(|b| b.mode = Mode::Timeout);
		let r = run_install(&b, yes(), &IDS).unwrap_err();
		assert!(r.starts_with("recovery:"), "{r}");
		assert_eq!((slot_ids(&b, &[0]), b.0.borrow().installs, b.0.borrow().stray), (vec![None], 1, 0));
		// the board's crc32 reports missing: none checked is no check
		let b = board(|b| b.mode = Mode::NoProgress);
		let r = run_install(&b, yes(), &IDS).unwrap_err();
		assert!(r.starts_with("recovery:") && b.0.borrow().installs == 1, "{r}");
	}

	#[test]
	fn a_faulted_module_is_named_and_replaced_by_its_install() {
		let b = board(|_| {});
		run_install(&b, yes(), &IDS).unwrap();
		b.0.borrow_mut().faulted = Some(1);
		b.0.borrow_mut().reboot().unwrap();
		let r = run_install(&b, InstallOptions { verify: true, ..Default::default() }, &IDS).unwrap_err();
		assert!(
			r.starts_with("VERIFY FAILED")
				&& r.contains("modal: slot 1 is modal 6e18fbb disabled faulted (pc 0x00001234")
				&& r.contains("faulted when it ran"),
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
		let tmp = crate::testing::TempDir::new("dry");
		std::fs::write(tmp.path().join("va.awvapkg"), make_package("va", "6e18fbb", 8, 20000, BOARD_TAG)).unwrap();
		let mut bad = make_package("modal", "6e18fbb", 8, 20000, BOARD_TAG);
		bad[500] ^= 0xFF;
		std::fs::write(tmp.path().join("modal.awvapkg"), &bad).unwrap();
		let o = InstallOptions {
			dir: tmp.path().into(),
			order: Some(vec!["va".into(), "modal".into()]),
			dry_run: true,
			tag: BOARD_TAG.into(),
			..Default::default()
		};
		let r = install_modules(&o, &mut || Err("no board in a dry run".into()), &mut Vec::new()).unwrap_err();
		assert!(r.starts_with("REFUSED") && r.contains("modal.awvapkg: section 0"), "{r}");
		std::fs::write(tmp.path().join("modal.awvapkg"), make_package("modal", "6e18fbb", 8, 20000, BOARD_TAG)).unwrap();
		let mut out = Vec::new();
		install_modules(&o, &mut || Err("no board in a dry run".into()), &mut out).unwrap();
		assert!(String::from_utf8(out).unwrap().contains("plan on an empty board: slot 0: va, slot 1: modal"));
		// another board's image only
		let o = InstallOptions { tag: "x86_64-windows".into(), ..o };
		let r = install_modules(&o, &mut || Err("no board".into()), &mut Vec::new()).unwrap_err();
		assert!(r.contains("no image for this board (x86_64-windows)"), "{r}");
	}

	#[test]
	fn a_package_is_read_and_checked() {
		let d = make_package("va", "6e18fbb", 8, 20000, BOARD_TAG);
		let p = parse_package(d.clone(), BOARD_TAG, Path::new("va.awvapkg")).unwrap();
		assert_eq!(
			(p.id.as_str(), p.version.as_str(), p.abi, p.image_size, p.stack, p.hot, p.max_voices),
			("va", "6e18fbb", 8, 20000, 400, 4000, 10)
		);
		let mut short = d.clone();
		short.pop();
		assert!(parse_package(short, BOARD_TAG, Path::new("x")).unwrap_err().contains("its header says"));
		let mut head = d.clone();
		head[10] ^= 1;
		assert_eq!(parse_package(head, BOARD_TAG, Path::new("x")).unwrap_err(), "package header crc");
		assert!(parse_package(b"nothing".to_vec(), BOARD_TAG, Path::new("x")).unwrap_err().contains("no NSCP header"));
	}

	#[test]
	fn the_plan_is_the_boards_pick() {
		let (_, slots) = parse_slots(
			"slot limits abi 8 image 43360\r\nslot 0 va 1 8 100 ok\r\nslot 1 partial\r\nslot 2 modal 1 8 100 disabled: faulted (pc 0x1, cfsr 0x2)\r\nslot 3 empty\r\nslot end\r\n",
		);
		let pkgs: Vec<Package> = ["modal", "bowed", "wind", "va", "ep"]
			.iter()
			.map(|i| parse_package(make_package(i, "2", 8, 100, BOARD_TAG), BOARD_TAG, Path::new(i)).unwrap())
			.collect();
		let plan: Vec<Option<i32>> = predict_slots(&slots, &pkgs).iter().map(|x| x.1).collect();
		assert_eq!(plan, [Some(2), Some(1), Some(3), Some(0), None]);
		assert!(faulted(&slots[&2]) && !faulted(&slots[&0]));
	}
}
