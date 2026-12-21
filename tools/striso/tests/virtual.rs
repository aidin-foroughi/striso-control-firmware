//! The tool against the virtual board (striso_virtual: the firmware compiled for this computer),
//! as it runs against the board on USB: the reading commands, a voice switch and a parameter, the
//! module install and its verify (and a module that faulted), save-touch through the bootloader's
//! drive, a flash and its health check.
//!
//! STRISO_VIRTUAL_LIB: the library (ctest passes the build's); STRISO_FACTORY_STORE: the build's
//! factory store (the board's install: every awva engine a module), each test on a copy of it;
//! STRISO_TEST_PACKAGES: the build's engine packages for this computer (virtual/tests' packages/).
//! Without them the tests say so and pass, unless STRISO_REQUIRE_VIRTUAL is set (ctest sets it).
use std::path::{Path, PathBuf};
use std::process::Command;

use striso::link::{Link, VirtualLink};
use striso::{flash, modules, smoke, uf2};
use striso_proto::Target;
use striso_proto::uf2 as proto_uf2;
use tempfile::TempDir;

fn env_path(name: &str) -> Option<PathBuf> {
	match std::env::var(name) {
		Ok(v) if !v.is_empty() => Some(PathBuf::from(v)),
		_ => {
			assert!(std::env::var("STRISO_REQUIRE_VIRTUAL").is_err(), "{name} is not set");
			eprintln!("{name} is not set: skipped");
			None
		}
	}
}

fn lib() -> Option<PathBuf> {
	env_path("STRISO_VIRTUAL_LIB")
}

/// The library, and a copy of the factory store (in a directory removed after the test).
fn board() -> Option<(PathBuf, TempDir, PathBuf)> {
	let (lib, factory) = (lib()?, env_path("STRISO_FACTORY_STORE")?);
	let d = tempfile::Builder::new().prefix("striso_cli_store_").tempdir().unwrap();
	let store = d.path().join("factory.store");
	std::fs::copy(factory, &store).unwrap();
	Some((lib, d, store))
}

fn run(args: &[&str]) -> Result<String, String> {
	let argv: Vec<String> = args.iter().map(|s| s.to_string()).collect();
	let mut out = Vec::new();
	let r = striso::run(&argv, &mut out);
	let text = String::from_utf8_lossy(&out).into_owned();
	r.map(|_| text.clone()).map_err(|e| format!("{e}\n(output: {text})"))
}

fn s(p: &Path) -> &str {
	p.to_str().expect("a UTF-8 path")
}

#[test]
fn reads_the_board() {
	let Some((lib, _d, store)) = board() else { return };
	let (l, st) = (s(&lib), s(&store));
	let v = run(&["--virtual", l, "--store", st, "version"]).unwrap();
	let board = VirtualLink::new(&lib, Some(&store)).unwrap();
	let fw = board.board().firmware_version();
	assert!(v.contains(&fw), "StcV {v:?} names the library's firmware {fw:?}");
	drop(board);
	let voices = run(&["--virtual", l, "--store", st, "voice"]).unwrap();
	assert!(voices.lines().next().unwrap().ends_with(" 0 strisy"), "{voices}");
	assert!(voices.lines().any(|l| l.starts_with("*  1 va:classic")), "power-on: va:classic: {voices}");
	assert!(voices.lines().count() > 10, "the factory store's engines: {voices}");
	let p = run(&["--virtual", l, "--store", st, "params", "touch"]).unwrap();
	assert!(p.starts_with("params 2 ") && p.lines().count() == 6, "{p}");
	let slots = run(&["--virtual", l, "--store", st, "slots"]).unwrap();
	assert!(slots.starts_with("slot limits: ") && slots.contains("slot  0: va ") && slots.contains("loaded, voice entries 1.."), "{slots}");
	let b2 = run(&["--virtual", l, "--store", st, "bank2"]).unwrap();
	assert!(b2.starts_with("bank2 "), "{b2}");
	// a voice and a parameter, on one board (each run boots its own)
	let mut link = VirtualLink::new(&lib, Some(&store)).unwrap();
	let r = striso::board::select_voice(&mut link, "1").unwrap();
	assert!(r.starts_with("voice 1 "), "{r}");
	assert!(striso::board::voices(&mut link).unwrap().iter().any(|v| v.index == 1 && v.current));
	let r = striso::board::select_voice(&mut link, "nothing-like-it").unwrap_err();
	assert!(matches!(r, striso::Error::Usage(_)) && r.to_string().contains("matches nothing"), "{r}");
	let (_, touch) = striso::board::params(&mut link, Target::Touch);
	let p0 = &touch[0];
	let want = (p0.min + p0.max) / 2.0;
	striso::board::set_param(&mut link, Target::Touch, &p0.name, &want.to_string()).unwrap();
	let (_, after) = striso::board::params(&mut link, Target::Touch);
	assert!((after[0].value - want).abs() < 1e-3 * want.abs().max(1.0), "{} {} -> {}", p0.name, want, after[0].value);
}

