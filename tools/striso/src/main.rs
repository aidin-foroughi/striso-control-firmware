//! The striso command (see lib.rs and `striso help`).
use std::io::Write as _;

fn main() {
	let argv: Vec<String> = std::env::args().skip(1).collect();
	let stdout = std::io::stdout();
	let mut out = stdout.lock();
	let r = striso::run(&argv, &mut out);
	let _ = out.flush();
	if let Err(e) = r {
		eprintln!("{e}");
		std::process::exit(if argv.is_empty() || e == striso::USAGE { 2 } else { 1 });
	}
}
