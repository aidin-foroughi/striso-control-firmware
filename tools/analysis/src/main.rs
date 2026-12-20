//! The analysis command (see lib.rs and `analysis help`).
use std::io::Write as _;

fn main() {
	let argv: Vec<String> = std::env::args().skip(1).collect();
	let stdout = std::io::stdout();
	let mut out = stdout.lock();
	let r = analysis::run(&argv, &mut out);
	let _ = out.flush();
	match r {
		Ok(status) => std::process::exit(status),
		Err(e) => {
			eprintln!("{e}");
			std::process::exit(if argv.is_empty() || e == analysis::USAGE { 2 } else { 1 });
		}
	}
}
