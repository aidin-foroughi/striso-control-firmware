//! Every command on synthetic renders and recordings (made here, the same bytes every run), against
//! its report on them. The numbers were checked against what the fixtures are made to be: the
//! gain and noise of the test render (SNR 39 dB), the glitch's place (81 600: t = 1.7 s, in the
//! 1.5 s segment), the tones' level (-6.02 dBFS) and frequency, the dropped sample (1.3 s).
use std::f64::consts::PI;
use std::path::{Path, PathBuf};

/// A deterministic noise in [-1, 1) (xorshift64*).
struct Noise(u64);

impl Noise {
	fn next(&mut self) -> f64 {
		self.0 ^= self.0 >> 12;
		self.0 ^= self.0 << 25;
		self.0 ^= self.0 >> 27;
		(self.0.wrapping_mul(0x2545_f491_4f6c_dd1d) >> 11) as f64 / (1u64 << 52) as f64 - 1.0
	}
}

const SR: f64 = 48000.0;

fn write_f32(path: &Path, x: &[f64]) {
	std::fs::write(path, x.iter().flat_map(|v| (*v as f32).to_le_bytes()).collect::<Vec<u8>>()).unwrap();
}

/// A WAV file: `tag` 1 (PCM) or 3 (float), `bits`, optionally in a WAVE_FORMAT_EXTENSIBLE header.
fn write_wav(path: &Path, rate: u32, channels: u16, tag: u16, bits: u16, extensible: bool, x: &[f64]) {
	let data: Vec<u8> = x
		.iter()
		.flat_map(|&v| match (tag, bits) {
			(3, 32) => (v as f32).to_le_bytes().to_vec(),
			(1, 16) => ((v * 32768.0).round().clamp(-32768.0, 32767.0) as i16).to_le_bytes().to_vec(),
			(1, 24) => ((v * 8388608.0).round().clamp(-8388608.0, 8388607.0) as i32).to_le_bytes()[..3].to_vec(),
			(1, 32) => ((v * 2147483648.0).round().clamp(-2147483648.0, 2147483647.0) as i32).to_le_bytes().to_vec(),
			_ => unreachable!(),
		})
		.collect();
	let block = channels * bits / 8;
	let mut fmt = Vec::new();
	fmt.extend_from_slice(&(if extensible { 0xFFFEu16 } else { tag }).to_le_bytes());
	fmt.extend_from_slice(&channels.to_le_bytes());
	fmt.extend_from_slice(&rate.to_le_bytes());
	fmt.extend_from_slice(&(rate * block as u32).to_le_bytes());
	fmt.extend_from_slice(&block.to_le_bytes());
	fmt.extend_from_slice(&bits.to_le_bytes());
	if extensible {
		fmt.extend_from_slice(&22u16.to_le_bytes());
		fmt.extend_from_slice(&bits.to_le_bytes());
		fmt.extend_from_slice(&3u32.to_le_bytes());
		fmt.extend_from_slice(&tag.to_le_bytes());
		fmt.extend_from_slice(&[0, 0, 0, 0, 0x10, 0, 0x80, 0, 0, 0xAA, 0, 0x38, 0x9B, 0x71]);
	}
	let mut w = Vec::new();
	w.extend_from_slice(b"RIFF");
	w.extend_from_slice(&(4 + 8 + fmt.len() as u32 + 8 + 8 + 4 + 8 + data.len() as u32).to_le_bytes());
	w.extend_from_slice(b"WAVE");
	for (id, body) in [(&b"fmt "[..], &fmt[..]), (b"LIST", b"INFO"), (b"data", &data[..])] {
		w.extend_from_slice(id);
		w.extend_from_slice(&(body.len() as u32).to_le_bytes());
		w.extend_from_slice(body);
	}
	std::fs::write(path, w).unwrap();
}

