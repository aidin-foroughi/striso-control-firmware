//! The board checks over the console, read only: the smoke test (a line per check, PASS or FAIL)
//! and the scanner check (StcE's counters: every scan processed exactly once).
use std::sync::LazyLock;
use std::time::Duration;

use regex::Regex;
use striso_proto::protocol::{parse_load, select_voice_command};

use crate::board::SHORT;
use crate::error::{Error, Result};
use crate::link::Link;

/// StcE's counters (key_scanner.h).
pub const FIELDS: [&str; 8] = ["scans", "frames", "seq_gaps", "overruns", "lost_wakeups", "queue_full", "off_retries", "msg_underruns"];

/// The StcE counters there are, by name.
pub fn parse_scan(text: &str) -> Vec<(&'static str, u64)> {
	FIELDS
		.iter()
		.filter_map(|name| {
			let re = Regex::new(&format!(r"\b{name} (\d+)")).ok()?;
			Some((*name, re.captures(text)?[1].parse().ok()?))
		})
		.collect()
}

fn get(c: &[(&str, u64)], name: &str) -> Option<u64> {
	c.iter().find(|(k, _)| *k == name).map(|(_, v)| *v)
}

/// The problems (empty: pass) and a summary line, from two StcE reads: frames == scans (+-1: a read
/// can fall between the interrupt finishing a scan and the thread), no overruns, no seq gaps (a
/// wrapped, i.e. negative, count is a bug of the hand-over), no full queue. lost_wakeups is
/// reported, not checked (the columns the thread's second check under the lock caught).
pub fn check_scan(before: &[(&str, u64)], after: &[(&str, u64)]) -> (Vec<String>, String) {
	let d: Vec<(&str, u64)> =
		FIELDS.iter().filter_map(|k| Some((*k, (get(after, k)?.wrapping_sub(get(before, k)?)) & 0xFFFF_FFFF))).collect();
	let missing: Vec<&str> = ["scans", "frames", "seq_gaps", "overruns"].into_iter().filter(|k| get(&d, k).is_none()).collect();
	if !missing.is_empty() {
		return (vec![format!("StcE without {}", missing.join(", "))], String::new());
	}
	let mut problems = Vec::new();
	let (frames, scans) = (get(&d, "frames").unwrap_or(0), get(&d, "scans").unwrap_or(0));
	if frames.abs_diff(scans) > 1 {
		problems.push(format!("frames {frames} for {scans} scans: each scan must be processed exactly once"));
	}
	for k in ["seq_gaps", "overruns", "queue_full"] {
		let v = get(&d, k).unwrap_or(0);
		if v != 0 {
			let signed = if v < 1 << 31 { v as i64 } else { v as i64 - (1i64 << 32) };
			problems.push(format!("{k} {signed}{}", if signed < 0 { " (wrapped negative: a hand-over bug)" } else { "" }));
		}
	}
	if get(after, "seq_gaps").unwrap_or(0) >= 1 << 31 {
		problems.push(format!("seq_gaps is {} since boot: negative, wrapped", get(after, "seq_gaps").unwrap_or(0)));
	}
	let summary = d.iter().map(|(k, v)| format!("{k} {v}")).collect::<Vec<_>>().join(", ");
	(problems, summary)
}

/// check-scan: StcE, `seconds` later again (nobody needs to play; playing is fine too).
pub fn scan_check(link: &mut dyn Link, seconds: f64, out: &mut dyn std::io::Write) -> Result<()> {
	let a = link.command(b"E", SHORT);
	if !a.contains("scan scans") {
		let asked = "StcE (a firmware without the scanner counters has none)";
		return Err(if a.trim().is_empty() { Error::no_reply(asked) } else { Error::malformed(asked, a.trim()) });
	}
	let _ = writeln!(out, "StcE, then again in {seconds:.0} s...");
	let _ = out.flush();
	link.sleep(Duration::from_secs_f64(seconds));
	let b = link.command(b"E", SHORT);
	let (problems, summary) = check_scan(&parse_scan(&a), &parse_scan(&b));
	let _ = writeln!(out, "over {seconds:.0} s: {summary}");
	let _ = writeln!(out, "{}", b.trim());
	for p in &problems {
		let _ = writeln!(out, "FAIL {p}");
	}
	if problems.is_empty() {
		let _ = writeln!(out, "scanner: every scan exactly once");
		Ok(())
	} else {
		Err(Error::Failed("scanner check FAILED".into()))
	}
}

