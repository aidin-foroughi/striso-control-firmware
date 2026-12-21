//! Recordings from the board, read only (the stream is switched on, and off again at the end):
//! the key stream as CSV (record-keys), the raw key scans with the stream (record-raw, for the
//! scanner's exact replay on the PC), and every key's pressure under a static load (calib).
use std::cell::{Cell, RefCell};
use std::collections::BTreeMap;
use std::path::Path;
use std::rc::Rc;
use std::time::{Duration, Instant};

use regex::bytes::Regex;
use striso_proto::Src;
use striso_proto::protocol::StreamParser;

use crate::error::{Error, Result};
use crate::link::{Link, latin1};
use striso_proto::{UsbError, UsbErrorCode};

/// A key message of the stream: (t in s, src 0 dis / 1 bas, button id, pres, velo, x, y as sent:
/// signed 14-bit, pres 8192 = 1.0).
pub type KeyRow = (f64, i32, i32, [i32; 4]);

/// The stream's key messages (source 0 and 1, four values), with when they arrived, and its text
/// lines (console replies between them).
pub struct KeyStream {
	parser: StreamParser,
	now: Rc<Cell<f64>>,
	pub rows: Rc<RefCell<Vec<KeyRow>>>,
	pub text: Rc<RefCell<Vec<String>>>,
}

impl Default for KeyStream {
	fn default() -> Self {
		Self::new()
	}
}

impl KeyStream {
	pub fn new() -> Self {
		let (now, rows, text) = (Rc::new(Cell::new(0.0)), Rc::new(RefCell::new(Vec::new())), Rc::new(RefCell::new(Vec::new())));
		let (n2, r2, t2) = (now.clone(), rows.clone(), text.clone());
		let parser = StreamParser::new(
			Box::new(move |src, id, v, count| {
				if matches!(src, Src::Dis | Src::Bas) && count == 4 {
					r2.borrow_mut().push((n2.get(), src as i32, id, [v[0], v[1], v[2], v[3]]));
				}
			}),
			Box::new(move |line| t2.borrow_mut().push(line)),
		);
		Self { parser, now, rows, text }
	}

	pub fn feed(&mut self, bytes: &[u8], t: f64) {
		self.now.set(t);
		self.parser.push(bytes);
	}
}

/// The rows as record-keys writes them: `t,src,id,pres,velo,x,y`.
pub fn csv(rows: &[KeyRow]) -> String {
	let mut s = String::from("t,src,id,pres,velo,x,y\n");
	for (t, src, id, v) in rows {
		s += &format!("{t:.4},{src},{id},{},{},{},{}\n", v[0], v[1], v[2], v[3]);
	}
	s
}

/// How many notes started: a key whose pressure rises above 0 while it was not down.
pub fn note_starts(rows: &[KeyRow]) -> usize {
	let mut down = std::collections::HashSet::new();
	let mut notes = 0;
	for (_, src, id, v) in rows {
		if v[0] > 0 {
			if down.insert((*src, *id)) {
				notes += 1;
			}
		} else {
			down.remove(&(*src, *id));
		}
	}
	notes
}

/// The stream for `seconds` (StcS, then Stcs), fed to `stream`, times from the start.
fn stream_for(link: &mut dyn Link, seconds: f64, stream: &mut KeyStream) -> Result<()> {
	link.write(b"StcS")?;
	let t0 = Instant::now();
	let r = (|| {
		while t0.elapsed().as_secs_f64() < seconds {
			let b = link.read(Duration::from_millis(100));
			stream.feed(&b, t0.elapsed().as_secs_f64());
			if b.is_empty() && !link.present()? {
				return Err(Error::Link(UsbError::new(
					UsbErrorCode::Unplugged,
					format!("board disconnected at {:.1} s", t0.elapsed().as_secs_f64()),
				)));
			}
		}
		Ok(())
	})();
	let _ = link.write(b"Stcs");
	r
}

/// record-keys: the key stream (exactly what the internal synth receives) to a CSV, for replaying
/// real playing in the host harness.
pub fn record_keys(link: &mut dyn Link, seconds: f64, out_path: &Path, out: &mut dyn std::io::Write) -> Result<()> {
	let mut st = KeyStream::new();
	let _ = writeln!(out, "recording {seconds:.0} s, play now...");
	let _ = out.flush();
	let cut = stream_for(link, seconds, &mut st).err();
	let rows = st.rows.borrow();
	std::fs::write(out_path, csv(&rows)).map_err(Error::file(out_path))?;
	let _ = writeln!(out, "{} key messages, ~{} note starts -> {}", rows.len(), note_starts(&rows), out_path.display());
	// (what came before a cut is kept, and the run fails: the recording is short)
	cut.map_or(Ok(()), |e| Err(Error::Stopped(format!("{e}: the recording stopped early (what came before it is kept)"))))
}

