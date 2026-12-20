//! Every command on synthetic renders and recordings (made here, the same bytes every run),
//! against the output of the numpy scripts the commands replaced (tools/harness/compare.py,
//! fx_analyze.py, fx_clicks.py, fx_suite.sh's correlation, tools/usbaudio/analyze_tone.py at
//! 0853122, numpy 2.2.6) on the same files: the same text, every number as they printed it.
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

/// Stereo interleaved from a frame function.
fn stereo(frames: usize, mut f: impl FnMut(usize) -> (f64, f64)) -> Vec<f64> {
	(0..frames).flat_map(|i| <[f64; 2]>::from(f(i))).collect()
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

/// The fx.h of the click test: two parameters, in the table's form of 0853122's scripts.
const FX_H: &str = r#"static const Param params[] = {
    {{"drive", "drive", 0.0f, 1.0f, 1}, 0.0f},
    {{"tilt", "drive", -1.0f, 1.0f, 1}, 0.0f},
};
"#;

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
	// ir: the dry impulse at 50 ms, a decaying noise (RT60 1.5 s) and a ringing mode at 1 kHz
	let ir = stereo((4.0 * SR) as usize, |i| {
		let t = i as f64 / SR - 0.05;
		if i < 2400 {
			return (0.0, 0.0);
		}
		if i == 2400 {
			return (1.0, 1.0);
		}
		let d = (-6.9 * t / 1.5).exp();
		let ring = 0.02 * (-6.9 * t / 2.5).exp() * (2.0 * PI * 1000.0 * t).sin();
		(0.3 * d * n.next() + ring, 0.3 * d * n.next() + ring)
	});
	write_f32(&dir.join("fx_ir.f32"), &ir);
	// level: a mono input of tone bursts, its output louder on the left, quieter on the right
	let input: Vec<f64> = (0..(3.0 * SR) as usize)
		.map(|i| {
			let t = i as f64 / SR;
			(t * 2.0).sin().max(0.0) * (2.0 * PI * 440.0 * t).sin() + 0.001 * n.next()
		})
		.collect();
	let out = stereo(input.len(), |i| {
		let x = if i >= 10 { input[i - 10] } else { 0.0 };
		(1.2 * x, (0.6 * x).tanh())
	});
	write_f32(&dir.join("fx_level_in.f32"), &input);
	write_f32(&dir.join("fx_level.f32"), &out);
	// tone: a 1 kHz sine with a weak third harmonic on the left, noise on the right
	let tone = stereo((2.0 * SR) as usize, |i| {
		let s = 0.5 * (2.0 * PI * 1000.0 * i as f64 / SR).sin();
		(s + 0.001 * (2.0 * PI * 3000.0 * i as f64 / SR).sin(), s + 1e-4 * n.next())
	});
	write_f32(&dir.join("fx_tone.f32"), &tone);
	// decay: loud noise for 2 s, then a decay; and one whose level grows again
	let decays = |grow: bool, n: &mut Noise| {
		stereo((6.0 * SR) as usize, |i| {
			let t = i as f64 / SR;
			let g = if t < 2.0 {
				1.0
			} else if grow && t > 4.0 {
				(-2.0 * 2.0f64).exp() * (t - 3.0)
			} else {
				(-2.0 * (t - 2.0)).exp()
			};
			(g * n.next(), g * n.next())
		})
	};
	write_f32(&dir.join("fx_decay.f32"), &decays(false, &mut n));
	write_f32(&dir.join("fx_grow.f32"), &decays(true, &mut n));
	// clicks: fx.h, and its renders: a 220 Hz tone; a step at 0.5 s in drive up, a smooth change elsewhere
	let fx = dir.join("awva/dsp/include/awva");
	std::fs::create_dir_all(&fx).unwrap();
	std::fs::write(fx.join("fx.h"), FX_H).unwrap();
	let out_dir = dir.join("tools/harness/out");
	std::fs::create_dir_all(&out_dir).unwrap();
	for (tag, step) in [("drive_up", true), ("drive_down", false), ("tilt_up", false), ("tilt_down", false)] {
		let x = stereo((1.2 * SR) as usize, |i| {
			let t = i as f64 / SR;
			let g = if step { if t < 0.5 { 0.3 } else { 0.6 } } else { 0.3 + 0.3 * ((t - 0.5).clamp(0.0, 0.2) / 0.2) };
			let s = g * (2.0 * PI * 220.0 * t).sin() + 1e-5 * n.next();
			(s, 0.9 * s)
		});
		write_f32(&out_dir.join(format!("fx_clk_{tag}.f32")), &x);
	}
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
		r"peak ref 0.7290  peak test 0.7358  max|err| 0.3
