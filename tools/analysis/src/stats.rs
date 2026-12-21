//! The array arithmetic of the measurements: sums, means, order statistics, a window, a real FFT's
//! power, phase unwrapping and a least-squares slope. A NaN in an input shows in the result.
use std::f64::consts::PI;

pub fn sum(a: &[f64]) -> f64 {
	a.iter().sum()
}

/// The sum of the squares.
pub fn sum_sq(a: &[f64]) -> f64 {
	a.iter().map(|v| v * v).sum()
}

pub fn mean(a: &[f64]) -> f64 {
	sum(a) / a.len() as f64
}

pub fn mean_sq(a: &[f64]) -> f64 {
	sum_sq(a) / a.len() as f64
}

/// The largest value; NaN if there is one.
pub fn max(a: &[f64]) -> f64 {
	a.iter().fold(f64::NEG_INFINITY, |m, &v| if m.is_nan() || v.is_nan() { f64::NAN } else { m.max(v) })
}

pub fn max_abs(a: &[f64]) -> f64 {
	a.iter().fold(0.0, |m: f64, v| if m.is_nan() || v.is_nan() { f64::NAN } else { m.max(v.abs()) })
}

/// Sorted, or None if there is a NaN (the median and percentiles are NaN then).
fn sorted(a: &[f64]) -> Option<Vec<f64>> {
	if a.iter().any(|v| v.is_nan()) {
		return None;
	}
	let mut s = a.to_vec();
	s.sort_by(f64::total_cmp);
	Some(s)
}

pub fn median(a: &[f64]) -> f64 {
	let Some(s) = sorted(a) else { return f64::NAN };
	let n = s.len();
	if n == 0 {
		f64::NAN
	} else if n % 2 == 1 {
		s[n / 2]
	} else {
		(s[n / 2 - 1] + s[n / 2]) / 2.0
	}
}

/// The `q`-th percentile (in percent), linear between the two nearest ranks.
pub fn percentile(a: &[f64], q: f64) -> f64 {
	let Some(s) = sorted(a).filter(|s| !s.is_empty()) else { return f64::NAN };
	let v = (s.len() - 1) as f64 * (q / 100.0);
	let i = v.floor();
	let (lo, hi) = if v >= (s.len() - 1) as f64 { (s[s.len() - 1], s[s.len() - 1]) } else { (s[i as usize], s[i as usize + 1]) };
	let t = v - i;
	lo + (hi - lo) * t
}

/// The symmetric Hann window of `m` points.
pub fn hann(m: usize) -> Vec<f64> {
	if m == 1 {
		return vec![1.0];
	}
	(0..m).map(|i| 0.5 - 0.5 * (2.0 * PI * i as f64 / (m - 1) as f64).cos()).collect()
}

/// The frequencies of the bins of an n-point real FFT.
pub fn rfftfreq(n: usize, sr: f64) -> Vec<f64> {
	(0..n / 2 + 1).map(|k| k as f64 * sr / n as f64).collect()
}

/// |rfft(x * win)|^2: the power of each bin of the real FFT of `x` under the window `win` (their
/// length a power of two).
pub fn power_spectrum(x: &[f64], win: &[f64]) -> Vec<f64> {
	let (re, im) = fft(&x.iter().zip(win).map(|(a, b)| a * b).collect::<Vec<_>>());
	(0..x.len() / 2 + 1).map(|k| re[k].hypot(im[k]).powi(2)).collect()
}

/// The FFT of a real signal whose length is a power of two (iterative radix 2): its real and
/// imaginary parts.
fn fft(x: &[f64]) -> (Vec<f64>, Vec<f64>) {
	let n = x.len();
	assert!(n.is_power_of_two(), "an FFT of {n} points: a power of two only");
	let bits = n.trailing_zeros();
	let mut re = vec![0.0; n];
	let mut im = vec![0.0; n];
	for (i, &v) in x.iter().enumerate() {
		re[if bits == 0 { 0 } else { i.reverse_bits() >> (usize::BITS - bits) }] = v;
	}
	// the twiddles of the largest stage; a stage of size `len` uses every (n / len)-th
	let tw: Vec<(f64, f64)> = (0..n / 2)
		.map(|k| {
			let a = -2.0 * PI * k as f64 / n as f64;
			(a.cos(), a.sin())
		})
		.collect();
	let mut len = 2;
	while len <= n {
		let step = n / len;
		for start in (0..n).step_by(len) {
			for k in 0..len / 2 {
				let (c, s) = tw[k * step];
				let (a, b) = (start + k, start + k + len / 2);
				let (tr, ti) = (re[b] * c - im[b] * s, re[b] * s + im[b] * c);
				re[b] = re[a] - tr;
				im[b] = im[a] - ti;
				re[a] += tr;
				im[a] += ti;
			}
		}
		len *= 2;
	}
	(re, im)
}

/// The phase `p` with every jump of more than pi between neighbours replaced by its 2 pi
/// complement.
pub fn unwrap(p: &[f64]) -> Vec<f64> {
	let mut out = p.to_vec();
	let mut correction = 0.0;
	for i in 1..p.len() {
		let d = p[i] - p[i - 1];
		if d.abs() > PI {
			correction -= 2.0 * PI * (d / (2.0 * PI)).round();
		}
		out[i] = p[i] + correction;
	}
	out
}

/// The least-squares slope of y over x.
pub fn slope(x: &[f64], y: &[f64]) -> f64 {
	let (mx, my) = (mean(x), mean(y));
	let sxy: f64 = x.iter().zip(y).map(|(a, b)| (a - mx) * (b - my)).sum();
	let sxx: f64 = x.iter().map(|a| (a - mx) * (a - mx)).sum();
	sxy / sxx
}

#[cfg(test)]
mod tests {
	use super::*;

	#[test]
	fn fft_of_a_cosine_is_two_bins() {
		let n = 64;
		let x: Vec<f64> = (0..n).map(|i| (2.0 * PI * 5.0 * i as f64 / n as f64).cos()).collect();
		let p = power_spectrum(&x, &vec![1.0; n]);
		for (k, v) in p.iter().enumerate() {
			let want = if k == 5 { (n * n / 4) as f64 } else { 0.0 };
			assert!((v - want).abs() < 1e-9, "bin {k}: {v}");
		}
	}

	#[test]
	fn percentile_and_median() {
		// sorted 1 1 2 3 4 5 6 9: the 95th percentile is at rank 6.65, 6 + 0.65 * 3
		let a = [3.0, 1.0, 4.0, 1.0, 5.0, 9.0, 2.0, 6.0];
		assert!((percentile(&a, 95.0) - 7.95).abs() < 1e-12);
		assert_eq!(median(&a), 3.5);
	}

	#[test]
	fn unwrap_removes_the_jumps() {
		let p = [3.0, -3.0, -2.5, 3.1];
		let u = unwrap(&p);
		let want = [3.0, 2.0 * PI - 3.0, 2.0 * PI - 2.5, 3.1];
		for (a, b) in u.iter().zip(want) {
			assert!((a - b).abs() < 1e-12, "{u:?}");
		}
	}
}