#[test]
fn the_smoke_tests_console_checks_pass() {
	let Some((lib, _d, store)) = board() else { return };
	let mut link = VirtualLink::new(&lib, Some(&store)).unwrap();
	let mut lines = Vec::new();
	let mut emit = |l: String| lines.push(l);
	let mut sm = smoke::Smoke::new(&mut link, &mut emit);
	let ok = [sm.version(), sm.state(), sm.layout(), sm.heroes(), sm.voice_w()];
	assert_eq!(ok, [true; 5], "{lines:?}");
}

/// The build's packages of the engines in `ids` in a directory of their own.
fn packages(ids: &[&str]) -> Option<TempDir> {
	let from = env_path("STRISO_TEST_PACKAGES")?;
	let d = tempfile::Builder::new().prefix("striso_cli_packages_").tempdir().unwrap();
	for i in ids {
		std::fs::copy(from.join(format!("{i}.awvapkg")), d.path().join(format!("{i}.awvapkg"))).unwrap();
	}
	Some(d)
}

#[test]
fn installs_modules_and_verifies_them() {
	let (Some(lib), Some(pk)) = (lib(), packages(&["va", "modal", "sine"])) else { return };
	let (l, dir) = (s(&lib), s(pk.path()));
	let store = pk.path().join("slots.store"); // (a new store: empty slots, strisy alone)
	let st = s(&store);
	let order = ["--order", "va,modal,sine"];
	let dry = run(&[&["--virtual", l, "install-modules", dir, "--dry-run"][..], &order].concat()).unwrap();
	assert!(dry.contains("to install, in this order: va, modal, sine"), "{dry}");
	// nothing written without --yes
	let r = run(&[&["--virtual", l, "--store", st, "install-modules", dir][..], &order].concat()).unwrap_err();
	assert!(r.starts_with("REFUSED: nothing written: run again with --yes"), "{r}");
	assert!(run(&["--virtual", l, "--store", st, "slots"]).unwrap().contains("slot  0: empty"));
	let r = run(&[&["--virtual", l, "--store", st, "install-modules", dir, "--yes"][..], &order].concat()).unwrap();
	assert!(r.contains("installed 3: va, modal, sine") && r.contains("verified after a reboot"), "{r}");
	assert!(r.contains("slot  0: va ") && r.contains("crc checked on the way, slot read back ok"), "{r}");
	let r = run(&[&["--virtual", l, "--store", st, "install-modules", dir, "--verify"][..], &order].concat()).unwrap();
	assert!(r.contains("verified: 3 engines installed, loaded and in the voice list"), "{r}");
	// again: each into the slot it has
	let r = run(&[&["--virtual", l, "--store", st, "install-modules", dir, "--yes"][..], &order].concat()).unwrap();
	assert!(r.contains("slot  0: va ") && r.contains("slot  2: sine ") && r.contains("installed 3"), "{r}");
	let slots = run(&["--virtual", l, "--store", st, "slots"]).unwrap();
	assert!(slots.contains("slot  3: empty"), "{slots}");
	// the board's own image is refused for the virtual board: no image for this computer
	let mut board_only =
		modules::InstallOptions { dir: pk.path().into(), order: Some(vec!["va".into()]), dry_run: true, ..Default::default() };
	board_only.tag = modules::BOARD_TAG.into();
	let r = modules::install_modules(&board_only, &mut || Err(striso::link::not_found()), &mut Vec::new()).unwrap_err();
	assert!(matches!(r, striso::Error::Refused(_)) && r.to_string().contains("no image for this board"), "{r}");
	// a module that faulted when it ran: flagged, and verify names it
	let mut link = VirtualLink::new(&lib, Some(&store)).unwrap();
	link.board().test_hook(8, 1); // SV_TEST_MODULE_FAULT: slot 1 marked faulted
	link.reboot().unwrap();
	let mut out = Vec::new();
	modules::show_slots(&mut link, &mut out).unwrap();
	let out = String::from_utf8(out).unwrap();
	assert!(out.contains("slot  1: modal ") && out.contains("disabled faulted") && out.contains("!! its module faulted"), "{out}");
	drop(link);
	let r = run(&[&["--virtual", l, "--store", st, "install-modules", dir, "--verify"][..], &order].concat()).unwrap_err();
	assert!(r.starts_with("VERIFY FAILED") && r.contains("modal: slot 1 is modal") && r.contains("faulted when it ran"), "{r}");
	// its install replaces it
	let r = run(&["--virtual", l, "--store", st, "install-modules", dir, "--order", "modal", "--yes"]).unwrap();
	assert!(r.contains("slot  1: modal") && r.contains("verified after a reboot"), "{r}");
	run(&[&["--virtual", l, "--store", st, "install-modules", dir, "--verify"][..], &order].concat()).unwrap();
}