/// StcW n: the two-byte voice select (little endian), without "Stc".
fn w(n: i32) -> Vec<u8> {
	select_voice_command(n).map(|c| c[3..].to_vec()).unwrap_or_default()
}

/// (index, name, current) of every voice entry (Stcv); Err: why there is no list.
fn voices(link: &mut dyn Link) -> std::result::Result<Vec<(i32, String, bool)>, String> {
	crate::board::voices(link).map(|vs| vs.into_iter().map(|v| (v.index, v.name, v.current)).collect()).map_err(|e| e.to_string())
}

/// The smoke test: by default it only reads the board's state and leaves it as it found it.
pub struct Smoke<'a> {
	link: &'a mut dyn Link,
	out: &'a mut dyn FnMut(String),
	pub failures: usize,
}

impl<'a> Smoke<'a> {
	pub fn new(link: &'a mut dyn Link, out: &'a mut dyn FnMut(String)) -> Self {
		Self { link, out, failures: 0 }
	}

	fn result(&mut self, ok: bool, name: &str, detail: &str) -> bool {
		if !ok {
			self.failures += 1;
		}
		(self.out)(format!("{} {name}: {detail}", if ok { "PASS" } else { "FAIL" }));
		ok
	}

	/// StcV: the firmware version and the board's UID.
	pub fn version(&mut self) -> bool {
		static RE: LazyLock<Regex> = LazyLock::new(|| Regex::new(r"^\S+ [0-9A-F]{24} ").expect("a regex"));
		let r = self.link.command(b"V", SHORT);
		let first = r.trim().lines().next().unwrap_or("").to_string();
		self.result(RE.is_match(&first), "version", if first.is_empty() { "no reply to StcV" } else { &first })
	}

	/// StcY: the board's state in one line.
	pub fn state(&mut self) -> bool {
		let r = self.link.command(b"Y", SHORT).trim().to_string();
		let ok = r.starts_with("Y ") && r.contains("voice=") && r.lines().count() == 1;
		self.result(ok, "state", if r.is_empty() { "no reply to StcY" } else { &r })
	}

	/// StcX: the settings-key layout ("X keys <n>", a line per key, "X end").
	pub fn layout(&mut self) -> bool {
		static HEAD: LazyLock<Regex> = LazyLock::new(|| Regex::new(r"^X keys (\d+)$").expect("a regex"));
		static KEY: LazyLock<Regex> = LazyLock::new(|| Regex::new(r"^X \d+ ").expect("a regex"));
		let r = self.link.command(b"X", SHORT);
		let lines: Vec<&str> = r.trim().lines().map(str::trim_end).collect();
		if lines.is_empty() {
			return self.result(false, "layout", "no reply to StcX");
		}
		let n: Option<usize> = HEAD.captures(lines[0]).and_then(|m| m[1].parse().ok());
		let keys = (lines.len() >= 2 && lines[lines.len() - 1] == "X end").then(|| &lines[1..lines.len() - 1]);
		let ok = n.is_some() && keys.is_some_and(|k| Some(k.len()) == n && k.iter().all(|l| KEY.is_match(l)));
		let detail = match keys {
			Some(k) => format!("{}, {} key lines", lines[0], k.len()),
			None => format!("{}, no 'X end'", lines[0]),
		};
		self.result(ok, "layout", &detail)
	}

	/// StcH: the current voice's hero parameters and the effects'.
	pub fn heroes(&mut self) -> bool {
		static RE: LazyLock<Regex> = LazyLock::new(|| Regex::new(r"^H \d+ .*\|").expect("a regex"));
		let r = self.link.command(b"H", SHORT).trim().to_string();
		self.result(RE.is_match(&r) && r.lines().count() == 1, "heroes", if r.is_empty() { "no reply to StcH" } else { &r })
	}