/// FNV-1a, 32 bit: the board's hash of a recording.
pub fn fnv1a(data: &[u8]) -> u32 {
	data.iter().fold(2_166_136_261u32, |h, &b| (h ^ u32::from(b)).wrapping_mul(16_777_619))
}

/// StcR00: the recording's bytes and its scan count, checked against the board's hash.
pub fn dump(link: &mut dyn Link) -> Result<(Vec<u8>, u64)> {
	let head = Regex::new(r"R dump (\d+) bytes (\d+) frames fnv ([0-9a-fA-F]+)\r\n").expect("a regex");
	let err = Regex::new(r"R err([^\r]*)\r\n").expect("a regex");
	link.write(b"StcR00")?;
	let mut buf = Vec::new();
	let t0 = link.clock();
	let m = loop {
		if let Some(e) = err.captures(&buf) {
			return Err(Error::board_refused("StcR00", latin1(&e[1]).trim()));
		}
		if let Some(m) = head.captures(&buf) {
			break m;
		}
		if link.clock() - t0 > Duration::from_secs(5) {
			return Err(if buf.is_empty() {
				Error::no_reply("StcR00")
			} else {
				Error::malformed("StcR00", format!("{:?}", latin1(&buf[..buf.len().min(200)])))
			});
		}
		buf.extend(link.read(Duration::from_millis(100)));
	};
	let num = |i: usize| latin1(&m[i]);
	let bad = |_| Error::malformed("StcR00", "a bad R dump line");
	let n: usize = num(1).parse().map_err(bad)?;
	let frames: u64 = num(2).parse().map_err(bad)?;
	let want = u32::from_str_radix(&num(3), 16).map_err(|_| Error::malformed("StcR00", "a bad R dump line"))?;
	let mut data = buf[m.get(0).map_or(0, |x| x.end())..].to_vec();
	let end = b"\r\nR end\r\n";
	let mut quiet = link.clock();
	while data.len() < n + end.len() {
		let chunk = link.read(Duration::from_millis(500));
		if chunk.is_empty() {
			if link.clock() - quiet > Duration::from_secs(10) {
				return Err(Error::malformed("StcR00", format!("the dump cut off at {} of {n} bytes", data.len())));
			}
		} else {
			quiet = link.clock();
		}
		data.extend(chunk);
	}
	let (blob, tail) = data.split_at(n);
	if !tail.starts_with(b"\r\nR end") {
		return Err(Error::malformed("StcR00", format!("no end marker after {n} bytes: {:?}", latin1(&tail[..tail.len().min(40)]))));
	}
	let got = fnv1a(blob);
	if got != want {
		return Err(Error::malformed("StcR00", format!("the dump's hash is {got:08x}, the board's {want:08x}")));
	}
	Ok((blob.to_vec(), frames))
}

