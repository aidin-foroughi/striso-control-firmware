//! analysis: the measurements of renders (the comparison of two) and of the board's USB test-tone
//! recordings.
pub mod audio;
pub mod compare;
pub mod stats;
pub mod usb_tone;

use std::path::{Path, PathBuf};

pub const USAGE: &str = "analysis: measurements of the harness's renders and the USB test-tone recordings

Usage: analysis <command> [arguments]

Renders (raw float32 at 48 kHz, mono):
  compare <ref.f32> <test.f32> [--wav] [--perceptual]
                     two mono renders of a performance: peaks, SNR overall and of the worst 0.5 s;
                     --perceptual: loudness envelopes (20 ms) and 1/3-octave band energies (84 ms
                     frames), for changes that alter the noise but should not alter the sound;
                     --wav: both as 16-bit WAVs next to them (x0.25, as the board at its usual volume);
                     exit 1 if the lengths differ or the test has a non-finite sample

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

/// A render's WAV copy: the same name with .wav for its extension (never the render itself: an
/// extension .wav in any case is refused, as the file systems that ignore case would overwrite it).
fn wav_beside(p: &Path) -> Result<PathBuf, String> {
	if p.extension().is_some_and(|e| e.eq_ignore_ascii_case("wav")) {
		return Err(format!("{}: is a .wav already (--wav writes the renders' .wav copies)", p.display()));
	}
	Ok(p.with_extension("wav"))
}

/// The two renders' WAV copies, refused when they would be one file (a.f32 and a.raw).
fn wavs_beside(r: &Path, t: &Path) -> Result<[PathBuf; 2], String> {
	let (a, b) = (wav_beside(r)?, wav_beside(t)?);
	if a.to_string_lossy().eq_ignore_ascii_case(&b.to_string_lossy()) {
		return Err(format!("{} and {}: both copies would be {}", r.display(), t.display(), a.display()));
	}
	Ok([a, b])
}

/// Runs a command line (without the program's name), its report to `out`. Ok: the exit status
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
			let wavs = if wav { Some(wavs_beside(Path::new(r), Path::new(t))?) } else { None }; // (before reading)
			let (refr, test) = (audio::load_f32(&path(r))?, audio::load_f32(&path(t))?);
			let (report, problems) = compare::compare(&refr, &test, perceptual);
			lines = report;
			status = i32::from(problems > 0);
			if let Some([wr, wt]) = wavs {
				let n = refr.len().min(test.len());
				// scaled as the board plays them at its usual volume: (63/127)^2 ~ 0.25
				for (p, x) in [(wr, &refr), (wt, &test)] {
					audio::write_wav16(&p, &x[..n], 0.25)?;
				}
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
	// in one write: a reader that stops early (| head) leaves no broken pipe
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
		assert!(wav_beside(Path::new("ref.WAV")).is_err()); // (before: ref.wav, the render itself where case is ignored)
		assert!(wavs_beside(Path::new("a.f32"), Path::new("a.raw")).is_err()); // (before: a.wav written twice)
		assert!(wavs_beside(Path::new("a.f32"), Path::new("b.f32")).is_ok());
	}
}
