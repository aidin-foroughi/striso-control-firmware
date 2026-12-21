//! striso: the Striso board tool. It talks to the board's USB console (interface 2) through
//! Striso Live's crates (striso-proto: the protocol; striso-usb: the console on nusb;
//! striso-virtual: the firmware compiled for this computer), flashes firmware through the UF2
//! bootloader's drive with a backup first and a health check after, installs engine modules into
//! the board's slots, and runs the board checks and recordings. `striso help` lists the commands.
pub mod board;
pub mod descriptors;
pub mod error;
pub mod flash;
pub mod link;
pub mod modules;
pub mod record;
pub mod smoke;
pub mod uf2;

use std::path::{Path, PathBuf};
use std::time::Duration;

use striso_proto::Target;

use crate::link::Link;

pub use error::{Error, Result};

pub const USAGE: &str = "striso: the Striso board tool (its USB console, flashing, engine modules)

Usage: striso [--virtual <striso_virtual library> [--store <file>]] <command> [arguments]

Reading the board:
  version            the firmware version, serial and calibration date (StcV)
  threads            the ChibiOS thread table (StcI)
  load [seconds]     the synth's DSP load over a window (default 2)
  profile [seconds]  the strisy engine's per-section cycle profile (default 2)
  voice [name|n]     the voices (strisy, then the installed modules' engines), or switch to one:
                     voice bowed, voice pad, voice 12
  params [voice|fx|touch|keys]   the live parameters: the voice's (default), the effects', the touch
                     sensitivity, the per-key sensitivity factors
  slots              the engine-module slots (Stco) and the engines loaded from them (Stce); a slot
                     whose module faulted when it ran is flagged
  bank2              bank 2's flash controller (Stcb): its registers, the erases and writes since boot
  cmd <X> [wait]     sends Stc<X> and prints the reply (wait: seconds of quiet that end it, 0.3)
  smoke [--scan-seconds N] [--switch-all]
                     the board smoke test: version, state, layout, heroes, StcW and back, the idle
                     scan; --switch-all also steps every voice and reports the load peaks
  check-scan [seconds]   the scanner processes every scan exactly once (StcE twice, default 30 s)
  descriptors <out.json> the USB descriptors as the board reports them (USB only); check them with
                     python3 tools/usbaudio/check_descriptors.py --dump <out.json>

Recording (the stream is switched on, and off again at the end):
  record-keys <seconds> <out.csv>          the key stream, for the host harness
  record-raw <seconds> <out base> [--no-stream]   the raw key scans (StcR) and the stream
  calib <label> [seconds]                  every key's pressure under a static load -> tools/calib
  calib --analyze <label1> <label2> [ratio]   two loads: every key's slope and intercept

Changing the board:
  set [voice|fx|touch|keys] <name|i> <value>   sets a live parameter (set touch pressure 1.5)
  save-touch         saves the live touch settings, key factors and voice keys to the board's user
                     settings: backs up the old ones, reboots, checks the values after
  bootloader         reboots into the UF2 bootloader drive
  backup             the bootloader (if needed), then a copy of the drive: CURRENT.UF2 (all 2 MB)
                     and its restorable parts
  flash <file.uf2> [--no-backup]
                     refuses anything outside the app region (bank 1), backs up, flashes, waits for
                     the reboot and checks the board: the console, the version, the load, the stack
  check-uf2 <file.uf2> [--version <v> | --version-header <fwversion.h>]
                     no board: flash's checks of the file, and the version it carries
  install-modules <dir> [--order va,modal,...] [--dry-run | --verify] [--yes]
                     engine packages (<dir>/<id>.awvapkg) into the module slots, in --order, else
                     <dir>/order.txt's (the build's), guarded: every check first, states what an
                     install can lose, writes only with --yes, each slot read back, the first
                     failure stops; --verify after the next boot (--virtual: on the virtual board,
                     its slots in --store, default <dir>/virtual.store)