overall SNR 39.2 dB
worst 0.5s segment SNR 37.3 dB at t=1.5s
loudness envelope (20 ms, frames within 40 dB of peak): median |diff| 0.09 dB, 95% 0.09 dB, max 0.11 dB
band energies (1/3 oct, within 60 dB of peak): median |diff| 0.11 dB, 95% 0.35 dB, mean diff +0.12 dB
exit 0
"
	);
	assert_eq!(
		f.run(&["compare", "cmp_ref.f32", "cmp_test.f32"]),
		r"peak ref 0.7290  peak test 0.7358  max|err| 0.3
overall SNR 39.2 dB
worst 0.5s segment SNR 37.3 dB at t=1.5s
exit 0
"
	);
	assert_eq!(
		f.run(&["compare", "cmp_ref.f32", "cmp_ref.f32"]),
		r"peak ref 0.7290  peak test 0.7290  max|err| 0
bit-identical
exit 0
"
	);
	assert_eq!(
		f.run(&["compare", "cmp_ref.f32", "cmp_nan.f32", "--wav"]),
		r"peak ref 0.7290  peak test nan  max|err| nan
overall SNR inf dB
worst 0.5s segment SNR 37.3 dB at t=1.5s
!! NON-FINITE SAMPLES IN TEST OUTPUT
exit 0
"
	);
	// the WAVs as compare.py wrote them (16 bit, x0.25, clipped; the NaN a 0): its samples there
	let wav = std::fs::read(f.0.join("cmp_nan.wav")).unwrap();
	assert_eq!((wav.len(), &wav[..4], &wav[36..40]), (44 + 2 * 153_600, &b"RIFF"[..], &b"data"[..]));
	let sample = |i: usize| i16::from_le_bytes([wav[44 + 2 * i], wav[45 + 2 * i]]);
	assert_eq!((sample(100_000), sample(81_600)), (0, 2392));
	assert!(f.0.join("cmp_ref.wav").is_file());
}

#[test]
fn ir() {
	let f = Fixtures::new();
	assert_eq!(
		f.run(&["ir", "fx_ir.f32"]),
		r"L: IR energy 155.213 (+21.9 dB), RT60 (T30) 1.56 s, EDT 1.52 s, envelope residual std 0.26 dB, residual autocorr max 0.24, late spectrum peaks (150-5000 Hz, 18 frames): 996 Hz +10.5 dB, 1008 Hz +8.5 dB, 3551 Hz +2.7 dB (ideal noise: +2.5 dB)
R: IR energy 157.077 (+22.0 dB), RT60 (T30) 1.55 s, EDT 1.51 s, envelope residual std 0.30 dB, residual autocorr max 0.20, late spectrum peaks (150-5000 Hz, 18 frames): 996 Hz +10.4 dB, 1008 Hz +8.5 dB, 3539 Hz +3.3 dB (ideal noise: +2.5 dB)
L/R correlation of the IR +0.034
exit 0
"
	);
	assert_eq!(
		f.run(&["ir", "fx_ir.f32", "--skip", "3"]),
		r"L: IR energy 152.305 (+21.8 dB), RT60 (T30) 1.56 s, EDT 1.53 s, envelope residual std 0.26 dB, residual autocorr max 0.24, late spectrum peaks (150-5000 Hz, 18 frames): 996 Hz +10.5 dB, 1008 Hz +8.5 dB, 3551 Hz +2.8 dB (ideal noise: +2.5 dB)
R: IR energy 154.000 (+21.9 dB), RT60 (T30) 1.55 s, EDT 1.52 s, envelope residual std 0.30 dB, residual autocorr max 0.20, late spectrum peaks (150-5000 Hz, 18 frames): 996 Hz +10.4 dB, 1008 Hz +8.5 dB, 3539 Hz +3.4 dB (ideal noise: +2.5 dB)
L/R correlation of the IR +0.035
exit 0
"
	);
}

#[test]
fn level_tone_decay() {
	let f = Fixtures::new();
	assert_eq!(
		f.run(&["level", "fx_level.f32", "fx_level_in.f32"]),
		r"peak in 1.001 out 1.201 | RMS in 0.362 out L 0.434 R 0.204 | loudness out-in per 0.5 s: median -0.53 dB, min -0.58, max -0.45
max |2nd difference| in 0.007 out 0.008
exit 0
"
	);
	assert_eq!(
		f.run(&["tone", "fx_tone.f32", "1000"]),
		r"L: energy beyond +-200 Hz of 1000 Hz: -54.0 dB, strongest far component 3000 Hz at -53.5 dB re carrier
R: energy beyond +-200 Hz of 1000 Hz: -75.8 dB, strongest far component 5504 Hz at -107.7 dB re carrier
exit 0
"
	);
	assert_eq!(
		f.run(&["tone", "fx_tone.f32", "1000", "--from", "1.2"]),
		r"L: energy beyond +-200 Hz of 1000 Hz: -54.0 dB, strongest far component 3000 Hz at -53.5 dB re carrier
R: energy beyond +-200 Hz of 1000 Hz: -75.8 dB, strongest far component 5887 Hz at -104.9 dB re carrier
exit 0
"
	);
	assert_eq!(
		f.run(&["decay", "fx_decay.f32", "2"]),
		r"RMS per second after the input stopped: -11 -28 -46 -63 dB
monotonic decay
exit 0
"
	);
	assert_eq!(
		f.run(&["decay", "fx_grow.f32", "2"]),
		r"RMS per second after the input stopped: -11 -28 -36 -32 dB
!! LEVEL GROWS after the input stopped
exit 0
"
	);
}