/// Writes every input of the tests into `dir`.
pub fn fixtures(dir: &Path) {
	let mut n = Noise(0x9E37_79B9_7F4A_7C15);
	// compare: a performance-like signal, and a version with a gain, added noise and a glitch
	let len = (3.2 * SR) as usize;
	let refr: Vec<f64> = (0..len)
		.map(|i| {
			let t = i as f64 / SR;
			let env = (t * 3.0).sin().abs() * (-0.3 * t).exp();
			env * (0.6 * (2.0 * PI * 220.0 * t).sin() + 0.2 * (2.0 * PI * 445.0 * t).sin() + 0.05 * (2.0 * PI * 3000.0 * t).sin())
				+ 0.01 * n.next()
		})
		.collect();
	let test: Vec<f64> = refr.iter().enumerate().map(|(i, v)| v * 1.01 + 0.001 * n.next() + if i == 81_600 { 0.3 } else { 0.0 }).collect();
	let mut bad = test.clone();
	bad[100_000] = f64::NAN;
	write_f32(&dir.join("cmp_ref.f32"), &refr);
	write_f32(&dir.join("cmp_test.f32"), &test);
	write_f32(&dir.join("cmp_nan.f32"), &bad);
	// USB test tone recordings: left 1 kHz, right 500 Hz at -6 dBFS between 0.2 s of silence
	let tone_rec = |rate: f64, secs: f64, drop_at: Option<usize>, right: bool| -> Vec<f64> {
		let frames = (secs * rate) as usize;
		let mut l: Vec<f64> = (0..frames + 1).map(|i| 0.5 * (2.0 * PI * 1000.0 * i as f64 / rate).sin()).collect();
		if let Some(d) = drop_at {
			l.remove(d);
		}
		(0..frames)
			.flat_map(|i| {
				let on = i as f64 >= 0.2 * rate && (i as f64) < secs * rate - 0.2 * rate;
				let r = if right { 0.5 * (2.0 * PI * 500.0 * i as f64 / rate).sin() } else { 0.0 };
				if on { [l[i], r] } else { [0.0, 0.0] }
			})
			.collect()
	};
	write_wav(&dir.join("usb_16.wav"), 48000, 2, 1, 16, false, &tone_rec(48000.0, 3.0, Some(62_400), true));
	write_wav(&dir.join("usb_24.wav"), 48000, 2, 1, 24, true, &tone_rec(48000.0, 2.5, None, true));
	write_wav(&dir.join("usb_32.wav"), 48000, 2, 1, 32, false, &tone_rec(48000.0, 2.0, None, false));
	let mono: Vec<f64> = tone_rec(44100.0, 2.0, Some(50_000), true).into_iter().step_by(2).collect();
	write_wav(&dir.join("usb_float.wav"), 44100, 1, 3, 32, false, &mono);
}

/// A temporary directory with the fixtures, removed with its contents.
struct Fixtures(PathBuf);

impl Fixtures {
	fn new() -> Self {
		use std::sync::atomic::{AtomicU32, Ordering};
		static N: AtomicU32 = AtomicU32::new(0);
		let p = std::env::temp_dir().join(format!("analysis_golden_{}_{}", std::process::id(), N.fetch_add(1, Ordering::Relaxed)));
		let _ = std::fs::remove_dir_all(&p);
		std::fs::create_dir_all(&p).unwrap();
		fixtures(&p);
		Self(p)
	}

	/// The command's report and exit status; `args` naming files in the fixtures by their names
	/// (written so in the report too).
	fn run(&self, args: &[&str]) -> String {
		let argv: Vec<String> =
			args.iter().map(|a| if self.0.join(a).is_file() { self.0.join(a).display().to_string() } else { a.to_string() }).collect();
		let mut out = Vec::new();
		let status = analysis::run(&argv, &mut out).unwrap();
		let prefix = format!("{}{}", self.0.display(), std::path::MAIN_SEPARATOR);
		format!("{}exit {status}\n", String::from_utf8(out).unwrap().replace(&prefix, ""))
	}
}

impl Drop for Fixtures {
	fn drop(&mut self) {
		let _ = std::fs::remove_dir_all(&self.0);
	}
}

