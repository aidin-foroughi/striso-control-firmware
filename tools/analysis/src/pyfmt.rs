//! Numbers printed as the analysis scripts printed them (Python's format specifications): the
//! reports read the same, and the tests compare them with the scripts' own output.

/// `{x:.pf}`
pub fn f(x: f64, p: usize) -> String {
	special(x, false).unwrap_or_else(|| format!("{x:.p$}"))
}

/// `{x:+.pf}`
pub fn fs(x: f64, p: usize) -> String {
	special(x, true).unwrap_or_else(|| format!("{x:+.p$}"))
}

/// `{x:.pe}`: the exponent with its sign and at least two digits (1.5e-07).
pub fn e(x: f64, p: usize) -> String {
	if let Some(s) = special(x, false) {
		return s;
	}
	let s = format!("{x:.p$e}");
	let (m, exp) = s.split_once('e').expect("an exponent");
	let exp: i32 = exp.parse().expect("an exponent");
	format!("{m}e{}{:02}", if exp < 0 { '-' } else { '+' }, exp.abs())
}

/// `{x:.pg}`: p significant digits, fixed or with an exponent, trailing zeros removed.
pub fn g(x: f64, p: usize) -> String {
	if let Some(s) = special(x, false) {
		return s;
	}
	if x == 0.0 {
		return if x.is_sign_negative() { "-0" } else { "0" }.into();
	}
	let p = p.max(1);
	let s = format!("{x:.prec$e}", prec = p - 1);
	let (m, exp) = s.split_once('e').expect("an exponent");
	let exp: i32 = exp.parse().expect("an exponent");
	if -4 <= exp && exp < p as i32 {
		trim(&format!("{x:.prec$}", prec = (p as i32 - 1 - exp) as usize)).into()
	} else {
		format!("{}e{}{:02}", trim(m), if exp < 0 { '-' } else { '+' }, exp.abs())
	}
}

fn trim(s: &str) -> &str {
	if s.contains('.') { s.trim_end_matches('0').trim_end_matches('.') } else { s }
}

/// nan and the infinities as Python writes them.
fn special(x: f64, sign: bool) -> Option<String> {
	let s = if x.is_nan() {
		"nan"
	} else if x.is_infinite() {
		"inf"
	} else {
		return None;
	};
	Some(match (x.is_sign_negative() && !x.is_nan(), sign) {
		(true, _) => format!("-{s}"),
		(false, true) => format!("+{s}"),
		(false, false) => s.into(),
	})
}

#[cfg(test)]
mod tests {
	use super::*;

	#[test]
	fn as_python() {
		// Python: f"{0.125:.2f}" '0.12', f"{0.375:.2f}" '0.38', f"{2.5:.0f}" '2', f"{-0.04:+.1f}" '-0.0'
		assert_eq!(f(0.125, 2), "0.12");
		assert_eq!(f(0.375, 2), "0.38");
		assert_eq!(f(2.5, 0), "2");
		assert_eq!(fs(-0.04, 1), "-0.0");
		assert_eq!(fs(3.0, 2), "+3.00");
		assert_eq!(f(f64::NAN, 2), "nan");
		assert_eq!(fs(f64::NAN, 1), "+nan");
		assert_eq!(f(f64::INFINITY, 1), "inf");
		// f"{1.234e-7:.1e}" '1.2e-07', f"{12345.0:.2e}" '1.23e+04'
		assert_eq!(e(1.234e-7, 1), "1.2e-07");
		assert_eq!(e(12345.0, 2), "1.23e+04");
		// f"{x:.3g}": 0.000123456 '0.000123', 1.5e-05 '1.5e-05', 123456.0 '1.23e+05', 0.1 '0.1', 99.96 '100', 1000.0 '1e+03'
		assert_eq!(g(0.000123456, 3), "0.000123");
		assert_eq!(g(1.5e-5, 3), "1.5e-05");
		assert_eq!(g(123456.0, 3), "1.23e+05");
		assert_eq!(g(0.1, 3), "0.1");
		assert_eq!(g(99.96, 3), "100");
		assert_eq!(g(1000.0, 3), "1e+03");
		assert_eq!(g(0.0, 3), "0");
	}
}