	/// StcW to the next voice entry, its reply and StcY's voice; then StcW back, and 'v' marks it
	/// current again.
	pub fn voice_w(&mut self) -> bool {
		let vs = match voices(self.link) {
			Ok(vs) => vs,
			Err(e) => return self.result(false, "voice W", &format!("the voice list ('v'): {e}")),
		};
		let Some(here) = vs.iter().find(|v| v.2).map(|v| v.0) else {
			return self.result(false, "voice W", "no voice marked current in the voice list ('v')");
		};
		let pos = vs.iter().position(|v| v.0 == here).unwrap_or(0);
		let there = vs[(pos + 1) % vs.len()].0;
		let r = self.link.command(&w(there), SHORT).trim().to_string();
		if r.is_empty() {
			return self.result(false, "voice W", &format!("no reply to StcW {there} (firmware before StcW?)"));
		}
		let mut ok = r.starts_with(&format!("voice {there} ")) && self.link.command(b"Y", SHORT).contains(&format!(" voice={there} "));
		let back = self.link.command(&w(here), SHORT).trim().to_string();
		ok = ok && back.starts_with(&format!("voice {here} "));
		let now: Vec<i32> = match voices(self.link) {
			Ok(vs) => vs.iter().filter(|v| v.2).map(|v| v.0).collect(),
			Err(e) => return self.result(false, "voice W", &format!("back to {here}, the voice list ('v'): {e}")),
		};
		ok = ok && now == [here];
		self.result(ok, "voice W", &format!("{there}: \"{r}\", back to {here}: \"{back}\", current now {now:?}"))
	}

	/// StcE, then again after `seconds` idle: every scan processed exactly once.
	pub fn scan(&mut self, seconds: f64) -> bool {
		let a = self.link.command(b"E", SHORT);
		if !a.contains("scan scans") {
			return self.result(false, "scan", "no StcE reply (firmware without the scanner counters?)");
		}
		self.link.sleep(Duration::from_secs_f64(seconds));
		let b = self.link.command(b"E", SHORT);
		let (problems, summary) = check_scan(&parse_scan(&a), &parse_scan(&b));
		let more = if problems.is_empty() { String::new() } else { format!(" | {}", problems.join("; ")) };
		self.result(problems.is_empty(), "scan", &format!("over {} s idle: {summary}{more}", crate::board::g(seconds)))
	}

	/// Steps every voice entry with StcW and reads the synth's load since the switch (StcL: its peak
	/// block, which contains the switch); then back to the voice it had. Plays nothing.
	pub fn switch_all(&mut self, settle: Duration) -> bool {
		let vs = match voices(self.link) {
			Ok(vs) => vs,
			Err(e) => return self.result(false, "switch all", &format!("the voice list ('v'): {e}")),
		};
		let Some(cur) = vs.iter().find(|v| v.2).map(|v| v.0) else {
			return self.result(false, "switch all", "no voice marked current in the voice list ('v')");
		};
		let (mut worst, mut over, mut budget) = ((-1i64, String::new()), Vec::new(), 0i64);
		for (n, name, _) in &vs {
			self.link.command(b"L", SHORT); // (resets the load counters)
			let r = self.link.command(&w(*n), SHORT).trim().to_string();
			self.link.sleep(settle);
			let pb = self.link.command(b"L", SHORT).lines().find_map(parse_load);
			let Some(l) = pb.filter(|_| r.starts_with(&format!("voice {n} "))) else {
				over.push(format!("{n} {name}: {}", if r.is_empty() { "no reply" } else { &r }));
				continue;
			};
			budget = l.budget;
			(self.out)(format!("     {n:3} {name:28} peak {:7} of {} cycles ({:5.1} %)", l.peak, l.budget, l.peak_pct()));
			if (l.peak, name) > (worst.0, &worst.1) {
				worst = (l.peak, name.clone());
			}
			if l.peak >= l.budget {
				over.push(format!("{n} {name}: peak {} of {}", l.peak, l.budget));
			}
		}
		let back = self.link.command(&w(cur), SHORT).trim().to_string();
		let ok = over.is_empty() && back.starts_with(&format!("voice {cur} "));
		let detail = format!("{} voices, the highest peak {} cycles ({}) of {budget}; back to {cur}", vs.len(), worst.0, worst.1);
		let more = if over.is_empty() { String::new() } else { format!(" | {}", over.join("; ")) };
		self.result(ok, "switch all", &format!("{detail}{more}"))
	}

