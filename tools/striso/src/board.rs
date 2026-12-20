//! The board's console commands the tool reads and sets: its version, the synth's load, the voice
//! list and the voice, the live parameters (striso-proto parses what the board says).
use std::sync::LazyLock;
use std::time::Duration;

use regex::Regex;

use striso_proto::protocol::{LoadReading, parse_load, parse_param_line, parse_params_header, parse_voice_line, set_param_command};
use striso_proto::{Param, VoiceEntry, select_voice_command};

use crate::link::Link;

pub const SHORT: Duration = Duration::from_millis(300);

/// The firmware version the board reports (StcV's `<...>_v<version>`), None without a reply.
pub fn version(link: &mut dyn Link) -> Option<String> {
	version_in(&link.command(b"V", SHORT))
}

/// The version word in a StcV reply (as the UF2 carries it: "<date>_v<describe>[_<voice>]").
pub fn version_in(reply: &str) -> Option<String> {
	static RE: LazyLock<Regex> = LazyLock::new(|| Regex::new(r"\S*_v[\w.\-]+").expect("a regex"));
	RE.find(reply).map(|m| m.as_str().to_string())
}

/// The synth's DSP load over `seconds` (StcL twice: the first resets the counters); Err: the
/// reply, which has none (stock firmware?).
pub fn load(link: &mut dyn Link, seconds: f64) -> Result<LoadReading, String> {
	link.command(b"L", SHORT);
	link.sleep(Duration::from_secs_f64(seconds));
	let reply = link.command(b"L", SHORT);
	reply.lines().find_map(parse_load).ok_or(reply)
}

/// A load reading for people.
pub fn load_line(l: &LoadReading) -> String {
	format!(
		"synth DSP: avg {:.1}%  peak {:.1}%  ({}/{} of {} cycles per block, {} blocks)",
		l.avg_pct(),
		l.peak_pct(),
		l.avg,
		l.peak,
		l.budget,
		l.blocks
	)
}

/// The voice list (Stcv): every entry, the current one marked.
pub fn voices(link: &mut dyn Link) -> Vec<VoiceEntry> {
	link.command(b"v", SHORT).lines().filter_map(parse_voice_line).collect()
}

/// Switches to an entry by index, full name ("va:pad") or a unique part ("pad", "bowed"): StcW.
pub fn select_voice(link: &mut dyn Link, which: &str) -> Result<String, String> {
	let vs = voices(link);
	if vs.is_empty() {
		return Err("the board lists no voices".into());
	}
	let matched: Vec<&VoiceEntry> = if let Ok(n) = which.parse::<i32>() {
		vs.iter().filter(|v| v.index == n).collect()
	} else {
		let exact: Vec<&VoiceEntry> = vs.iter().filter(|v| v.name == which).collect();
		if exact.is_empty() {
			vs.iter().filter(|v| v.name.split(':').any(|p| p == which) || v.name.starts_with(which)).collect()
		} else {
			exact
		}
	};
	if matched.len() != 1 {
		let names: Vec<&str> = vs.iter().map(|v| v.name.as_str()).collect();
		let hint =
			if vs.iter().all(|v| v.engine == "strisy") { " (strisy alone: no module installed, see striso install-modules)" } else { "" };
		let what =
			if matched.is_empty() { "nothing".to_string() } else { format!("{:?}", matched.iter().map(|v| &v.name).collect::<Vec<_>>()) };
		return Err(format!("'{which}' matches {what}; voices: {names:?}{hint}"));
	}
	let n = matched[0].index;
	let c = select_voice_command(n).map_err(|e| e.0)?;
	Ok(link.command(&c[3..], SHORT).trim().to_string())
}

/// The live parameters' targets: voice (p), effects (f), touch (g), keys (k).
pub fn target(name: &str) -> Option<i32> {
	match name {
		"voice" => Some(0),
		"fx" => Some(1),
		"touch" => Some(2),
		"keys" => Some(3),
		_ => None,
	}
}

/// A target's parameter list: its header line and the parameters.
pub fn params(link: &mut dyn Link, target: i32) -> (String, Vec<Param>) {
	let c = [b"pfgk"[target.clamp(0, 3) as usize]];
	let r = link.command(&c, Duration::from_millis(500));
	let head = r.lines().find(|l| parse_params_header(l).is_some()).unwrap_or("").to_string();
	(head, r.lines().filter_map(parse_param_line).collect())
}

/// Sets a parameter (index or name) of a target: StcQ.
pub fn set_param(link: &mut dyn Link, target: i32, which: &str, value: &str) -> Result<String, String> {
	let (_, ps) = params(link, target);
	let matched: Vec<&Param> = ps.iter().filter(|p| p.index.to_string() == which || p.name == which).collect();
	if matched.len() != 1 {
		return Err(format!("no parameter '{which}'; available: {:?}", ps.iter().map(|p| &p.name).collect::<Vec<_>>()));
	}
	let v: f64 = value.parse().map_err(|_| format!("not a number: {value}"))?;
	let c = set_param_command(target, matched[0].index, v);
	let reply = link.command(&c[3..], Duration::from_millis(100));
	let r = reply.trim();
	Ok(if r.is_empty() { format!("{} = {value}", matched[0].name) } else { r.to_string() })
}

/// A parameter as `params` prints it.
pub fn param_line(p: &Param) -> String {
	let kind = match p.kind {
		1 => "  int",
		2 => "  on/off",
		_ => "",
	};
	format!("  {:3} {:>10}/{:<14} {:>10}   [{} .. {}]{kind}", p.index, p.group, p.name, g4(p.value), g(p.min), g(p.max))
}

/// A number as Python's `:g` prints it (6 significant digits, no trailing zeros).
pub fn g(x: f64) -> String {
	gn(x, 6)
}

fn g4(x: f64) -> String {
	gn(x, 4)
}

fn gn(x: f64, digits: i32) -> String {
	if x == 0.0 {
		return "0".into();
	}
	if !x.is_finite() {
		return format!("{x}");
	}
	let exp = x.abs().log10().floor() as i32;
	if exp < -4 || exp >= digits {
		let s = format!("{:.*e}", (digits - 1) as usize, x);
		let (m, e) = s.split_once('e').unwrap_or((&s, "0"));
		let m = trim_zeros(m);
		let e: i32 = e.parse().unwrap_or(0);
		return format!("{m}e{}{:02}", if e < 0 { '-' } else { '+' }, e.abs());
	}
	let decimals = (digits - 1 - exp).max(0) as usize;
	trim_zeros(&format!("{x:.decimals$}")).to_string()
}

fn trim_zeros(s: &str) -> &str {
	if s.contains('.') { s.trim_end_matches('0').trim_end_matches('.') } else { s }
}

#[cfg(test)]
mod tests {
	use super::*;

	#[test]
	fn numbers_print_as_g() {
		assert_eq!(g(1.5), "1.5");
		assert_eq!(g(0.0), "0");
		assert_eq!(g(20000.0), "20000");
		assert_eq!(g(1e-5), "1e-05");
		assert_eq!(g(1234567.0), "1.23457e+06");
		assert_eq!(g4(0.123456), "0.1235");
		assert_eq!(g(-2.0), "-2");
	}
}
