//! The array arithmetic of the measurements, computed as numpy computes it where the order of the
//! operations shows in the results: sums pairwise in blocks of 8192 (numpy's reductions), windows
//! and frequencies from numpy's formulas, its percentile, median and unwrap. The analysis scripts
//! this crate replaced were numpy; their numbers are the goldens of the tests.
use std::f64::consts::PI;

/// numpy's sum of a float64 array: pairwise within each block of 8192 (the reduction's buffer),
/// the blocks added in order.
pub fn sum(a: &[f64]) -> f64 {
	a.chunks(8192).fold(0.0, |acc, c| acc + pairwise(c))
}

fn pairwise(a: &[f64]) -> f64 {
	let n = a.len();
	if n < 8 {
		a.iter().fold(0.0, |acc, &v| acc + v)
	} else if n <= 128 {
		let mut r = [0.0; 8];
		r.copy_from_slice(&a[..8]);
		let whole = n - n % 8;
		for block in a[8..whole].as_chunks::<8>().0 {
			for (acc, v) in r.iter_mut().zip(block) {
				*acc += v;
			}
		}
		let res = ((r[0] + r[1]) + (r[2] + r[3])) + ((r[4] + r[5]) + (r[6] + r[7]));
		a[whole..].iter().fold(res, |acc, &v| acc + v)
	} else {
		let half = n / 2;
		let half = half - half % 8;
		pairwise(&a[..half]) + pairwise(&a[half..])
	}
}

/// The sum of the squares.
pub fn sum_sq(a: &[f64]) -> f64 {
	sum(&a.iter().map(|v| v * v).collect::<Vec<_>>())
}

pub fn mean(a: &[f64]) -> f64 {
	sum(a) / a.len() as f64
}

pub fn mean_sq(a: &[f64]) -> f64 {
	sum_sq(a) / a.len() as f64
}

/// The standard deviation (numpy's std: of the population).
pub fn std(a: &[f64]) -> f64 {
	let m = mean(a);
	mean_sq(&a.iter().map(|v| v - m).collect::<Vec<_>>()).sqrt()
}

/// The largest value; NaN if there is one (numpy's max).
pub fn max(a: &[f64]) -> f64 {
	a.iter().fold(f64::NEG_INFINITY, |m, &v| if m.is_nan() || v.is_nan() { f64::NAN } else { m.max(v) })
}

/// The smallest value; NaN if there is one (numpy's min).
pub fn min(a: &[f64]) -> f64 {
	a.iter().fold(f64::INFINITY, |m, &v| if m.is_nan() || v.is_nan() { f64::NAN } else { m.min(v) })
}

pub fn max_abs(a: &[f64]) -> f64 {
	a.iter().fold(0.0, |m: f64, v| if m.is_nan() || v.is_nan() { f64::NAN } else { m.max(v.abs()) })
}

/// Python's max(): the first of the largest (a NaN wins only where it comes first).
pub fn py_max(xs: &[f64]) -> f64 {
	xs[1..].iter().fold(xs[0], |m, &v| if v > m { v } else { m })
}

/// The index of the first largest value (of the first NaN if there is one, as numpy's).
pub fn argmax(a: &[f64]) -> usize {
	a.iter().position(|v| v.is_nan()).unwrap_or_else(|| a.iter().enumerate().fold(0, |best, (i, &v)| if v > a[best] { i } else { best }))
}

/// Sorted, or None if there is a NaN (numpy's median and percentile are NaN then).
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

/// numpy's percentile (method "linear"), `q` in percent.
pub fn percentile(a: &[f64], q: f64) -> f64 {
	let Some(s) = sorted(a).filter(|s| !s.is_empty()) else { return f64::NAN };
	let v = (s.len() - 1) as f64 * (q / 100.0);
	let i = v.floor();
	let (lo, hi) = if v >= (s.len() - 1) as f64 { (s[s.len() - 1], s[s.len() - 1]) } else { (s[i as usize], s[i as usize + 1]) };
	let t = v - i;
	let d = hi - lo;
	if t >= 0.5 { hi - d * (1.0 - t) } else { lo + d * t }
}

/// The `n`-th forward difference (numpy's diff: the first difference `n` times).
pub fn diff(a: &[f64], n: usize) -> Vec<f64> {
	let mut d = a.to_vec();
	for _ in 0..n {
		d = d.windows(2).map(|w| w[1] - w[0]).collect();
	}
	d
}

/// The `n`-th forward difference of an interleaved stereo signal, each channel's own.
pub fn diff_stereo(x: &[f64], n: usize) -> Vec<f64> {
	let (l, r) = split(x);
	let (l, r) = (diff(&l, n), diff(&r, n));
	l.iter().zip(&r).flat_map(|(a, b)| [*a, *b]).collect()
}

/// An interleaved stereo signal's two channels.
pub fn split(x: &[f64]) -> (Vec<f64>, Vec<f64>) {
	(x.iter().step_by(2).copied().collect(), x.iter().skip(1).step_by(2).copied().collect())
}

/// numpy's hanning(m).
pub fn hanning(m: usize) -> Vec<f64> {
	window(m, |angle| 0.5 + 0.5 * angle(PI).cos())
}

/// numpy's blackman(m).
pub fn blackman(m: usize) -> Vec<f64> {
	window(m, |angle| 0.42 + 0.5 * angle(PI).cos() + 0.08 * angle(2.0 * PI).cos())
}

/// A cosine window as numpy computes it, for n = 1-m, 3-m, ... m-1: `w` gets angle(k) =
/// k * n / (m - 1), in that order of operations.
fn window(m: usize, w: impl Fn(&dyn Fn(f64) -> f64) -> f64) -> Vec<f64> {
	if m == 1 {
		return vec![1.0];
	}
	let den = (m - 1) as f64;
	(0..m)
		.map(|i| {
			let n = (2 * i) as f64 + 1.0 - m as f64;
			w(&|k| k * n / den)
		})
		.collect()
}

/// numpy's rfftfreq(n, 1 / sr): the frequencies of the bins of an n-point real FFT.
pub fn rfftfreq(n: usize, sr: f64) -> Vec<f64> {
	let val = 1.0 / (n as f64 * (1.0 / sr));
	(0..n / 2 + 1).map(|k| k as f64 * val).collect()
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

/// numpy's unwrap: phase jumps of more than pi replaced by their 2 pi complement.
pub fn unwrap(p: &[f64]) -> Vec<f64> {
	let period = 2.0 * PI;
	let mut out = p.to_vec();
	let mut correction = 0.0;
	for i in 1..p.len() {
		let dd = p[i] - p[i - 1];
		let mut ddmod = py_mod(dd + PI, period) - PI;
		if ddmod == -PI && dd > 0.0 {
			ddmod = PI;
		}
		if dd.abs() >= PI {
			correction += ddmod - dd;
		}
		out[i] = p[i] + correction;
	}
	out
}

/// Python's (and numpy's) float modulo: the sign of the divisor.
fn py_mod(a: f64, b: f64) -> f64 {
	let r = a % b;
	if r != 0.0 && (r < 0.0) != (b < 0.0) { r + b } else { r }
}

/// The least-squares slope of y over x (numpy's polyfit(x, y, 1)[0]).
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
	fn percentile_and_median_as_numpy() {
		// numpy 2.2.6: np.percentile([3, 1, 4, 1, 5, 9, 2, 6], 95) = 7.949999999999998, np.median: 3.5
		let a = [3.0, 1.0, 4.0, 1.0, 5.0, 9.0, 2.0, 6.0];
		assert_eq!(percentile(&a, 95.0), 7.949999999999998);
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