	/// Every check; Err when one failed.
	pub fn run(&mut self, scan_seconds: f64, switch_all: bool) -> Result<()> {
		self.version();
		self.state();
		self.layout();
		self.heroes();
		self.voice_w();
		self.scan(scan_seconds);
		if switch_all {
			self.switch_all(Duration::from_millis(250));
		}
		let end = if self.failures == 0 { "all passed".to_string() } else { format!("{} FAILED", self.failures) };
		(self.out)(format!("board smoke: {end}"));
		if self.failures == 0 { Ok(()) } else { Err(Error::Failed(format!("board smoke: {} FAILED", self.failures))) }
	}
}

#[cfg(test)]
mod tests {
	use super::*;
	use std::path::PathBuf;

	const BOOT: &str = "scan scans 0 frames 0 seq_gaps 0 overruns 0 lost_wakeups 0\nscan queue_full 0 off_retries 0 msg_underruns 0\n";
	// combined c5358f7 right after boot, idle (the S3 hand-over bug)
	const TWICE: &str = "scan scans 7052 frames 13430 seq_gaps 4294960917 overruns 6379 lost_wakeups 61\nscan queue_full 0 off_retries 0 msg_underruns 0\nscan cycles n 7051 min 636195 max 639345 mean 637318\nscan callbacks_hist base 24: 52:7051\n";
	const GOOD_A: &str =
		"scan scans 20000 frames 20000 seq_gaps 0 overruns 0 lost_wakeups 3\nscan queue_full 0 off_retries 0 msg_underruns 0\n";
	const GOOD_B: &str =
		"scan scans 38810 frames 38809 seq_gaps 0 overruns 0 lost_wakeups 5\nscan queue_full 0 off_retries 0 msg_underruns 0\n";

	#[test]
	fn a_scan_counted_twice_fails_a_healthy_one_passes() {
		assert_eq!(get(&parse_scan(TWICE), "seq_gaps"), Some(4294960917));
		let (problems, _) = check_scan(&parse_scan(BOOT), &parse_scan(TWICE));
		let text = problems.join(" ");
		assert!(text.contains("exactly once") && text.contains("overruns 6379") && text.contains("wrapped"), "{problems:?}");
		let (problems, summary) = check_scan(&parse_scan(GOOD_A), &parse_scan(GOOD_B));
		assert!(problems.is_empty(), "{problems:?}");
		assert!(summary.contains("scans 18810") && summary.contains("lost_wakeups 2"), "{summary}");
		assert!(!check_scan(&parse_scan(GOOD_A), &[]).0.is_empty());
	}

	const NAMES: [&str; 4] = ["strisy", "va:classic", "va:pad", "modal:vibraphone"];
	const LAYOUT: &str = "X keys 2\r\nX 0 switch midi - - - k MPE|MPE\r\nX 1 switch voice - va 401400 k va|va\r\nX end\r\n";

	/// The console as the firmware answers the smoke test's commands.
	struct Board {
		voice: usize,
		has_w: bool,
		twice: bool,
		peak: i64,
		layout: String,
		scans: u64,
		out: String,
	}

	impl Board {
		fn new() -> Self {
			Self { voice: 1, has_w: true, twice: false, peak: 100000, layout: LAYOUT.into(), scans: 1000, out: String::new() }
		}

