//! A recording of the board's USB audio test tone (`striso cmd u`, 'Stcu': left 1 kHz, right
//! 500 Hz, -6 dBFS) checked: each channel's level, its frequency in the recording's own sample
//! clock (exactly 1000 / 500 Hz unless the host resampled) and every glitch. A pure sine satisfies
//! x[n] - 2 cos(w) x[n-1] + x[n-2] = 0, so a dropped, repeated or zeroed sample shows as a spike in
//! that residual (a dropped sample at 1 kHz gives ~1e-2 full scale; 24-bit quantisation noise is
//! ~1e-7).
use std::f64::consts::PI;

use crate::audio::Wav;
use crate::np;
use crate::pyfmt::{e, f, fs};

/// The report on `wav` (named `name` in it), and the number of problems found: channels without
/// the tone and glitches.
pub fn check(name: &str, wav: &Wav) -> (Vec<String>, usize) {
	let sr = wav.rate as f64;
	let mut out = vec![format!("{name}: {} channels, {} Hz, {} s", wav.channels, wav.rate, f(wav.frames() as f64 / sr, 1))];
	if wav.rate != 48000 {
		out.push("  note: not 48000 Hz: the host resampled (set the project / device rate to 48000 Hz)".into());
	}
	let mut bad = 0;
	for (c, f0) in [1000.0, 500.0].into_iter().enumerate().take(wav.channels) {
		let s = wav.channel(c);
		let on: Vec<usize> = (0..s.len()).filter(|&i| s[i].abs() > 0.05).collect();
		if (on.len() as f64) < sr {
			out.push(format!("  channel {c}: no tone"));
			bad += 1;
			continue;
		}
		// the fade in and out of the recording left out
		let first = on[0] + 100;
		let s = &s[first..on[on.len() - 1] - 100];
		let (freq, amp) = frequency(s, sr, f0);
		let w = 2.0 * PI * freq / sr;
		let k = 2.0 * w.cos();
		let res: Vec<f64> = (0..s.len().saturating_sub(2)).map(|i| s[i + 2] - k * s[i + 1] + s[i]).collect();
		let abs: Vec<f64> = res.iter().map(|v| v.abs()).collect();
		let floor = np::median(&abs);
		let thr = np::py_max(&[1e-4, 50.0 * floor]);
		let hits: Vec<usize> = (0..abs.len()).filter(|&i| abs[i] > thr).collect();
		// hits closer than 10 samples are one event
		let events: Vec<usize> = hits.iter().enumerate().filter(|&(j, &h)| j == 0 || h - hits[j - 1] > 10).map(|(_, &h)| h).collect();
		out.push(format!(
			"  channel {c} ({}): {} dBFS (expect -6.02), {} Hz = {} ppm vs {} Hz, residual floor {}, glitches {}",
			if c == 0 { "left" } else { "right" },
			f(20.0 * amp.log10(), 2),
			f(freq, 4),
			fs((freq / f0 - 1.0) * 1e6, 2),
			f(f0, 0),
			e(floor, 1),
			events.len()
		));
		for &h in events.iter().take(20) {
			let t = (first + h + 1) as f64 / sr;
			let size = np::max(&abs[h..(h + 10).min(abs.len())]);
			out.push(format!("    glitch at {t:9.4} s ({}:{:07.4}), size {}", (t / 60.0).floor() as i64, t % 60.0, e(size, 2)));
		}
		bad += events.len();
	}
	if wav.channels < 2 {
		out.push("  channel 1: no tone (a mono recording: the 500 Hz channel isn't in it)".into());
		bad += 1;
	}
	out.push(format!("result: {}", if bad == 0 { "CLEAN".into() } else { format!("{bad} problems") }));
	(out, bad)
}

/// The frequency of a sine near `f0` from the phase slope of the signal demodulated at `f0`
/// (robust, sub-ppm), and its amplitude.
fn frequency(x: &[f64], sr: f64, f0: f64) -> (f64, f64) {
	let k = -2.0 * PI * f0;
	let n = (sr / f0) as usize * 10; // the average of 10 periods
	let blocks = x.len() / n;
	let (mut phase, mut mag) = (Vec::with_capacity(blocks), Vec::with_capacity(blocks));
	for b in 0..blocks {
		let (re, im): (Vec<f64>, Vec<f64>) = (b * n..(b + 1) * n)
			.map(|i| {
				let a = k * (i as f64 / sr);
				(x[i] * a.cos(), x[i] * a.sin())
			})
			.unzip();
		let (re, im) = (np::mean(&re), np::mean(&im));
		phase.push(im.atan2(re));
		mag.push(re.hypot(im));
	}
	let t: Vec<f64> = (0..blocks).map(|b| (b as f64 + 0.5) * n as f64 / sr).collect();
	let slope = np::slope(&t, &np::unwrap(&phase));
	(f0 + slope / (2.0 * PI), 2.0 * np::mean(&mag))
}

#[cfg(test)]
mod tests {
	use super::*;

	#[test]
	fn a_mono_recording_is_not_clean() {
		let s: Vec<f64> = (0..96000).map(|i| 0.5 * (2.0 * PI * 1000.0 * f64::from(i) / 48000.0).sin()).collect();
		let (r, bad) = check("mono", &Wav { rate: 48000, channels: 1, samples: s });
		assert!(bad >= 1 && !r.iter().any(|l| l.contains("CLEAN")), "{r:?}"); // (before: CLEAN)
	}
}