/// record-raw: the board records its raw key scans into its RAM for `seconds` (1..99, or until its
/// buffer is full), then sends them; the key stream of the same session beside it.
///   <base>.ksr   what the scanner thread consumed, scan by scan, its state at the start, the noise
///                floor of every key
///   <base>.csv   the stream's key messages (as record-keys writes them)
///   <base>.txt   the board's console replies and counters (StcE before and after, StcZ)
pub fn record_raw(link: &mut dyn Link, seconds: u32, base: &str, stream_on: bool, out: &mut dyn std::io::Write) -> Result<()> {
	if !(1..=99).contains(&seconds) {
		return Err(Error::usage("seconds: 1..99"));
	}
	let mut log = Vec::new();
	let mut st = KeyStream::new();
	let t0 = Instant::now();
	let run = (|| -> Result<(Vec<u8>, u64)> {
		log.push(link.command(b"E", Duration::from_millis(400)));
		let feed = |link: &mut dyn Link, st: &mut KeyStream, for_s: f64| {
			let t1 = Instant::now();
			while t1.elapsed().as_secs_f64() < for_s {
				let b = link.read(Duration::from_millis(100));
				st.feed(&b, t0.elapsed().as_secs_f64());
			}
		};
		if stream_on {
			link.write(b"StcS")?;
		}
		feed(link, &mut st, 0.3);
		link.write(format!("StcR{seconds:02}").as_bytes())?;
		let _ = writeln!(out, "recording {seconds} s, play now...");
		let _ = out.flush();
		feed(link, &mut st, f64::from(seconds) + 0.5);
		if !link.present()? {
			return Err(Error::Link(UsbError::unplugged()));
		}
		if stream_on {
			link.write(b"Stcs")?;
			feed(link, &mut st, 0.3);
		}
		log.push(st.text.borrow().join("\n"));
		// until the board has finished recording (a full buffer stops it early)
		let mut e = String::new();
		for _ in 0..50 {
			e = link.command(b"E", Duration::from_millis(200));
			if e.contains("scan capture done") {
				break;
			}
			link.sleep(Duration::from_millis(100));
		}
		log.push(e);
		let r = dump(link)?;
		log.push(link.command(b"Z", Duration::from_millis(500)));
		Ok(r)
	})();
	if stream_on {
		let _ = link.write(b"Stcs");
	}
	let (blob, frames) = run?;
	let w = |p: String, d: &[u8]| std::fs::write(&p, d).map_err(Error::file(Path::new(&p)));
	w(format!("{base}.ksr"), &blob)?;
	let rows = st.rows.borrow();
	if stream_on {
		w(format!("{base}.csv"), csv(&rows).as_bytes())?;
	}
	w(format!("{base}.txt"), log.join("\n").as_bytes())?;
	let _ = writeln!(out, "{frames} scans, {} bytes -> {base}.ksr; {} stream key messages -> {base}.csv", blob.len(), rows.len());
	let _ = writeln!(out, "replay: build/host/tests/scan_replay {base}.ksr {base}.csv");
	Ok(())
}

// --- calib ------------------------------------------------------------------------------------------

/// The firmware's key number n (0..60) -> button id (config_store.cpp).
pub const BUTTON_NUMBER_MAP: [i32; 61] = [
	56, 51, 63, 58, 53, 65, 60, 55, 67, 62, 40, 35, 47, 42, 37, 49, 44, 39, 34, 46, 41, 36, 48, 43, 38, 50, 45, 23, 18, 30, 25, 20, 32, 27,
	22, 17, 29, 24, 19, 31, 26, 21, 33, 28, 6, 1, 13, 8, 3, 15, 10, 5, 0, 12, 7, 2, 14, 9, 4, 16, 11,
];
const NOTE_NAMES: &str = "C_DbC#D_EbD#E_F_GbF#G_AbG#A_BbA#B_";

/// Key n's name as put_button_name prints it ("C_1", "Db1", ...).
pub fn key_name(n: usize) -> String {
	let (note, octave) = ((n + 7) % 17, (n + 7) / 17);
	format!("{}{}", &NOTE_NAMES[note * 2..note * 2 + 2], 1 + octave)
}

/// A key's reading: the median of the second half of the recording (settled), the sample count,
/// the spread of the second half.
#[derive(Clone, Debug, PartialEq)]
pub struct KeyReading {
	pub button: i32,
	pub median: f64,
	pub n: usize,
	pub spread: f64,
}

fn median(v: &mut [f64]) -> f64 {
	v.sort_by(f64::total_cmp);
	let n = v.len();
	if n == 0 {
		0.0
	} else if n % 2 == 1 {
		v[n / 2]
	} else {
		(v[n / 2 - 1] + v[n / 2]) / 2.0
	}
}

/// Every key's pressure samples (source 0 key messages; 1.0 = message value 8192).
pub fn samples(rows: &[KeyRow]) -> BTreeMap<i32, Vec<f64>> {
	let mut s: BTreeMap<i32, Vec<f64>> = BTreeMap::new();
	for (_, src, id, v) in rows {
		if *src == 0 {
			s.entry(*id).or_default().push(f64::from(v[0]) / 8192.0);
		}
	}
	s
}

/// Per key name: its reading.
pub fn summarize(samples: &BTreeMap<i32, Vec<f64>>) -> BTreeMap<String, KeyReading> {
	let mut out = BTreeMap::new();
	for (but, v) in samples {
		let Some(n) = BUTTON_NUMBER_MAP.iter().position(|b| b == but) else { continue };
		let mut tail = v[v.len() / 2..].to_vec();
		let spread = if tail.is_empty() {
			0.0
		} else {
			tail.iter().copied().fold(f64::MIN, f64::max) - tail.iter().copied().fold(f64::MAX, f64::min)
		};
		out.insert(key_name(n), KeyReading { button: *but, median: median(&mut tail), n: v.len(), spread });
	}
	out
}