		fn answer(&mut self, c: &[u8]) -> String {
			match c {
				b"V" => "2026-10-25_v2.2.4-300-g3f59bf6_all 564952544C41555400000001 Striso board\r\nCalibration date: x\r\n".into(),
				b"Y" => format!("Y 1 voice={} midi=mpe ch=2 voices=10\r\n", self.voice),
				b"X" => self.layout.clone(),
				b"H" => format!("H {} cut_base res | rvmix dlmix\r\n", self.voice),
				b"v" => {
					let list: String =
						NAMES.iter().enumerate().map(|(n, s)| format!("{} {n} {s}\r\n", if n == self.voice { '*' } else { ' ' })).collect();
					list + "v end\r\n"
				}
				[b'W', lo, hi] => {
					if !self.has_w {
						return String::new();
					}
					let n = *lo as usize | (*hi as usize) << 8;
					if n >= NAMES.len() {
						return format!("no voice {n}\r\n");
					}
					self.voice = n;
					format!("voice {n} {}\r\n", NAMES[n])
				}
				b"E" => {
					self.scans += 5000;
					let frames = self.scans * if self.twice { 2 } else { 1 };
					format!(
						"scan scans {} frames {frames} seq_gaps 0 overruns 0 lost_wakeups 1\r\nscan queue_full 0 off_retries 0 msg_underruns 0\r\n",
						self.scans
					)
				}
				b"L" => format!("synth blocks 300 avg 50000 peak {} budget 266666 cycles\r\n", self.peak + 1000 * self.voice as i64),
				_ => String::new(),
			}
		}
	}

	impl Link for Board {
		fn write(&mut self, b: &[u8]) -> Result<()> {
			let a = self.answer(b.strip_prefix(b"Stc").unwrap_or(b));
			self.out += &a;
			Ok(())
		}
		fn read(&mut self, _: Duration) -> Vec<u8> {
			std::mem::take(&mut self.out).into_bytes()
		}
		fn sleep(&mut self, _: Duration) {}
		fn present(&mut self) -> Result<bool> {
			Ok(true)
		}
		fn drive(&mut self) -> Result<Option<PathBuf>> {
			Ok(None)
		}
		fn disconnect(&mut self) {}
		fn label(&self) -> String {
			"fake".into()
		}
		fn clock(&mut self) -> Duration {
			Duration::ZERO
		}
	}

	fn run(mut b: Board, switch_all: bool) -> (Result<()>, Vec<String>, Board) {
		let mut lines = Vec::new();
		let r = Smoke::new(&mut b, &mut |l| lines.push(l)).run(1.0, switch_all);
		(r, lines, b)
	}

	#[test]
	fn every_check_passes_on_a_healthy_board_and_leaves_its_voice() {
		let (r, lines, b) = run(Board::new(), true);
		assert!(r.is_ok(), "{lines:?}");
		assert!(lines.iter().all(|l| l.starts_with("PASS") || l.starts_with("     ") || l.starts_with("board smoke")), "{lines:?}");
		assert_eq!(lines.iter().filter(|l| l.starts_with("PASS")).count(), 7, "{lines:?}");
		assert!(lines.iter().any(|l| l.contains("the highest peak 103000 cycles (modal:vibraphone)")), "{lines:?}");
		assert_eq!(b.voice, 1, "left as it was");
	}

	#[test]
	fn a_board_without_w_a_scan_counted_twice_a_bad_layout_and_an_overload_fail() {
		let (r, lines, _) = run(Board { has_w: false, ..Board::new() }, false);
		assert!(r.is_err() && lines.iter().any(|l| l.starts_with("FAIL voice W") && l.contains("before StcW")), "{lines:?}");
		let (r, lines, _) = run(Board { twice: true, ..Board::new() }, false);
		assert!(r.is_err() && lines.iter().any(|l| l.starts_with("FAIL scan") && l.contains("exactly once")), "{lines:?}");
		for bad in [
			"X keys 2\r\nX 0 switch midi - - k MPE|MPE\r\nX 1 voice - - k va|va\r\n", // no end line
			"X keys 3\r\nX 0 switch midi - - k MPE|MPE\r\nX 1 voice - - k va|va\r\nX end\r\n", // one key short
		] {
			let (r, lines, _) = run(Board { layout: bad.into(), ..Board::new() }, false);
			assert!(r.is_err() && lines.iter().any(|l| l.starts_with("FAIL layout")), "{lines:?}");
		}
		let (r, lines, _) = run(Board { peak: 270000, ..Board::new() }, true);
		assert!(r.is_err() && lines.iter().any(|l| l.starts_with("FAIL switch all")), "{lines:?}");
	}
}
