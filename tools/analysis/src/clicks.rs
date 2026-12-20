//! The click test of the master effects: for every fx parameter, a steady 220 Hz tone with every
//! stage running, the parameter jumping from its minimum to its maximum (and back) at 0.5 s. A
//! click shows as a burst of energy above about 6 kHz right after the jump, against the steady
//! states before and after.
use std::path::Path;

use crate::audio::{SR, load_stereo};
use crate::np;
use crate::pyfmt::fs;

/// Every render's settings but the parameter's.
const BASE: &[&str] = &[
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
];

/// An fx parameter and its range, as fx.h writes them.
#[derive(Debug, PartialEq)]
pub struct Param {
	pub name: String,
	pub min: String,
	pub max: String,
}

/// The parameters of awva's fx.h: its table's entries `{{"<name>", "<group>", <min>f, <max>f, ...`.
pub fn params(fx_h: &str) -> Vec<Param> {
	fn word(s: &str) -> Option<&str> {
		let w = s.trim().strip_prefix('"')?.strip_suffix('"')?;
		(!w.is_empty() && w.chars().all(|c| c.is_ascii_alphanumeric() || c == '_')).then_some(w)
	}
	fn number(s: &str) -> Option<&str> {
		let n = s.trim().strip_suffix('f')?;
		n.parse::<f64>().is_ok().then_some(n)
	}
	fx_h.split("{{")
		.skip(1)
		.filter_map(|entry| {
			let f: Vec<&str> = entry.split('}').next()?.split(',').collect();
			let (name, _group, min, max) = (word(f.first()?)?, word(f.get(1)?)?, number(f.get(2)?)?, number(f.get(3)?)?);
			Some(Param { name: name.into(), min: min.into(), max: max.into() })
		})
		.collect()
}

/// A render's name: fx_clk_<parameter>_<up|down>.
fn tag(p: &Param, dir: &str) -> String {
	format!("fx_clk_{}_{dir}", p.name)
}

/// fx_test.sh's arguments for the renders: each parameter up and down, the runs separated by ';;'.
pub fn render_args(params: &[Param]) -> Vec<String> {
	let mut args = Vec::new();
	for p in params {
		for (dir, from, to) in [("up", &p.min, &p.max), ("down", &p.max, &p.min)] {
			if !args.is_empty() {
				args.push(";;".into());
			}
			args.push(tag(p, dir));
			args.extend(BASE.iter().map(|s| s.to_string()));
			args.push(format!("{}={from}", p.name));
			args.push(format!("@0.5:{}={to}", p.name));
		}
	}
	args
}

/// The report on the renders in `dir` (<tag>.f32): the HF burst against the steady state and
/// against the signal, the worst first.
pub fn report(params: &[Param], dir: &Path) -> Result<Vec<String>, String> {
	let mut rows = Vec::new();
	for p in params {
		for d in ["up", "down"] {
			let x = load_stereo(&dir.join(format!("{}.f32", tag(p, d))))?;
			// the energy above ~6 kHz: the 4th difference is a crude high-pass (+24 dB/oct)
			let h = np::diff_stereo(&x, 4);
			let w = (0.01 * SR) as usize;
			let e = |t0: f64| {
				let i = (t0 * SR) as usize;
				np::mean_sq(&h[(2 * i).min(h.len())..(2 * (i + w)).min(h.len())])
			};
			let before = np::py_max(&[e(0.40), e(0.45)]);
			let after = np::py_max(&[e(1.0), e(1.1)]);
			let jump = np::py_max(&(0..5).map(|k| e(0.5 + k as f64 * 0.01)).collect::<Vec<_>>());
			let sig = np::mean_sq(&x[2 * (0.4 * SR) as usize..2 * (0.5 * SR) as usize]);
			let ratio = 10.0 * (jump / np::py_max(&[before, after, 1e-20])).log10();
			let level = 10.0 * (np::py_max(&[jump, 1e-30]) / sig).log10();
			rows.push((ratio, p.name.as_str(), d, level));
		}
	}
	rows.sort_by(|a, b| b.0.total_cmp(&a.0).then(b.1.cmp(a.1)).then(b.2.cmp(a.2)).then(b.3.total_cmp(&a.3)));
	let mut out = vec!["parameter jump  HF burst vs steady state (dB)  HF burst re signal (dB)".to_string()];
	out.extend(rows.iter().map(|(ratio, name, d, level)| format!("{name:>9} {d:>4}  {:>6}  {:>6}", fs(*ratio, 1), fs(*level, 1))));
	Ok(out)
}

#[cfg(test)]
mod tests {
	use super::*;

	#[test]
	fn reads_the_fx_table() {
		let h = r#"
    {{"drive", "drive", 0.0f, 1.0f, awva::ParamKind::continuous, AWVA_NO_TEXT}, 0.0f, 0.0f, 1},            // saturation amount
    {{"tilt", "drive", -1.0f, 1.0f, awva::ParamKind::continuous, AWVA_NO_TEXT}, 0.0f, 0.0f, 1},
    {{"bypass", "out", 0.0f, 1.0f, awva::ParamKind::toggle, AWVA_NO_TEXT}, 0.0f, NO_OFF, 0},
    static const char *x = "{{not, a, param}}";
"#;
		let p = params(h);
		let names: Vec<_> = p.iter().map(|p| (p.name.as_str(), p.min.as_str(), p.max.as_str())).collect();
		assert_eq!(names, [("drive", "0.0", "1.0"), ("tilt", "-1.0", "1.0"), ("bypass", "0.0", "1.0")]);
		let a = render_args(&p[..1]);
		assert_eq!(a[0], "fx_clk_drive_up");
		assert_eq!(a[12..14], ["drive=0.0", "@0.5:drive=1.0"]);
		assert_eq!(a[14], ";;");
		assert_eq!(a[15], "fx_clk_drive_down");
		assert_eq!(a.last().unwrap(), "@0.5:drive=0.0");
	}
}