#[test]
fn save_touch_goes_through_the_drive_and_is_read_back() {
	let Some((lib, tmp, store)) = board() else { return };
	let folders = flash::Folders { backups: tmp.path().join("backup"), releases: tmp.path().join("firmware") };
	let mut link = VirtualLink::new(&lib, Some(&store)).unwrap();
	let (_, touch) = striso::board::params(&mut link, Target::Touch);
	let p = &touch[1];
	let want = p.min + (p.max - p.min) * 0.3;
	striso::board::set_param(&mut link, Target::Touch, &p.name, &want.to_string()).unwrap();
	let mut out = Vec::new();
	flash::save_touch(&mut link, &folders, &mut out).unwrap();
	let out = String::from_utf8(out).unwrap();
	assert!(out.contains("blocks from the board") && out.contains("saved and verified after reboot"), "{out}");
	let backups: Vec<_> = std::fs::read_dir(&folders.backups).unwrap().flatten().collect();
	assert_eq!(backups.len(), 1, "the old config backed up");
	let (_, after) = striso::board::params(&mut link, Target::Touch);
	assert!((after[1].value - want).abs() < 2e-3 * want.abs().max(1.0), "{} after the reboot: {}", p.name, after[1].value);
}

/// A firmware UF2 for the virtual board: app blocks carrying `version`.
fn image(version: &str) -> Vec<u8> {
	let mut d = Vec::new();
	for n in 0..4u32 {
		let mut payload = vec![0u8; 256];
		if n == 1 {
			let t = format!("Firmware version: striso_control_{version}\r\n");
			payload[..t.len()].copy_from_slice(t.as_bytes());
		}
		for w in [proto_uf2::MAGIC0, proto_uf2::MAGIC1, proto_uf2::FLAG_FAMILY, uf2::APP_START + 256 * n, 256, n, 4, proto_uf2::FAMILY] {
			d.extend_from_slice(&w.to_le_bytes());
		}
		d.extend_from_slice(&payload);
		d.resize(d.len() + 476 - 256, 0);
		d.extend_from_slice(&proto_uf2::MAGIC_END.to_le_bytes());
	}
	d
}

#[test]
fn a_flash_and_its_health_check() {
	let Some((lib, tmp, store)) = board() else { return };
	let folders = flash::Folders { backups: tmp.path().join("backup"), releases: tmp.path().join("firmware") };
	let mut link = VirtualLink::new(&lib, Some(&store)).unwrap();
	let fw = striso::board::version(&mut link).unwrap();
	let f = tmp.path().join("fw.uf2");
	std::fs::write(&f, image(&fw)).unwrap();
	assert!(run(&["check-uf2", s(&f), "--version", &fw]).unwrap().contains("4 blocks, all in the app region"));
	let mut out = Vec::new();
	flash::flash(&mut link, &f, false, &folders, &mut out).unwrap();
	let out = String::from_utf8(out).unwrap();
	assert!(out.contains(&format!("running: {fw}")), "{out}");
	assert!(link.present().unwrap() && link.drive().unwrap().is_none(), "back from the bootloader");
	// another version than the board then runs: the recovery
	std::fs::write(&f, image("2001-01-01_v0.0.1-0-g0000000")).unwrap();
	let e = flash::flash(&mut link, &f, false, &folders, &mut Vec::new()).unwrap_err();
	assert!(
		matches!(e, striso::Error::Stopped(_))
			&& e.to_string().contains("VERSION MISMATCH: expected 2001-01-01_v0.0.1-0-g0000000")
			&& e.to_string().contains("hold the square button"),
		"{e}"
	);
	// a block outside the app region: refused before anything happens
	let mut bad = image(&fw);
	bad[12..16].copy_from_slice(&uf2::PRESETS_START.to_le_bytes());
	std::fs::write(&f, &bad).unwrap();
	let e = flash::flash(&mut link, &f, false, &folders, &mut Vec::new()).unwrap_err();
	assert!(matches!(e, striso::Error::Refused(_)) && e.to_string().starts_with("REFUSED: block 0 writes 0x08100000"), "{e}");
	assert!(link.present().unwrap(), "never in the bootloader");
}

#[test]
fn the_command_exits_as_it_says() {
	let exe = env!("CARGO_BIN_EXE_striso");
	let o = Command::new(exe).output().unwrap();
	assert_eq!(o.status.code(), Some(2));
	assert!(String::from_utf8_lossy(&o.stderr).contains("Usage: striso"));
	let tmp = tempfile::Builder::new().prefix("striso_cli_exe_").tempdir().unwrap();
	let f = tmp.path().join("x.uf2");
	std::fs::write(&f, b"not a uf2").unwrap();
	let o = Command::new(exe).args(["check-uf2", s(&f)]).output().unwrap();
	assert_eq!(o.status.code(), Some(1));
	assert!(String::from_utf8_lossy(&o.stderr).starts_with("REFUSED: not a UF2 file"));
	let Some(lib) = lib() else { return };
	let o = Command::new(exe).args(["--virtual", s(&lib), "cmd", "V"]).output().unwrap();
	assert!(o.status.success() && String::from_utf8_lossy(&o.stdout).contains("_v"), "{o:?}");
}
