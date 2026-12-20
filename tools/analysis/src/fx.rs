//! The master effects' measurements on their stereo renders (awva_render --fx: awva's effects),
//! interleaved, 48 kHz.
//!   ir     a reverb impulse response: energy, RT60 (T30 from the Schroeder curve), envelope
//!          flutter, persistent spectral peaks (ringing)
//!   level  level against the input: peak, RMS, loudness per 0.5 s, sample jumps
//!   tone   spectral purity of a sine input: the energy away from the carrier
//!   decay  RMS per second after the input stopped (stability)
//!   corr   the correlation of the channels
use crate::audio::SR;
use crate::np;
use crate::numpy_rng::Rng;
use crate::pyfmt::{f, fs};

/// 10 log10(x), x at least 1e-300 (NaN stays NaN).
fn db(x: f64) -> f64 {
	if x.is_nan() { x } else { 10.0 * x.max(1e-300).log10() }
}

/// The correlation of two signals (1: the same, up to a gain).
fn correlation(l: &[f64], r: &[f64]) -> f64 {
	let lr: Vec<f64> = l.iter().zip(r).map(|(a, b)| a * b).collect();
	np::sum(&lr) / (np::sum_sq(l) * np::sum_sq(r)).sqrt()
}

/// The impulse response's report (`x`: the render of an impulse at 50 ms; the first `skip_ms` of
/// it, the dry impulse, left out).
pub fn ir(x: &[f64], skip_ms: f64) -> Result<Vec<String>, String> {
	let from = ((0.05 * SR) as usize * 2).min(x.len());
	let (mut l, mut r) = np::split(&x[from..]);
	let skip = ((skip_ms * 1e-3 * SR) as usize).min(l.len());
	l[..skip].fill(0.0);
	r[..skip].fill(0.0);
	let mut out = Vec::new();
	for (h, name) in [(&l, "L"), (&r, "R")] {
		out.push(ir_channel(h, name)?);
	}
	out.push(format!("L/R correlation of the IR {}", fs(correlation(&l, &r), 3)));
	Ok(out)
}

fn ir_channel(h: &[f64], name: &str) -> Result<String, String> {
	let energy = np::sum_sq(h);
	// Schroeder backward integration
	let mut edc = vec![0.0; h.len()];
	let mut acc = 0.0;
	for i in (0..h.len()).rev() {
		acc += h[i] * h[i];
		edc[i] = acc;
	}
	let edc_db: Vec<f64> = edc.iter().map(|e| db(e / edc[0])).collect();
	// the time the decay first reaches `level` dB, NaN if it never does
	let t_at = |level: f64| edc_db.iter().position(|&v| v <= level).map_or(f64::NAN, |i| i as f64 / SR);
	let (t5, t35) = (t_at(-5.0), t_at(-35.0));
	let rt = (t35 - t5) * 2.0;
	let edt = t_at(-10.0) * 6.0;
	let never = |what: &str| format!("{name}: the impulse response never decays by {what}");
	if t5.is_nan() {
		return Err(never("5 dB"));
	}
	// flutter: the 5 ms RMS envelope (dB) less a smooth trend (100 ms moving average), -5 to -45 dB
	let w = (0.005 * SR) as usize;
	let env: Vec<f64> = h.chunks_exact(w).map(|b| db(np::mean_sq(b))).collect();
	let i0 = ((t5 * SR / w as f64) as usize + 1).min(env.len());
	let t45 = t_at(-45.0);
	let i1 = if t45.is_finite() { (t45 * SR / w as f64) as usize } else { env.len() }.clamp(i0, env.len());
	let seg = &env[i0..i1];
	const K: usize = 20;
	if seg.len() <= 2 * K {
		return Err(format!("{name}: the decay from -5 to -45 dB is too short to measure its envelope ({} frames of 5 ms)", seg.len()));
	}
	let trend = |i: usize| (i.saturating_sub(K / 2)..(i + K / 2).min(seg.len())).map(|m| seg[m] * (1.0 / K as f64)).sum::<f64>();
	let resid: Vec<f64> = (K..seg.len() - K).map(|i| seg[i] - trend(i)).collect();
	// the periodicity of the residual: discrete echoes or flutter show as a peak
	let m = np::mean(&resid);
	let rc: Vec<f64> = resid.iter().map(|v| v - m).collect();
	let ac = |lag: usize| rc[lag..].iter().zip(&rc).map(|(a, b)| a * b).sum::<f64>();
	let acmax = if rc.len() > 3 { np::max(&(2..rc.len().min(40)).map(|lag| ac(lag) / ac(0)).collect::<Vec<_>>()) } else { f64::NAN };
	// ringing: the energy-normalized spectra of the late tail (-20..-50 dB) averaged; a persistent
	// mode stands out of their 1/3-octave smoothed average. The same statistic on Gaussian noise
	// frames is the reference.
	const F: usize = 4096;
	let t20 = t_at(-20.0);
	if t20.is_nan() {
		return Err(never("20 dB"));
	}
	let a0 = (t20 * SR) as usize;
	let t50 = t_at(-50.0);
	let a1 = if t50.is_finite() { (t50 * SR) as usize } else { h.len() };
	let starts: Vec<usize> = (a0..(a0 + 1).max(a1.saturating_sub(F))).step_by(F / 2).collect();
	if starts.last().is_some_and(|&s| s + F > h.len()) {
		return Err(format!("{name}: the tail after -20 dB is shorter than a frame of {F} samples"));
	}
	let spectrum = Spectrum::new(F);
	let prom = spectrum.peak_prominence(starts.iter().map(|&i| &h[i..i + F]));
	let mut rng = Rng::new(7);
	let noise: Vec<f64> = (0..5)
		.map(|_| {
			let frames: Vec<Vec<f64>> = starts.iter().map(|_| (0..F).map(|_| rng.standard_normal()).collect()).collect();
			np::max(&spectrum.peak_prominence(&frames))
		})
		.collect();
	let mut order: Vec<usize> = (0..prom.len()).collect();
	order.sort_by(|&a, &b| prom[a].total_cmp(&prom[b]));
	let peaks: Vec<String> = order
		.iter()
		.rev()
		.take(3)
		.map(|&i| format!("{} Hz +{} dB", f(spectrum.freqs[spectrum.band.start + i], 0), f(prom[i], 1)))
		.collect();
	Ok(format!(
		"{name}: IR energy {} ({} dB), RT60 (T30) {} s, EDT {} s, envelope residual std {} dB, residual autocorr max {}, \
		 late spectrum peaks (150-5000 Hz, {} frames): {} (ideal noise: +{} dB)",
		f(energy, 3),
		fs(db(energy), 1),
		f(rt, 2),
		f(edt, 2),
		f(np::std(&resid), 2),
		f(acmax, 2),
		starts.len(),
		peaks.join(", "),
		f(np::median(&noise), 1)
	))
}

