//! The board's console commands the tool reads and sets: its version, the synth's load, the voice
//! list and the voice, the live parameters (striso-proto parses what the board says).
use std::time::Duration;

use striso_proto::protocol::{
	LoadReading, VoiceEntry, conform_value, parse_load, parse_param_line, parse_params_header, parse_version, parse_voice_line,
	select_voice_command, set_param_command,
};
use striso_proto::{Kind, Param, Target};

use crate::error::{Error, Result};
use crate::link::Link;

pub const SHORT: Duration = Duration::from_millis(300);

/// The firmware version the board reports (StcV's `<...>_v<version>`).
pub fn version(link: &mut dyn Link) -> Result<String> {
	let reply = link.command(b"V", SHORT);
	let first = reply.lines().next().ok_or_else(|| Error::no_reply("StcV"))?;
	match parse_version(first) {
		Some(v) if !v.fw.is_empty() => Ok(v.fw),
		_ => Err(Error::malformed("StcV", first)),
	}
}

/// The synth's DSP load over `seconds` (StcL twice: the first resets the counters); a reply with
/// no load line: stock firmware?
pub fn load(link: &mut dyn Link, seconds: f64) -> Result<LoadReading> {
	link.command(b"L", SHORT);
	link.sleep(Duration::from_secs_f64(seconds));
	let reply = link.command(b"L", SHORT);
	if reply.trim().is_empty() {
		return Err(Error::no_reply("StcL"));
	}
	reply.lines().find_map(parse_load).ok_or_else(|| Error::malformed("StcL", reply.trim()))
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

/// The voice list (Stcv, ended by "v end"): every entry, the current one marked.
pub fn voices(link: &mut dyn Link) -> Result<Vec<VoiceEntry>> {
	Ok(link.list(b"v", "v end", Duration::from_secs(1))?.lines().filter_map(parse_voice_line).collect())
}

/// Switches to an entry by index, full name ("va:pad") or a unique part ("pad", "bowed"): StcW.
pub fn select_voice(link: &mut dyn Link, which: &str) -> Result<String> {
	let vs = voices(link)?;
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
		return Err(Error::usage(format!("'{which}' matches {what}; voices: {names:?}{hint}")));
	}
	let n = matched[0].index;
	let c = select_voice_command(n).map_err(|e| Error::Board { asked: "StcW".into(), error: e.into() })?;
	Ok(link.command(&c[3..], SHORT).trim().to_string())
}

/// The live parameters' targets by name (striso-proto's Target): voice (p), effects (f), touch (g),
/// keys (k).
pub fn target(name: &str) -> Option<Target> {
	match name {
		"voice" => Some(Target::Voice),
		"fx" => Some(Target::Fx),
		"touch" => Some(Target::Touch),
		"keys" => Some(Target::Keys),
		_ => None,
	}
}

/// A target's parameter list: its header line and the parameters.
pub fn params(link: &mut dyn Link, target: Target) -> (String, Vec<Param>) {
	let c = [b"pfgk"[target.code() as usize]];
	let r = link.command(&c, Duration::from_millis(500));
	let head = r.lines().find(|l| parse_params_header(l).is_some()).unwrap_or("").to_string();
	(head, r.lines().filter_map(parse_param_line).collect())
}

/// Sets a parameter (index or name) of a target: StcQ.
pub fn set_param(link: &mut dyn Link, target: Target, which: &str, value: &str) -> Result<String> {
	let (_, ps) = params(link, target);
	let matched: Vec<&Param> = ps.iter().filter(|p| p.index.to_string() == which || p.name == which).collect();
	if matched.len() != 1 {
		return Err(Error::usage(format!("no parameter '{which}'; available: {:?}", ps.iter().map(|p| &p.name).collect::<Vec<_>>())));
	}
	let p = matched[0];
	let v = value.parse::<f64>().ok().filter(|v| v.is_finite()).ok_or_else(|| Error::usage(format!("not a number: {value}")))?;
	let c = set_param_command(target, p.index, v);
	let reply = link.command(&c[3..], Duration::from_millis(100));
	let r = reply.trim();
	if !r.is_empty() {
		return Ok(r.to_string());
	}
	Ok(set_line(p, v))
}