fn to_json(res: &BTreeMap<String, KeyReading>) -> String {
	let m: serde_json::Map<String, serde_json::Value> = res
		.iter()
		.map(|(k, r)| (k.clone(), serde_json::json!({"button": r.button, "median": r.median, "n": r.n, "spread": r.spread})))
		.collect();
	serde_json::to_string_pretty(&serde_json::Value::Object(m)).unwrap_or_default()
}

fn from_json(text: &str) -> std::result::Result<BTreeMap<String, KeyReading>, String> {
	let v: serde_json::Value = serde_json::from_str(text).map_err(|e| e.to_string())?;
	let obj = v.as_object().ok_or("not a calib file")?;
	Ok(obj
		.iter()
		.map(|(k, r)| {
			let f = |n: &str| r.get(n).and_then(serde_json::Value::as_f64).unwrap_or(0.0);
			(k.clone(), KeyReading { button: f("button") as i32, median: f("median"), n: f("n") as usize, spread: f("spread") })
		})
		.collect())
}

/// The readings relative to their median, ten keys a row.
pub fn table(res: &BTreeMap<String, KeyReading>) -> String {
	let keys: Vec<String> = (0..61).map(key_name).collect();
	let reading = |k: &str| res.get(k).filter(|r| r.median > 0.0).map(|r| r.median);
	let mut vals: Vec<f64> = keys.iter().filter_map(|k| reading(k)).collect();
	if vals.is_empty() {
		return "no key readings: is the load on the keys?\n".into();
	}
	let (lo, hi) = (vals.iter().copied().fold(f64::MAX, f64::min), vals.iter().copied().fold(f64::MIN, f64::max));
	let med = median(&mut vals);
	let mut s = format!("{} of 61 keys reading; median {med:.4}, min {lo:.4}, max {hi:.4}, spread (max/min) {:.2}x\n", vals.len(), hi / lo);
	let missing: Vec<&str> = keys.iter().filter(|k| reading(k).is_none()).map(String::as_str).collect();
	if !missing.is_empty() {
		s += &format!("not reading: {}\n", missing.join(" "));
	}
	for row in keys.chunks(10) {
		let cells: Vec<String> = row.iter().map(|k| reading(k).map_or(format!("{k}: -- "), |m| format!("{k}:{:4.2}", m / med))).collect();
		s += &format!("  {}\n", cells.join("  "));
	}
	s
}

/// Two loads (label2 = ratio x label1): every key's slope and intercept, relative to the median slope.
pub fn analyze(a: &BTreeMap<String, KeyReading>, b: &BTreeMap<String, KeyReading>, ratio: f64) -> String {
	let rows: Vec<(String, f64, f64, f64, f64)> = (0..61)
		.map(key_name)
		.filter_map(|k| {
			let (r1, r2) = (a.get(&k)?.median, b.get(&k)?.median);
			if r1 <= 0.0 || r2 <= 0.0 {
				return None;
			}
			let slope = (r2 - r1) / (ratio - 1.0); // reading per unit of load 1
			Some((k, r1, r2, slope, r1 - slope)) // intercept: the reading extrapolated to zero load
		})
		.collect();
	if rows.is_empty() {
		return "no keys with both readings\n".into();
	}
	let ms = median(&mut rows.iter().map(|r| r.3).collect::<Vec<_>>());
	let rel: Vec<f64> = rows.iter().map(|r| r.3 / ms).collect();
	let mean = rel.iter().sum::<f64>() / rel.len() as f64;
	let pstdev = (rel.iter().map(|x| (x - mean).powi(2)).sum::<f64>() / rel.len() as f64).sqrt();
	let icept: Vec<f64> = rows.iter().map(|r| r.4 / ms).collect();
	let mut s = format!("{} keys with both loads (load 2 = {} x load 1)\n", rows.len(), crate::board::g(ratio));
	s += &format!(
		"slope relative to median: min {:.2}, max {:.2}, stdev {pstdev:.2}\n",
		rel.iter().copied().fold(f64::MAX, f64::min),
		rel.iter().copied().fold(f64::MIN, f64::max)
	);
	s += &format!(
		"intercept relative to median slope (0 = proportional): median {:+.2}, min {:+.2}, max {:+.2}\n",
		median(&mut icept.clone()),
		icept.iter().copied().fold(f64::MAX, f64::min),
		icept.iter().copied().fold(f64::MIN, f64::max)
	);
	s += &format!("{:5} {:>7} {:>7} {:>6} {:>6}\n", "key", "load1", "load2", "slope", "icept");
	for (k, r1, r2, sl, c) in &rows {
		s += &format!("{k:5} {r1:7.4} {r2:7.4} {:6.2} {:+6.2}\n", sl / ms, c / ms);
	}
	s
}

