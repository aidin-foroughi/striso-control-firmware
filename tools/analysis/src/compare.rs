//! Two renders of the same performance compared: sample by sample (SNR overall and of the worst
//! 0.5 s), or, with `perceptual`, by their loudness envelopes (20 ms) and 1/3-octave band energies
//! (84 ms frames), for changes that alter the noise realization but should not alter the sound.
use crate::audio::SR;
use crate::stats;

/// 10 log10(x), infinite unless x > 0.
fn db(x: f64) -> f64 {
	if x > 0.0 { 10.0 * x.log10() } else { f64::INFINITY }
}

/// The report on `test` against `refr` (mono renders, compared over the shorter's length; renders
/// of different lengths are said to differ, whatever their common part), and the number of
/// problems: different lengths, non-finite samples in `test`.
pub fn compare(refr: &[f64], test: &[f64], perceptual: bool) -> (Vec<String>, usize) {
	let n = refr.len().min(test.len());
	let lengths = (refr.len() != test.len()).then(|| format!("!! LENGTHS DIFFER: ref {} samples, test {}", refr.len(), test.len()));
	let (refr, test) = (&refr[..n], &test[..n]);
	let err: Vec<f64> = test.iter().zip(refr).map(|(t, r)| t - r).collect();
	let mut out =
		vec![format!("peak ref {:.4}  peak test {:.4}  max|err| {:.4}", stats::max_abs(refr), stats::max_abs(test), stats::max_abs(&err))];
	// (a NaN counts as a difference)
	if err.iter().any(|&v| v != 0.0) {
		out.push(format!("overall SNR {:.1} dB", db(stats::sum_sq(refr) / stats::sum_sq(&err))));
		// the worst segment, the near-silent ones left out
		let seg = (0.5 * SR) as usize;
		let mut worst: Option<(f64, f64)> = None;
		for i in (0..n.saturating_sub(seg)).step_by(seg) {
			let p = stats::sum_sq(&refr[i..i + seg]);
			if p > seg as f64 * 1e-8 {
				let s = (db(p / stats::sum_sq(&err[i..i + seg]).max(1e-300)), i as f64 / SR);
				if worst.is_none_or(|w| s.0 < w.0) {
					worst = Some(s);
				}
			}
		}
		out.push(match worst {
			Some((snr, t)) => format!("worst 0.5s segment SNR {snr:.1} dB at t={t:.1}s"),
			None => "worst 0.5s segment: none, every one near-silent in the reference".into(),
		});
	} else if lengths.is_none() {
		out.push("bit-identical".into());
	} else {
		out.push(format!("the first {n} samples the same, bit for bit"));
	}
	let mut problems = usize::from(lengths.is_some());
	out.extend(lengths);
	if perceptual {
		out.extend(perceptual_lines(refr, test));
	}
	if !test.iter().all(|v| v.is_finite()) {
		out.push("!! NON-FINITE SAMPLES IN TEST OUTPUT".into());
		problems += 1;
	}
	(out, problems)
}

fn perceptual_lines(refr: &[f64], test: &[f64]) -> [String; 2] {
	// loudness envelopes: RMS per 20 ms, the frames within 40 dB of the peak
	let w = (0.02 * SR) as usize;
	let rms = |x: &[f64]| -> Vec<f64> { x.chunks_exact(w).map(|b| stats::mean_sq(b).sqrt()).collect() };
	let (er, et) = (rms(refr), rms(test));
	let floor = stats::max(&er) * 10f64.powf(-40.0 / 20.0);
	let d: Vec<f64> = er.iter().zip(&et).filter(|(r, _)| **r > floor).map(|(r, t)| (20.0 * ((t + 1e-12) / r).log10()).abs()).collect();
	let loudness = format!(
		"loudness envelope (20 ms, frames within 40 dB of peak): median |diff| {:.2} dB, 95% {:.2} dB, max {:.2} dB",
		stats::median(&d),
		stats::percentile(&d, 95.0),
		stats::max(&d)
	);
	// band energies: 1/3 octave, 100 Hz .. 16 kHz, per 4096-sample frame (Hann), within 60 dB of the peak
	const F: usize = 4096;
	let win = stats::hann(F);
	let freqs = stats::rfftfreq(F, SR);
	let edges: Vec<f64> = (0..22).map(|k| 100.0 * 2f64.powf(k as f64 / 3.0)).collect();
	let bins: Vec<std::ops::Range<usize>> = edges
		.windows(2)
		.map(|e| {
			let lo = freqs.partition_point(|&v| v < e[0]);
			lo..lo + freqs[lo..].partition_point(|&v| v < e[1])
		})
		.collect();
	let bands = |x: &[f64]| -> Vec<f64> {
		let p = stats::power_spectrum(x, &win);
		bins.iter().map(|r| stats::sum(&p[r.clone()])).collect()
	};
	let (mut br, mut bt) = (Vec::new(), Vec::new());
	for i in (0..refr.len().saturating_sub(F)).step_by(F) {
		br.extend(bands(&refr[i..i + F]));
		bt.extend(bands(&test[i..i + F]));
	}
	let floor = stats::max(&br) * 1e-6;
	let d: Vec<f64> = br.iter().zip(&bt).filter(|(r, _)| **r > floor).map(|(r, t)| 10.0 * ((t + 1e-30) / r).log10()).collect();
	let ad: Vec<f64> = d.iter().map(|v| v.abs()).collect();
	let bands = format!(
		"band energies (1/3 oct, within 60 dB of peak): median |diff| {:.2} dB, 95% {:.2} dB, mean diff {:+.2} dB",
		stats::median(&ad),
		stats::percentile(&ad, 95.0),
		stats::mean(&d)
	);
	[loudness, bands]
}

#[cfg(test)]
mod tests {
	use super::*;

	#[test]
	fn renders_of_different_lengths_are_not_identical() {
		let a = vec![0.25; 1000];
		assert_eq!(compare(&a, &a, false).1, 0);
		assert!(compare(&a, &a, false).0.contains(&"bit-identical".to_string()));
		let (r, problems) = compare(&a, &a[..600], false); // (before: "bit-identical")
		assert!(
			!r.contains(&"bit-identical".to_string()) && r.iter().any(|l| l == "!! LENGTHS DIFFER: ref 1000 samples, test 600"),
			"{r:?}"
		);
		assert_eq!(problems, 1); // (before: no problem, exit 0)
	}

	#[test]
	fn non_finite_samples_are_a_problem() {
		let a = vec![0.25; 48000];
		let mut b = a.clone();
		b[100] = f64::NAN;
		let (r, problems) = compare(&a, &b, false);
		assert!(r.iter().any(|l| l == "!! NON-FINITE SAMPLES IN TEST OUTPUT"), "{r:?}");
		assert_eq!(problems, 1); // (before: exit 0)
	}

	#[test]
	fn a_near_silent_reference_has_no_worst_segment() {
		let a = vec![1e-6; 3 * 48000];
		let b: Vec<f64> = a.iter().map(|v| v * 2.0).collect();
		let (r, _) = compare(&a, &b, false);
		// (before: "worst 0.5s segment SNR inf dB at t=0.0s")
		assert!(r.iter().any(|l| l == "worst 0.5s segment: none, every one near-silent in the reference"), "{r:?}");
	}
}