/// The ringing statistic's spectra: Hann frames of `n` samples, the bins from 150 Hz to 5 kHz,
/// each against the mean of its 1/3 octave.
struct Spectrum {
	win: Vec<f64>,
	freqs: Vec<f64>,
	band: std::ops::Range<usize>,
	third: Vec<std::ops::Range<usize>>,
}

impl Spectrum {
	fn new(n: usize) -> Self {
		let freqs = np::rfftfreq(n, SR);
		let band = freqs.partition_point(|&v| v <= 150.0)..freqs.partition_point(|&v| v < 5000.0);
		let sixth = 2f64.powf(1.0 / 6.0);
		let third = band
			.clone()
			.map(|i| freqs.partition_point(|&v| v < freqs[i] / sixth)..freqs.partition_point(|&v| v <= freqs[i] * sixth))
			.collect();
		Self { win: np::hanning(n), freqs, band, third }
	}

	/// Each band bin's prominence (dB) in the average of the frames' normalized spectra.
	fn peak_prominence<F: AsRef<[f64]>>(&self, frames: impl IntoIterator<Item = F>) -> Vec<f64> {
		let mut spec = vec![0.0; self.freqs.len()];
		for fr in frames {
			let s = np::power_spectrum(fr.as_ref(), &self.win);
			let total = np::sum(&s);
			for (acc, v) in spec.iter_mut().zip(&s) {
				*acc += v / total;
			}
		}
		self.band.clone().zip(&self.third).map(|(i, r)| db(spec[i] / np::mean(&spec[r.clone()]))).collect()
	}
}