/// calib <label> [seconds]: records, saves `<dir>/<label>.json`, prints the table.
pub fn calib_record(link: &mut dyn Link, label: &str, seconds: f64, dir: &Path, out: &mut dyn std::io::Write) -> Result<()> {
	let mut st = KeyStream::new();
	stream_for(link, seconds, &mut st)?;
	link.read_quiet(Duration::from_millis(300));
	let res = summarize(&samples(&st.rows.borrow()));
	std::fs::create_dir_all(dir).map_err(Error::file(dir))?;
	let f = dir.join(format!("{label}.json"));
	std::fs::write(&f, to_json(&res)).map_err(Error::file(&f))?;
	let _ = write!(out, "{}", table(&res));
	let _ = writeln!(out, "saved {}", f.display());
	Ok(())
}

/// calib --analyze <label1> <label2> [ratio].
pub fn calib_analyze(dir: &Path, l1: &str, l2: &str, ratio: f64, out: &mut dyn std::io::Write) -> Result<()> {
	let read = |l: &str| {
		let f = dir.join(format!("{l}.json"));
		from_json(&std::fs::read_to_string(&f).map_err(Error::file(&f))?).map_err(|e| Error::Refused(format!("{}: {e}", f.display())))
	};
	let _ = write!(out, "{}", analyze(&read(l1)?, &read(l2)?, ratio));
	Ok(())
}

#[cfg(test)]
mod tests {
	use super::*;
	use striso_proto::protocol::encode_message_i;

	#[test]
	fn the_stream_gives_the_key_messages_and_the_text() {
		let mut st = KeyStream::new();
		let mut b = b"voice 1 va\r\n".to_vec();
		b.extend(encode_message_i(Src::Dis, 56, &[8191, 100, -3, 5]));
		b.extend(encode_message_i(Src::Control, 3, &[1, 0, 0, 0])); // (a control: not a key)
		b.extend(encode_message_i(Src::Bas, 7, &[0, 0, 0, 0]));
		st.feed(&b[..7], 0.5);
		st.feed(&b[7..], 1.25);
		let rows = st.rows.borrow().clone();
		assert_eq!(rows, vec![(1.25, 0, 56, [8191, 100, -3, 5]), (1.25, 1, 7, [0, 0, 0, 0])]);
		assert_eq!(*st.text.borrow(), vec!["voice 1 va".to_string()]);
		assert_eq!(csv(&rows), "t,src,id,pres,velo,x,y\n1.2500,0,56,8191,100,-3,5\n1.2500,1,7,0,0,0,0\n");
		assert_eq!(
			note_starts(&[(0.0, 0, 1, [5, 0, 0, 0]), (0.1, 0, 1, [6, 0, 0, 0]), (0.2, 0, 1, [0, 0, 0, 0]), (0.3, 0, 1, [1, 0, 0, 0])]),
			2
		);
	}

	#[test]
	fn the_boards_hash_and_key_names() {
		assert_eq!(fnv1a(b""), 2_166_136_261);
		assert_eq!(fnv1a(b"a"), 0xE40C_292C);
		assert_eq!([key_name(0), key_name(1), key_name(60)], ["F_1", "Gb1", "B_4"]);
	}

	#[test]
	fn calib_readings_and_their_analysis() {
		let rows: Vec<KeyRow> = (0..10).map(|i| (0.0, 0, 56, [if i < 5 { 0 } else { 4096 }, 0, 0, 0])).collect();
		let res = summarize(&samples(&rows));
		let k = key_name(0);
		assert_eq!(res[&k], KeyReading { button: 56, median: 0.5, n: 10, spread: 0.0 });
		assert_eq!(from_json(&to_json(&res)).unwrap(), res);
		assert!(table(&res).starts_with("1 of 61 keys reading; median 0.5000"));
		let double: BTreeMap<String, KeyReading> = res.iter().map(|(k, r)| (k.clone(), KeyReading { median: 1.0, ..r.clone() })).collect();
		let a = analyze(&res, &double, 2.0);
		assert!(a.starts_with("1 keys with both loads (load 2 = 2 x load 1)") && a.contains("median +0.00"), "{a}");
	}
}