--virtual runs a command on the virtual board (striso_virtual, the firmware compiled for this
computer) instead of the board on USB; its slots: --store <file>, else a copy of the build's
factory store.
Folders (outside the repository, next to the firmware checkout by default):
  STRISO_BACKUP_DIR    board backups (default: <firmware checkout>/../backup)
  STRISO_RELEASES_DIR  official release UF2s for recovery (default: <firmware checkout>/../firmware)
Close Striso Live first: one program holds the board's USB interface at a time.
";

/// The run's options and the command's own arguments.
struct Args {
	virtual_lib: Option<PathBuf>,
	store: Option<PathBuf>,
	rest: Vec<String>,
}

fn parse_global(argv: &[String]) -> Result<Args> {
	let mut a = Args { virtual_lib: None, store: None, rest: Vec::new() };
	let mut it = argv.iter();
	while let Some(x) = it.next() {
		match x.as_str() {
			"--virtual" => a.virtual_lib = Some(it.next().ok_or_else(|| Error::usage("--virtual <striso_virtual library>"))?.into()),
			"--store" => a.store = Some(it.next().ok_or_else(|| Error::usage("--store <file>"))?.into()),
			_ => a.rest.push(x.clone()),
		}
	}
	Ok(a)
}

/// `--flag`: there, and removed from `args`.
fn flag(args: &mut Vec<String>, name: &str) -> bool {
	let n = args.len();
	args.retain(|a| a != name);
	args.len() != n
}

/// `--name <value>`: its value, both removed from `args`.
fn option(args: &mut Vec<String>, name: &str) -> Result<Option<String>> {
	let Some(i) = args.iter().position(|a| a == name) else { return Ok(None) };
	if i + 1 >= args.len() {
		return Err(Error::usage(format!("{name} needs a value")));
	}
	let v = args.remove(i + 1);
	args.remove(i);
	Ok(Some(v))
}

fn seconds(args: &[String], i: usize, default: f64) -> Result<f64> {
	args.get(i).map_or(Ok(default), |s| parse_seconds(s))
}

/// A number of seconds: finite and not negative (a Duration of anything else panics).
fn parse_seconds(s: &str) -> Result<f64> {
	s.parse::<f64>().ok().filter(|v| v.is_finite() && *v >= 0.0).ok_or_else(|| Error::usage(format!("not a number of seconds: {s}")))
}

/// A command whose reply is never empty: its reply, or "StcX: no reply" (not an empty line).
fn replied(link: &mut dyn Link, cmd: &[u8], wait: Duration) -> Result<String> {
	let r = link.command(cmd, wait);
	if r.trim().is_empty() { Err(Error::no_reply(format!("Stc{}", link::latin1(cmd)))) } else { Ok(r) }
}

fn usage() -> Error {
	Error::usage(USAGE)
}

/// The calibration recordings' folder: STRISO_CALIB_DIR, else tools/calib.
fn calib_dir() -> PathBuf {
	match std::env::var("STRISO_CALIB_DIR") {
		Ok(v) if !v.is_empty() => v.into(),
		_ => Path::new(env!("CARGO_MANIFEST_DIR")).join("../calib"),
	}
}

