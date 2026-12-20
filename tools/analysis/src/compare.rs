//! Two renders of the same performance compared: sample by sample (SNR overall and of the worst
//! 0.5 s), or, with `perceptual`, by their loudness envelopes (20 ms) and 1/3-octave band energies
//! (84 ms frames), for changes that alter the noise realization but should not alter the sound.
use crate::audio::SR;
use crate::np;
use crate::pyfmt::{f, fs, g};

/// 10 log10(x), infinite unless x > 0.
fn db(x: f64) -> f64 {
	if x > 0.0 { 10.0 * x.log10() } else { f64::INFINITY }
}

/// The report on `test` against `refr` (mono renders, compared over the shorter's length; renders
/// of different lengths are said to differ, whatever their common part).
pub fn compare(refr: &[f64], test: &[f64], perceptual: bool) -> Vec<String> {
	let n = refr.len().min(test.len());
	let lengths = (refr.len() != test.len()).then(|| format!("!! LENGTHS DIFFER: ref {} samples, test {}", refr.len(), test.len()));
	let (refr, test) = (&refr[..n], &test[..n]);
	let err: Vec<f64> = test.iter().zip(refr).map(|(t, r)| t - r).collect();
	let mut out =
		vec![format!("peak ref {}  peak test {}  max|err| {}", f(np::max_abs(refr), 4), f(np::max_abs(test), 4), g(np::max_abs(&err), 3))];
	// (a NaN counts as a difference)
	if err.iter().any(|&v| v != 0.0) {
		out.push(format!("overall SNR {} dB", f(db(np::sum_sq(refr) / np::sum_sq(&err)), 1)));
		// the worst segment, the near-silent ones left out
		let seg = (0.5 * SR) as usize;
		let mut worst = (f64::INFINITY, 0.0);
		for i in (0..n.saturating_sub(seg)).step_by(seg) {
			let p = np::sum_sq(&refr[i..i + seg]);
			if p > seg as f64 * 1e-8 {
				let s = (db(p / np::sum_sq(&err[i..i + seg]).max(1e-300)), i as f64 / SR);
				if s.0 < worst.0 || (s.0 == worst.0 && s.1 < worst.1) {
					worst = s;
				}
			}
		}
		out.push(format!("worst 0.5s segment SNR {} dB at t={}s", f(worst.0, 1), f(worst.1, 1)));
	} else if lengths.is_none() {
		out.push("bit-identical".into());
	} else {
		out.push(format!("the first {n} samples bit-identical"));
	}
	out.extend(lengths);
	if perceptual {
		out.extend(perceptual_lines(refr, test));
	}
	if !test.iter().all(|v| v.is_finite()) {
		out.push("!! NON-FINITE SAMPLES IN TEST OUTPUT".into());
	}
	out
}

fn perceptual_lines(refr: &[f64], test: &[f64]) -> [String; 2] {
	// loudness envelopes: RMS per 20 ms, the frames within 40 dB of the peak
	let w = (0.02 * SR) as usize;
	let rms = |x: &[f64]| -> Vec<f64> { x.chunks_exact(w).map(|b| np::mean_sq(b).sqrt()).collect() };
	let (er, et) = (rms(refr), rms(test));
	let floor = np::max(&er) * 10f64.powf(-40.0 / 20.0);
	let d: Vec<f64> = er.iter().zip(&et).filter(|(r, _)| **r > floor).map(|(r, t)| (20.0 * ((t + 1e-12) / r).log10()).abs()).collect();
	let loudness = format!(
		"loudness envelope (20 ms, frames within 40 dB of peak): median |diff| {} dB, 95% {} dB, max {} dB",
		f(np::median(&d), 2),
		f(np::percentile(&d, 95.0), 2),
		f(np::max(&d), 2)
	);
	// band energies: 1/3 octave, 100 Hz .. 16 kHz, per 4096-sample frame (Hann), within 60 dB of the peak
	const F: usize = 4096;
	let win = np::hanning(F);
	let freqs = np::rfftfreq(F, SR);
	let edges: Vec<f64> = (0..22).map(|k| 100.0 * 2f64.powf(k as f64 / 3.0)).collect();
	let bins: Vec<std::ops::Range<usize>> = edges
		.windows(2)
		.map(|e| {
			let lo = freqs.partition_point(|&v| v < e[0]);
			lo..lo + freqs[lo..].partition_point(|&v| v < e[1])
		})
		.collect();
	let bands = |x: &[f64]| -> Vec<f64> {
		let p = np::power_spectrum(x, &win);
		bins.iter().map(|r| np::sum(&p[r.clone()])).collect()
	};
	let (mut br, mut bt) = (Vec::new(), Vec::new());
	for i in (0..refr.len().saturating_sub(F)).step_by(F) {
		br.extend(bands(&refr[i..i + F]));
		bt.extend(bands(&test[i..i + F]));
	}
	let floor = np::max(&br) * 1e-6;
	let d: Vec<f64> = br.iter().zip(&bt).filter(|(r, _)| **r > floor).map(|(r, t)| 10.0 * ((t + 1e-30) / r).log10()).collect();
	let ad: Vec<f64> = d.iter().map(|v| v.abs()).collect();
	let bands = format!(
		"band energies (1/3 oct, within 60 dB of peak): median |diff| {} dB, 95% {} dB, mean diff {} dB",
		f(np::median(&ad), 2),
		f(np::percentile(&ad, 95.0), 2),
		fs(np::mean(&d), 2)
	);
	[loudness, bands]
}

#[cfg(test)]
mod tests {
	use super::*;

	#[test]
	fn renders_of_different_lengths_are_not_identical() {
		let a = vec![0.25; 1000];
		assert!(compare(&a, &a, false).contains(&"bit-identical".to_string()));
		let r = compare(&a, &a[..600], false); // (before: "bit-identical")
		assert!(
			!r.contains(&"bit-identical".to_string()) && r.iter().any(|l| l == "!! LENGTHS DIFFER: ref 1000 samples, test 600"),
			"{r:?}"
		);
	}
}