#[test]
fn compare() {
	let f = Fixtures::new();
	assert_eq!(
		f.run(&["compare", "cmp_ref.f32", "cmp_test.f32", "--perceptual"]),
		r"peak ref 0.7290  peak test 0.7358  max|err| 0.3001
overall SNR 39.2 dB
worst 0.5s segment SNR 37.3 dB at t=1.5s
loudness envelope (20 ms, frames within 40 dB of peak): median |diff| 0.09 dB, 95% 0.09 dB, max 0.11 dB
band energies (1/3 oct, within 60 dB of peak): median |diff| 0.11 dB, 95% 0.35 dB, mean diff +0.12 dB
exit 0
"
	);
	assert_eq!(
		f.run(&["compare", "cmp_ref.f32", "cmp_test.f32"]),
		r"peak ref 0.7290  peak test 0.7358  max|err| 0.3001
overall SNR 39.2 dB
worst 0.5s segment SNR 37.3 dB at t=1.5s
exit 0
"
	);
	assert_eq!(
		f.run(&["compare", "cmp_ref.f32", "cmp_ref.f32"]),
		r"peak ref 0.7290  peak test 0.7290  max|err| 0.0000
bit-identical
exit 0
"
	);
	assert_eq!(
		f.run(&["compare", "cmp_ref.f32", "cmp_nan.f32", "--wav"]),
		r"peak ref 0.7290  peak test NaN  max|err| NaN
overall SNR inf dB
worst 0.5s segment SNR 37.3 dB at t=1.5s
!! NON-FINITE SAMPLES IN TEST OUTPUT
exit 1
"
	);
	// the WAVs (16 bit, x0.25, clipped; the NaN a 0): its samples there
	let wav = std::fs::read(f.0.join("cmp_nan.wav")).unwrap();
	assert_eq!((wav.len(), &wav[..4], &wav[36..40]), (44 + 2 * 153_600, &b"RIFF"[..], &b"data"[..]));
	let sample = |i: usize| i16::from_le_bytes([wav[44 + 2 * i], wav[45 + 2 * i]]);
	assert_eq!((sample(100_000), sample(81_600)), (0, 2392));
	assert!(f.0.join("cmp_ref.wav").is_file());
}

#[test]
fn usb_tone() {
	let f = Fixtures::new();
	assert_eq!(
		f.run(&["usb-tone", "usb_16.wav"]),
		r"usb_16.wav: 2 channels, 48000 Hz, 3.0 s
  channel 0 (left): -6.02 dBFS (expect -6.02), 1000.0118 Hz = +11.79 ppm vs 1000 Hz, residual floor 6.9e-6, glitches 1
    glitch at    1.3000 s (0:01.3000), size 6.53e-2
  channel 1 (right): -6.02 dBFS (expect -6.02), 500.0000 Hz = +0.00 ppm vs 500 Hz, residual floor 1.8e-5, glitches 0
result: 1 problems
exit 1
"
	);
	assert_eq!(
		f.run(&["usb-tone", "usb_24.wav"]),
		r"usb_24.wav: 2 channels, 48000 Hz, 2.5 s
  channel 0 (left): -6.02 dBFS (expect -6.02), 1000.0000 Hz = +0.00 ppm vs 1000 Hz, residual floor 6.7e-8, glitches 0
  channel 1 (right): -6.02 dBFS (expect -6.02), 500.0000 Hz = +0.00 ppm vs 500 Hz, residual floor 6.2e-8, glitches 0
result: CLEAN
exit 0
"
	);
	assert_eq!(
		f.run(&["usb-tone", "usb_32.wav"]),
		r"usb_32.wav: 2 channels, 48000 Hz, 2.0 s
  channel 0 (left): -6.02 dBFS (expect -6.02), 1000.0000 Hz = +0.00 ppm vs 1000 Hz, residual floor 1.1e-10, glitches 0
  channel 1: no tone
result: 1 problems
exit 1
"
	);
	assert_eq!(
		f.run(&["usb-tone", "usb_float.wav"]),
		r"usb_float.wav: 1 channels, 44100 Hz, 2.0 s
  note: not 48000 Hz: the host resampled (set the project / device rate to 48000 Hz)
  channel 0 (left): -6.02 dBFS (expect -6.02), 1000.0208 Hz = +20.84 ppm vs 1000 Hz, residual floor 2.9e-7, glitches 1
    glitch at    1.1338 s (0:01.1338), size 2.12e-2
  channel 1: no tone (a mono recording: the 500 Hz channel isn't in it)
result: 2 problems
exit 1
"
	);
}