/// Runs a command line (without the program's name). Err: what for stderr (exit 1; 2: the usage).
pub fn run(argv: &[String], out: &mut dyn std::io::Write) -> Result<()> {
	let a = parse_global(argv)?;
	let mut args = a.rest;
	if args.is_empty() {
		return Err(usage());
	}
	let command = args.remove(0);
	let vl = a.virtual_lib.as_deref();
	// (the board's console; `loose`: the board may be in its bootloader, or about to be)
	let open = || link::open_connected(vl, a.store.as_deref());
	let loose = || link::open(vl, a.store.as_deref());
	let say = |out: &mut dyn std::io::Write, s: &str| {
		let _ = writeln!(out, "{s}");
	};
	let short = board::SHORT;
	match command.as_str() {
		"help" | "--help" | "-h" => say(out, USAGE),
		"version" => say(out, replied(open()?.as_mut(), b"V", short)?.trim()),
		"threads" => say(out, replied(open()?.as_mut(), b"I", short)?.trim_end()),
		"load" => {
			let s = seconds(&args, 0, 2.0)?;
			say(
				out,
				&board::load(open()?.as_mut(), s)
					.map_or_else(|e| format!("no load reading (stock firmware?): {e}"), |l| board::load_line(&l)),
			);
		}
		"profile" => {
			let s = seconds(&args, 0, 2.0)?;
			let mut l = open()?;
			l.command(b"P", short);
			l.sleep(Duration::from_secs_f64(s));
			say(out, l.command(b"P", short).trim_end());
		}
		"voice" => {
			let mut l = open()?;
			match args.first() {
				Some(which) => say(out, &board::select_voice(l.as_mut(), which)?),
				None => {
					for v in board::voices(l.as_mut())? {
						say(out, &format!("{} {:2} {}", if v.current { '*' } else { ' ' }, v.index, v.name));
					}
				}
			}
		}
		"params" => {
			let t = match args.first() {
				Some(n) => board::target(n).ok_or_else(|| Error::usage(format!("no target {n}: voice, fx, touch or keys")))?,
				None => Target::Voice,
			};
			let (head, ps) = board::params(open()?.as_mut(), t);
			say(out, &head);
			for p in &ps {
				say(out, &board::param_line(p));
			}
		}
		"set" => {
			let (t, rest) = match args.first().and_then(|n| board::target(n)) {
				Some(t) => (t, &args[1..]),
				None => (Target::Voice, &args[..]),
			};
			let [which, value] = rest else { return Err(Error::usage("set [voice|fx|touch|keys] <name|i> <value>")) };
			say(out, &board::set_param(open()?.as_mut(), t, which, value)?);
		}
		"save-touch" => flash::save_touch(open()?.as_mut(), &flash::Folders::from_env(), out)?,
		"cmd" => {
			let x = args.first().ok_or_else(|| Error::usage("cmd <X> [wait]"))?;
			let wait = seconds(&args, 1, 0.3)?;
			let r = open()?.command(x.as_bytes(), Duration::from_secs_f64(wait));
			say(out, r.trim_end());
		}
		"bank2" => say(out, replied(open()?.as_mut(), b"b", short)?.trim_end()),
		"slots" => modules::show_slots(open()?.as_mut(), out)?,
		"smoke" => {
			let scan = option(&mut args, "--scan-seconds")?
				.map_or(Ok(10.0), |s| parse_seconds(&s).map_err(|e| Error::usage(format!("--scan-seconds: {e}"))))?;
			let all = flag(&mut args, "--switch-all");
			let mut l = open()?;
			let mut emit = |s: String| {
				let _ = writeln!(out, "{s}");
				let _ = out.flush();
			};
			smoke::Smoke::new(l.as_mut(), &mut emit).run(scan, all)?;
		}
		"check-scan" => {
			let s = seconds(&args, 0, 30.0)?;
			smoke::scan_check(open()?.as_mut(), s, out)?;
		}
		"descriptors" => {
			if vl.is_some() {
				return Err(Error::usage("descriptors: the board on USB only"));
			}
			descriptors::dump(Path::new(args.first().ok_or_else(|| Error::usage("descriptors <out.json>"))?), out)?;
		}
		"record-keys" => {
			let [s, path] = &args[..] else { return Err(Error::usage("record-keys <seconds> <out.csv>")) };
			let s = parse_seconds(s)?;
			record::record_keys(open()?.as_mut(), s, Path::new(path), out)?;
		}
		"record-raw" => {
			let stream = !flag(&mut args, "--no-stream");
			let [s, base] = &args[..] else { return Err(Error::usage("record-raw <seconds> <out base> [--no-stream]")) };
			let s: u32 = s.parse().map_err(|_| Error::usage("seconds: 1..99"))?;
			record::record_raw(open()?.as_mut(), s, base, stream, out)?;
		}
		"calib" => {
			if flag(&mut args, "--analyze") {
				let [l1, l2, ratio @ ..] = &args[..] else { return Err(Error::usage("calib --analyze <label1> <label2> [ratio]")) };
				let ratio = ratio.first().map_or(Ok(2.0), |r| r.parse::<f64>().map_err(|_| Error::usage(format!("not a ratio: {r}"))))?;
				record::calib_analyze(&calib_dir(), l1, l2, ratio, out)?;
			} else {
				let label = args.first().ok_or_else(|| Error::usage("calib <label> [seconds]"))?;
				let s = seconds(&args, 1, 5.0)?;
				record::calib_record(open()?.as_mut(), label, s, &calib_dir(), out)?;
			}
		}
		"bootloader" => {
			let d = flash::enter_bootloader(loose()?.as_mut())?;
			say(out, &d.display().to_string());
		}
		"backup" => {
			let mut l = loose()?;
			let d = flash::enter_bootloader(l.as_mut())?;
			flash::backup(&d, &flash::Folders::from_env().backups, out)?;
		}
		"flash" => {
			let no_backup = flag(&mut args, "--no-backup");
			let f = args.first().ok_or_else(|| Error::usage("flash <file.uf2> [--no-backup]"))?;
			flash::flash(loose()?.as_mut(), Path::new(f), !no_backup, &flash::Folders::from_env(), out)?;
		}
		"check-uf2" => {
			let want = match (option(&mut args, "--version")?, option(&mut args, "--version-header")?) {
				(Some(v), _) => Some(v),
				(None, Some(h)) => {
					// the build's fwversion.h: #define FWVERSION "<version>"
					let t = std::fs::read_to_string(&h).map_err(Error::file(Path::new(&h)))?;
					Some(t.split('"').nth(1).ok_or_else(|| Error::usage(format!("{h}: no version in it")))?.to_string())
				}
				_ => None,
			};
			let f = args.first().ok_or_else(|| Error::usage("check-uf2 <file.uf2> [--version <v> | --version-header <fwversion.h>]"))?;
			let data = std::fs::read(f).map_err(Error::file(Path::new(f)))?;
			uf2::check_uf2(&data)?;
			let got = uf2::uf2_version(&data);
			if let Some(w) = want
				&& got.as_deref() != Some(w.as_str())
			{
				return Err(Error::Failed(format!("{f}: carries version {got:?}, expected {w:?}")));
			}
			say(out, &format!("{f}: {} blocks, all in the app region; version {}", data.len() / 512, got.as_deref().unwrap_or("(none)")));
		}
		"install-modules" => {
			let mut o = modules::InstallOptions {
				order: option(&mut args, "--order")?.map(|s| s.split(',').filter(|x| !x.is_empty()).map(str::to_string).collect()),
				dry_run: flag(&mut args, "--dry-run"),
				verify: flag(&mut args, "--verify"),
				yes: flag(&mut args, "--yes"),
				tag: link::image_tag(vl.is_some()),
				..Default::default()
			};
			let [dir] = &args[..] else {
				return Err(Error::usage("install-modules <dir> [--order a,b,...] [--dry-run | --verify] [--yes]"));
			};
			o.dir = PathBuf::from(dir);
			let store = a.store.clone().unwrap_or_else(|| o.dir.join("virtual.store"));
			modules::install_modules(&o, &mut || link::open_connected(vl, Some(&store)), out)?;
		}
		_ => return Err(usage()),
	}
	Ok(())
}

#[cfg(test)]
mod tests {
	use super::*;

	#[test]
	fn seconds_are_finite_and_not_negative() {
		assert_eq!(parse_seconds("2.5").unwrap(), 2.5);
		assert_eq!(parse_seconds("0").unwrap(), 0.0);
		for bad in ["-1", "NaN", "inf", "-inf", "x", ""] {
			assert!(parse_seconds(bad).is_err(), "{bad}"); // (before: a Duration of it panicked)
		}
	}
}