/// What a set gave the parameter: the value as the board takes it (clamped to its range, an
/// integer's rounded: striso-proto's conform_value, as apply_params), said when it isn't the one asked.
fn set_line(p: &Param, asked: f64) -> String {
	let v = conform_value(p, asked);
	if (v - asked).abs() <= f64::EPSILON * asked.abs().max(1.0) * 4.0 {
		format!("{} = {}", p.name, g(v))
	} else {
		format!("{} = {} (asked {}; its range is {} .. {})", p.name, g(v), g(asked), g(p.min), g(p.max))
	}
}

/// A parameter as `params` prints it.
pub fn param_line(p: &Param) -> String {
	let kind = match p.kind {
		Kind::Integer => "  int",
		Kind::OnOff => "  on/off",
		Kind::Continuous => "",
	};
	format!("  {:3} {:>10}/{:<14} {:>10}   [{} .. {}]{kind}", p.index, p.group, p.name, g4(p.value), g(p.min), g(p.max))
}

/// A number as Python's `:g` prints it (6 significant digits, no trailing zeros).
pub(crate) fn g(x: f64) -> String {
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

	#[test]
	fn a_set_says_the_value_the_board_takes() {
		let p = Param::new(3, "cutoff", "filter", 20.0, 20000.0, 1000.0, Kind::Continuous);
		assert_eq!(set_line(&p, 440.0), "cutoff = 440");
		assert_eq!(set_line(&p, 99999.0), "cutoff = 20000 (asked 99999; its range is 20 .. 20000)"); // (before: "cutoff = 99999")
		let i = Param::new(3, "cutoff", "filter", 0.0, 8.0, 1.0, Kind::Integer);
		assert_eq!(set_line(&i, 2.6), "cutoff = 3 (asked 2.6; its range is 0 .. 8)");
	}

	/// A console that answers Stcv with `reply`, then stays quiet.
	struct Quiet {
		reply: String,
		t: Duration,
	}

	impl Link for Quiet {
		fn write(&mut self, _: &[u8]) -> Result<()> {
			Ok(())
		}
		fn read(&mut self, d: Duration) -> Vec<u8> {
			self.t += d;
			std::mem::take(&mut self.reply).into_bytes()
		}
		fn sleep(&mut self, d: Duration) {
			self.t += d;
		}
		fn present(&mut self) -> Result<bool> {
			Ok(true)
		}
		fn drive(&mut self) -> Result<Option<std::path::PathBuf>> {
			Ok(None)
		}
		fn disconnect(&mut self) {}
		fn label(&self) -> String {
			"quiet".into()
		}
		fn clock(&mut self) -> Duration {
			self.t
		}
	}

	#[test]
	fn the_voice_list_is_whole_only_with_its_end_line() {
		let mut l = Quiet { reply: "* 0 strisy\r\n  1 va:classic\r\nv end\r\n".into(), t: Duration::ZERO };
		let vs = voices(&mut l).unwrap();
		assert_eq!(vs.iter().map(|v| v.name.as_str()).collect::<Vec<_>>(), ["strisy", "va:classic"]);
		assert!(vs[0].current);
		// cut short (the connection's end, a lost packet): an error, not a list of 2 (before: Ok)
		let mut l = Quiet { reply: "* 0 strisy\r\n  1 va:classic\r\n".into(), t: Duration::ZERO };
		let r = voices(&mut l).unwrap_err();
		assert!(r.to_string().contains("cut short") && r.to_string().contains("v end"), "{r}");
		let mut l = Quiet { reply: String::new(), t: Duration::ZERO };
		assert!(matches!(voices(&mut l).unwrap_err(), Error::Board { error: striso_proto::client::ClientError::TimedOut, .. }));
	}
}