#[test]
fn corr() {
	// fx_suite.sh's numpy: np.sum(L * R) / np.sqrt(np.sum(L ** 2) * np.sum(R ** 2)), {c:.3f}
	let f = Fixtures::new();
	assert_eq!(f.run(&["corr", "fx_ir.f32", "fx_tone.f32", "fx_level.f32"]), "fx_ir: 0.039\nfx_tone: 1.000\nfx_level: 1.000\nexit 0\n");
}

#[test]
fn usb_tone() {
	let f = Fixtures::new();
	assert_eq!(
		f.run(&["usb-tone", "usb_16.wav"]),
		r"usb_16.wav: 2 channels, 48000 Hz, 3.0 s
  channel 0 (left): -6.02 dBFS (expect -6.02), 1000.0118 Hz = +11.79 ppm vs 1000 Hz, residual floor 6.9e-06, glitches 1
    glitch at    1.3000 s (0:01.3000), size 6.53e-02
  channel 1 (right): -6.02 dBFS (expect -6.02), 500.0000 Hz = +0.00 ppm vs 500 Hz, residual floor 1.8e-05, glitches 0
result: 1 problems
exit 1
"
	);
	assert_eq!(
		f.run(&["usb-tone", "usb_24.wav"]),
		r"usb_24.wav: 2 channels, 48000 Hz, 2.5 s
  channel 0 (left): -6.02 dBFS (expect -6.02), 1000.0000 Hz = +0.00 ppm vs 1000 Hz, residual floor 6.7e-08, glitches 0
  channel 1 (right): -6.02 dBFS (expect -6.02), 500.0000 Hz = +0.00 ppm vs 500 Hz, residual floor 6.2e-08, glitches 0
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
  channel 0 (left): -6.02 dBFS (expect -6.02), 1000.0208 Hz = +20.84 ppm vs 1000 Hz, residual floor 2.9e-07, glitches 1
    glitch at    1.1338 s (0:01.1338), size 2.12e-02
result: 1 problems
exit 1
"
	);
}

#[test]
fn clicks() {
	let f = Fixtures::new();
	let params = analysis::clicks::params(FX_H);
	assert_eq!(analysis::clicks::render_args(&params).join("\n"), CLICK_ARGS.join("\n"));
	let report = analysis::clicks::report(&params, &f.0.join("tools/harness/out")).unwrap();
	assert_eq!(
		report.join("\n") + "\nexit 0\n",
		r"parameter jump  HF burst vs steady state (dB)  HF burst re signal (dB)
    drive   up    +1.0   -71.2
     tilt down    +0.6   -71.8
    drive down    +0.1   -72.4
     tilt   up    -0.2   -72.5
exit 0
"
	);
}

/// fx_clicks.py args on FX_H
const CLICK_ARGS: &[&str] = &[
	"fx_clk_drive_up",
	"src=sine",
	"freq=220",
	"amp=2",
	"seconds=1.2",
	"drive=0.3",
	"phmix=0.5",
	"chmix=0.5",
	"trdepth=0.5",
	"dlmix=0.5",
	"dltime=100",
	"rvmix=0.5",
	"drive=0.0",
	"@0.5:drive=1.0",
	";;",
	"fx_clk_drive_down",
	"src=sine",
	"freq=220",
	"amp=2",
	"seconds=1.2",
	"drive=0.3",
	"phmix=0.5",
	"chmix=0.5",
	"trdepth=0.5",
	"dlmix=0.5",
	"dltime=100",
	"rvmix=0.5",
	"drive=1.0",
	"@0.5:drive=0.0",
	";;",
	"fx_clk_tilt_up",
	"src=sine",
	"freq=220",
	"amp=2",
	"seconds=1.2",
	"drive=0.3",
	"phmix=0.5",
	"chmix=0.5",
	"trdepth=0.5",
	"dlmix=0.5",
	"dltime=100",
	"rvmix=0.5",
	"tilt=-1.0",
	"@0.5:tilt=1.0",
	";;",
	"fx_clk_tilt_down",
	"src=sine",
	"freq=220",
	"amp=2",
	"seconds=1.2",
	"drive=0.3",
	"phmix=0.5",
	"chmix=0.5",
	"trdepth=0.5",
	"dlmix=0.5",
	"dltime=100",
	"rvmix=0.5",
	"tilt=1.0",
	"@0.5:tilt=-1.0",
];
