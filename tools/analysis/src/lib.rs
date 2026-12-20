//! analysis: the measurements of renders (the comparison of two, and the master effects' stereo
//! renders: awva_render --fx) and of the board's USB test-tone recordings. Computed as the numpy
//! scripts they replaced computed them (np.rs, numpy_rng.rs), printed as they printed (pyfmt.rs):
//! their output is the tests' golden.
pub mod audio;
pub mod compare;
pub mod fx;
pub mod np;
pub mod numpy_rng;
pub mod pyfmt;
pub mod usb_tone;

use std::path::{Path, PathBuf};

pub const USAGE: &str = "analysis: measurements of the harness's renders and the USB test-tone recordings

Usage: analysis <command> [arguments]

Renders (raw float32 at 48 kHz; the fx renders stereo interleaved):
  compare <ref.f32> <test.f32> [--wav] [--perceptual]
                     two mono renders of a performance: peaks, SNR overall and of the worst 0.5 s;
                     --perceptual: loudness envelopes (20 ms) and 1/3-octave band energies (84 ms
                     frames), for changes that alter the noise but should not alter the sound;
                     --wav: both as 16-bit WAVs next to them (x0.25, as the board at its usual volume)
  ir <X.f32> [--skip MS]     a reverb's impulse response (the impulse at 50 ms, its first MS ms
                     left out, default 1): energy, RT60 (T30), EDT, envelope flutter, ringing
  level <X.f32> <X_in.f32>   level against the (mono) input: peaks, RMS, loudness per 0.5 s, jumps
  tone <X.f32> <FREQ> [--from S]   the spectral purity of a sine input from S s (default 0.5)
  decay <X.f32> <T_END>      RMS per second after the input stopped at T_END s (stability)
  corr <X.f32>...            each render's L/R correlation (1 = mono)

Recordings:
  usb-tone <recording.wav>   the board's USB test tone (striso cmd u: left 1 kHz, right 500 Hz,
                     -6 dBFS): level, frequency in the recording's clock, every glitch (exit 1 if any)
";

/// `--flag`: whether it is there; removed from `args`.
fn take_flag(args: &mut Vec<String>, name: &str) -> bool {
	let n = args.len();
	args.retain(|a| a != name);
	args.len() != n
}

/// `--name <value>`: its value, both removed from `args`.
fn take_option(args: &mut Vec<String>, name: &str) -> Result<Option<String>, String> {
	let Some(i) = args.iter().position(|a| a == name) else { return Ok(None) };
	if i + 1 >= args.len() {
		return Err(format!("{name} needs a value"));
	}
	let v = args.remove(i + 1);
	args.remove(i);
	Ok(Some(v))
}

fn number(s: &str) -> Result<f64, String> {
	s.parse().map_err(|_| format!("not a number: {s}"))
}

/// Runs a command line (without the program's name), its report to `out`. Ok: the exit status
/// A render's WAV copy: the same name with .wav for its extension (never the render itself).
fn wav_beside(p: &Path) -> Result<PathBuf, String> {
	let w = p.with_extension("wav");
	if w == p { Err(format!("{}: is a .wav already (--wav writes the renders' .wav copies)", p.display())) } else { Ok(w) }
}

/// (1: the check found problems); Err: the message for stderr.
pub fn run(argv: &[String], out: &mut dyn std::io::Write) -> Result<i32, String> {
	let mut args = argv.to_vec();
	if args.is_empty() {
		return Err(USAGE.into());
	}
	let command = args.remove(0);
	let path = |s: &String| PathBuf::from(s);
	let mut lines = Vec::new();
	let mut status = 0;
	match (command.as_str(), &mut args) {
		("help" | "--help" | "-h", _) => lines.push(USAGE.trim_end().to_string()),
		("compare", a) => {
			let (wav, perceptual) = (take_flag(a, "--wav"), take_flag(a, "--perceptual"));
			let [r, t] = &a[..] else { return Err("compare <ref.f32> <test.f32> [--wav] [--perceptual]".into()) };
			let (refr, test) = (audio::load_f32(&path(r))?, audio::load_f32(&path(t))?);
			lines = compare::compare(&refr, &test, perceptual);
			if wav {
				let n = refr.len().min(test.len());
				// scaled as the board plays them at its usual volume: (63/127)^2 ~ 0.25
				for (p, x) in [(r, &refr), (t, &test)] {
					audio::write_wav16(&wav_beside(Path::new(p))?, &x[..n], 0.25)?;
				}
			}
		}
		("ir", a) => {
			let skip = take_option(a, "--skip")?.map_or(Ok(1.0), |s| number(&s))?;
			let [x] = &a[..] else { return Err("ir <X.f32> [--skip MS]".into()) };
			lines = fx::ir(&audio::load_stereo(&path(x))?, skip)?;
		}
		("level", a) => {
			let [x, d] = &a[..] else { return Err("level <X.f32> <X_in.f32>".into()) };
			lines = fx::level(&audio::load_stereo(&path(x))?, &audio::load_f32(&path(d))?);
		}
		("tone", a) => {
			let from = take_option(a, "--from")?.map_or(Ok(0.5), |s| number(&s))?;
			let [x, f0] = &a[..] else { return Err("tone <X.f32> <FREQ> [--from S]".into()) };
			lines = fx::tone(&audio::load_stereo(&path(x))?, number(f0)?, from)?;
		}
		("decay", a) => {
			let [x, t] = &a[..] else { return Err("decay <X.f32> <T_END>".into()) };
			lines = fx::decay(&audio::load_stereo(&path(x))?, number(t)?)?;
		}
		("corr", a) if !a.is_empty() => {
			for x in a.iter() {
				let p = path(x);
				let name = p.file_stem().map_or_else(|| x.clone(), |s| s.to_string_lossy().into_owned());
				lines.push(format!("{name}: {}", pyfmt::f(fx::corr(&audio::load_stereo(&p)?), 3)));
			}
		}
		("usb-tone", a) => {
			let [x] = &a[..] else { return Err("usb-tone <recording.wav>".into()) };
			let (report, problems) = usb_tone::check(x, &audio::read_wav(&path(x))?);
			lines = report;
			status = i32::from(problems > 0);
		}
		_ => return Err(USAGE.into()),
	}
	// in one write, as the scripts did: a reader that stops early (| head) leaves no broken pipe
	let text: String = lines.iter().map(|l| format!("{l}\n")).collect();
	out.write_all(text.as_bytes()).map_err(|e| e.to_string())?;
	Ok(status)
}

#[cfg(test)]
mod tests {
	use super::*;

	#[test]
	fn a_renders_wav_copy_is_beside_it_never_it() {
		assert_eq!(wav_beside(Path::new("out.f32s/ref.f32")).unwrap(), Path::new("out.f32s/ref.wav")); // (before: out.wavs/ref.wav)
		assert_eq!(wav_beside(Path::new("ref.raw")).unwrap(), Path::new("ref.wav")); // (before: ref.raw, overwritten)
		assert!(wav_beside(Path::new("ref.wav")).is_err());
	}
}