/// The level against the input `d` (mono): peaks, RMS, the loudness difference per 0.5 s (the
/// input's loud parts), the largest sample jumps.
pub fn level(x: &[f64], d: &[f64]) -> Vec<String> {
	let n = d.len().min(x.len() / 2);
	let (x, d) = (&x[..2 * n], &d[..n]);
	let w = (0.5 * SR) as usize;
	let ld: Vec<f64> = d.chunks_exact(w).map(|b| db(np::mean_sq(b))).collect();
	let lw: Vec<f64> = x.chunks_exact(2 * w).map(|b| db(np::mean_sq(b))).collect();
	let top = np::max(&ld);
	let diff: Vec<f64> = ld.iter().zip(&lw).filter(|(i, _)| **i > top - 30.0).map(|(i, o)| o - i).collect();
	let (l, r) = np::split(x);
	vec![
		format!(
			"peak in {} out {} | RMS in {} out L {} R {} | loudness out-in per 0.5 s: median {} dB, min {}, max {}",
			f(np::max_abs(d), 3),
			f(np::max_abs(x), 3),
			f(np::mean_sq(d).sqrt(), 3),
			f(np::mean_sq(&l).sqrt(), 3),
			f(np::mean_sq(&r).sqrt(), 3),
			fs(np::median(&diff), 2),
			fs(np::min(&diff), 2),
			fs(np::max(&diff), 2)
		),
		// sample to sample jumps (the second difference), against the input's
		format!("max |2nd difference| in {} out {}", f(np::max_abs(&np::diff(d, 2)), 3), f(np::max_abs(&np::diff_stereo(x, 2)), 3)),
	]
}

/// The spectral purity of a sine of `f0` Hz, from `t_from` s: the energy beyond 200 Hz of it.
pub fn tone(x: &[f64], f0: f64, t_from: f64) -> Result<Vec<String>, String> {
	let x = &x[((t_from * SR) as usize * 2).min(x.len())..];
	let frames = x.len() / 2;
	if frames == 0 {
		return Err(format!("no signal after {t_from} s"));
	}
	let n = (1usize << ((frames as f64).log2() as u32)).min(1 << 18);
	let win = np::blackman(n);
	let freqs = np::rfftfreq(n, SR);
	let (l, r) = np::split(&x[..2 * n]);
	let mut out = Vec::new();
	for (c, name) in [(l, "L"), (r, "R")] {
		let s = np::power_spectrum(&c, &win);
		let near = |i: usize| (freqs[i] - f0).abs() < 200.0;
		let far: Vec<usize> = (0..s.len()).filter(|&i| !near(i) && freqs[i] > 20.0).collect();
		let sf: Vec<f64> = far.iter().map(|&i| s[i]).collect();
		let sn: Vec<f64> = (0..s.len()).filter(|&i| near(i)).map(|i| s[i]).collect();
		if sf.is_empty() || sn.is_empty() {
			return Err(format!("{n} samples after {t_from} s: too few to tell {f0} Hz from the rest"));
		}
		out.push(format!(
			"{name}: energy beyond +-200 Hz of {} Hz: {} dB, strongest far component {} Hz at {} dB re carrier",
			f(f0, 0),
			f(db(np::sum(&sf) / np::sum(&s)), 1),
			f(freqs[far[np::argmax(&sf)]], 0),
			f(db(np::max(&sf) / np::max(&sn)), 1)
		));
	}
	Ok(out)
}

/// The RMS of every second after the input stopped at `t_end` s, and whether it ever grows; Err:
/// fewer than two whole seconds after it (nothing to tell).
pub fn decay(x: &[f64], t_end: f64) -> Result<Vec<String>, String> {
	let sr = SR as usize;
	let frames = x.len() / 2;
	let rms: Vec<f64> =
		((t_end * SR) as usize..(frames + 1).saturating_sub(sr)).step_by(sr).map(|k| np::mean_sq(&x[2 * k..2 * (k + sr)]).sqrt()).collect();
	let levels: Vec<String> = rms.iter().map(|&r| f(20.0 * np::py_max(&[r, 1e-30]).log10(), 0)).collect();
	if rms.len() < 2 {
		return Err(format!("decay: {} whole seconds after {t_end} s: two are needed to tell a decay", rms.len()));
	}
	let grows = rms.windows(2).any(|p| p[0] > 1e-6 && p[1] > p[0] * 1.05);
	Ok(vec![
		format!("RMS per second after the input stopped: {} dB", levels.join(" ")),
		if grows { "!! LEVEL GROWS after the input stopped" } else { "monotonic decay" }.into(),
	])
}

/// The correlation of the channels (1: mono).
pub fn corr(x: &[f64]) -> f64 {
	let (l, r) = np::split(x);
	correlation(&l, &r)
}

#[cfg(test)]
mod tests {
	use super::*;

	#[test]
	fn a_decay_needs_two_seconds_after_the_input() {
		let x = vec![0.0; 2 * 3 * 48000];
		assert!(decay(&x, 0.5).is_ok());
		assert!(decay(&x, 2.5).is_err()); // (before: "monotonic decay" over nothing)
		assert!(decay(&x, 9.0).is_err());
	}
}
