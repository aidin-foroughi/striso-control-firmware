//! The bootloader's update drive: into it, a backup of the board (CURRENT.UF2, all 2 MB, and its
//! parts), a guarded flash with the health check after it, and save-touch (the board-built config
//! copied to the drive). Only a drive whose INFO_UF2.TXT names the Striso is used.
use std::io::Write as _;
use std::path::{Path, PathBuf};
use std::time::{Duration, SystemTime};

use striso_proto::Target;

use crate::board::{self, SHORT};
use crate::error::{Error, Result};
use crate::link::{Link, wait_for};
use crate::uf2::{self, APP_END, APP_START, FLASH_END, PRESETS_END, PRESETS_START, SETTINGS_START};

/// Where backups and the official releases are (outside the repository: next to the firmware
/// checkout by default).
pub struct Folders {
	pub backups: PathBuf,
	pub releases: PathBuf,
}

impl Folders {
	/// STRISO_BACKUP_DIR, STRISO_RELEASES_DIR, else `<checkout>/../backup` and `<checkout>/../firmware`.
	pub fn from_env() -> Self {
		let env = |var: &str| std::env::var(var).ok().filter(|v| !v.is_empty()).map(PathBuf::from);
		let beside = beside_checkout(Path::new(env!("CARGO_MANIFEST_DIR")));
		Self {
			backups: env("STRISO_BACKUP_DIR").unwrap_or_else(|| beside.join("backup")),
			releases: env("STRISO_RELEASES_DIR").unwrap_or_else(|| beside.join("firmware")),
		}
	}
}

/// The folder the checkout is in, from the tool's own folder (`<checkout>/tools/striso`): taken
/// apart by its components, not canonicalized (on Windows that gives `\\?\D:\...`, which a
/// path joined to it, or a shell, doesn't take).
fn beside_checkout(manifest: &Path) -> PathBuf {
	manifest.ancestors().nth(3).map_or_else(|| PathBuf::from(".."), Path::to_path_buf)
}

/// What to do when a flash went wrong: the bootloader is never written, so the board can always be
/// recovered.
pub fn recovery(releases: &Path, msg: &str) -> String {
	let bar = "!".repeat(72);
	format!(
		"\n{bar}\n!! {msg}\n!! The bootloader is untouched, so the board can always be recovered:\n!!   unplug, hold the square button, plug in, then run\n!!   striso flash {}\n{bar}",
		releases.join("<official release>.uf2").display()
	)
}

/// The board into its bootloader (StcB) unless its drive is there already; the drive.
pub fn enter_bootloader(link: &mut dyn Link) -> Result<PathBuf> {
	if let Some(d) = link.drive()? {
		return Ok(d);
	}
	link.connect()?;
	link.command(b"B", SHORT); // (the board resets before it replies)
	link.disconnect();
	wait_for(link, Duration::from_secs(30), "UF2 bootloader drive", |l| l.drive().ok().flatten())
}

/// The local time as `yyyy-mm-dd_HHMMSS` (UTC where the OS gives no zone).
pub fn stamp() -> String {
	let c = striso_proto::civil::Civil::from_system_time(SystemTime::now());
	format!("{:04}-{:02}-{:02}_{:02}{:02}{:02}", c.year, c.month, c.day, c.hour, c.minute, c.second)
}

/// Copies the drive (CURRENT.UF2: the whole flash, the devspec included; CONFIG.UF2, the info files)
/// to `<backups>/<time>_<firmware>`, checks the copy, and writes its restorable parts:
/// RESTORE_app_only.uf2, RESTORE_presets.uf2, RESTORE_settings_sector.uf2.
pub fn backup(drive: &Path, backups: &Path, out: &mut dyn std::io::Write) -> Result<PathBuf> {
	let info = drive.join("INFO_FW.TXT");
	let fw_text = std::fs::read(&info).map_err(Error::file(&info))?;
	let fw_text = crate::link::latin1(&fw_text);
	let fw = fw_text.rsplit(':').next().unwrap_or("").trim().to_string();
	let dest = backups.join(format!("{}_{}", stamp(), sanitize(&fw)));
	std::fs::create_dir_all(&dest).map_err(Error::file(&dest))?;
	for e in std::fs::read_dir(drive).map_err(Error::file(drive))? {
		let e = e.map_err(Error::file(drive))?;
		if e.path().is_file() {
			let to = dest.join(e.file_name());
			std::fs::copy(e.path(), &to).map_err(Error::file(&to))?;
		}
	}
	let current = std::fs::read(dest.join("CURRENT.UF2")).map_err(Error::file(&dest.join("CURRENT.UF2")))?;
	if current != std::fs::read(drive.join("CURRENT.UF2")).map_err(Error::file(&drive.join("CURRENT.UF2")))? {
		return Err(Error::Failed(format!(
			"backup verification failed: {} is not the drive's CURRENT.UF2",
			dest.join("CURRENT.UF2").display()
		)));
	}
	for (name, lo, hi) in [
		("RESTORE_app_only.uf2", APP_START, APP_END),
		("RESTORE_presets.uf2", PRESETS_START, PRESETS_END),
		("RESTORE_settings_sector.uf2", SETTINGS_START, FLASH_END),
	] {
		std::fs::write(dest.join(name), uf2::uf2_extract(&current, lo, hi)).map_err(Error::file(&dest.join(name)))?;
	}
	let _ = writeln!(out, "backed up {fw} -> {}", dest.display());
	Ok(dest)
}

/// A folder name's part from the board's words (nothing a path would read as a separator).
fn sanitize(s: &str) -> String {
	s.chars().map(|c| if c.is_ascii_alphanumeric() || "._-".contains(c) { c } else { '_' }).collect()
}

/// Writes `data` as `name` on the drive. The bootloader can reboot (dropping the drive) as soon as
/// the last block lands, so the sync may fail: the checks after the reboot tell.
fn write_to_drive(drive: &Path, name: &str, data: &[u8]) -> Result<()> {
	let p = drive.join(name);
	let mut f = std::fs::File::create(&p).map_err(Error::file(&p))?;
	f.write_all(data).map_err(Error::file(&p))?;
	let _ = f.flush();
	let _ = f.sync_all();
	Ok(())
}

/// Waits for the board to leave its bootloader and come back on USB.
fn wait_reboot(link: &mut dyn Link) -> Result<()> {
	link.disconnect();
	wait_for(link, Duration::from_secs(60), "board to reboot", |l| (l.drive().ok().flatten().is_none() && l.present()).then_some(()))
}

/// flash: checks the image, backs the board up, writes the image to the drive, waits for the
/// reboot, then the health check: the console answers (it runs in the lowest priority thread: a
/// reply means the firmware isn't starved), the version is the image's, the synth's load and the
/// synth thread's stack.
pub fn flash(link: &mut dyn Link, path: &Path, do_backup: bool, folders: &Folders, out: &mut dyn std::io::Write) -> Result<()> {
	let data = std::fs::read(path).map_err(Error::file(path))?;
	uf2::check_uf2(&data)?;
	let expected = uf2::uf2_version(&data);
	let drive = enter_bootloader(link)?;
	if do_backup {
		backup(&drive, &folders.backups, out)?;
	}
	let name = path.file_name().map_or("FIRMWARE.UF2".into(), |n| n.to_string_lossy().into_owned());
	let _ = writeln!(out, "flashing {name} ({})", expected.as_deref().unwrap_or("no version in it"));
	let fail = |msg: &str| Error::Stopped(recovery(&folders.releases, msg));
	write_to_drive(&drive, &name, &data).map_err(|e| fail(&format!("THE IMAGE WASN'T WRITTEN TO THE DRIVE: {e}")))?;
	wait_reboot(link).map_err(|_| fail("THE FLASHED FIRMWARE NEVER CAME UP ON USB (60 s): it may fault before its USB starts."))?;
	// the console's reply: within 15 s of the board's return
	let t0 = link.clock();
	let mut got = None;
	while got.is_none() && link.clock() - t0 < Duration::from_secs(15) {
		got = board::version(link).ok();
		if got.is_none() {
			link.disconnect();
			link.sleep(Duration::from_millis(200));
		}
	}
	let Some(got) = got else {
		// (a console another program holds, Striso Live's, answers nothing either: the reason says)
		let why = link.connect().err().map_or(String::new(), |e| format!(" ({e})"));
		return Err(fail(&format!("FLASHED FIRMWARE IS NOT RESPONDING on the USB console{why}.")));
	};
	let _ = writeln!(out, "running: {got}");
	if let Some(e) = &expected
		&& got != *e
	{
		return Err(fail(&format!("VERSION MISMATCH: expected {e}, board reports {got}")));
	}
	health(link, out).map_err(|e| fail(&e.to_string()))?;
	Ok(())
}

/// The health check after a flash: the synth's load (under 90% at its peak) and the synth thread's
/// stack (256 bytes or more never used), each read and printed; Err: what failed, or what couldn't
/// be read.
fn health(link: &mut dyn Link, out: &mut dyn std::io::Write) -> Result<()> {
	let l = board::load(link, 1.0).map_err(|e| Error::Failed(format!("NO LOAD READING from the board ({e}).")))?;
	let _ = writeln!(out, "{}", board::load_line(&l));
	if l.peak_pct() > 90.0 {
		return Err(Error::Failed("SYNTH IS OVERLOADED (>90% CPU): audio will glitch, flash a lighter build.".into()));
	}
	// the stack check: ChibiOS fills stacks with 0x55, the 'unused' column counts untouched bytes
	let threads = link.command(b"I", SHORT);
	let synth = threads.lines().map(|l| l.split_whitespace().collect::<Vec<_>>()).find(|c| c.len() >= 8 && c[c.len() - 1] == "SYNTH");
	let Some(unused) = synth.and_then(|c| c[3].parse::<i64>().ok()) else {
		return Err(Error::Failed(format!("NO SYNTH THREAD in the board's thread list (StcI: {:?}).", threads.trim())));
	};
	let _ = writeln!(out, "synth thread stack: {unused} bytes never used");
	if unused < 256 {
		return Err(Error::Failed(format!("SYNTH THREAD STACK NEARLY FULL ({unused} bytes left): flash the official release.")));
	}
	Ok(())
}

/// save-touch: the board's live touch settings (Target::Touch), per-key factors (Target::Keys) and voice
/// keys saved to its user settings. The board builds the config UF2 itself (Stcc: its page with
/// what plays now); this checks it, copies it to the drive after a backup of the old one, and checks
/// the values the board loaded after the reboot.
pub fn save_touch(link: &mut dyn Link, folders: &Folders, out: &mut dyn std::io::Write) -> Result<()> {
	let (_, touch) = board::params(link, Target::Touch);
	let (_, keys) = board::params(link, Target::Keys);
	if touch.len() != 5 || keys.len() != 61 {
		return Err(Error::Refused("this firmware has no live touch/key settings".into()));
	}
	let data = uf2::config_uf2_from_reply(&link.command(b"c", Duration::from_secs(1)))?;
	let drive = enter_bootloader(link)?;
	let current = std::fs::read(drive.join("CONFIG.UF2")).map_err(Error::file(&drive.join("CONFIG.UF2")))?;
	std::fs::create_dir_all(&folders.backups).map_err(Error::file(&folders.backups))?;
	let bk = folders.backups.join(format!("config_{}.uf2", stamp()));
	std::fs::write(&bk, &current).map_err(Error::file(&bk))?;
	let _ = writeln!(
		out,
		"config: {} blocks from the board (the previous config backed up to {})",
		data.len() / 512,
		bk.file_name().unwrap_or_default().to_string_lossy()
	);
	write_to_drive(&drive, "NEWCFG.UF2", &data)?;
	wait_reboot(link)?;
	wait_for(link, Duration::from_secs(15), "version reply", |l| {
		let v = board::version(l).ok();
		if v.is_none() {
			l.disconnect();
		}
		v
	})?;
	// the values the board loaded at boot are what was saved
	let (_, touch2) = board::params(link, Target::Touch);
	let (_, keys2) = board::params(link, Target::Keys);
	let before = touch.iter().chain(&keys);
	let after = touch2.iter().chain(&keys2);
	let bad: Vec<String> = before
		.zip(after)
		.filter(|(a, b)| (a.value - b.value).abs() > 2e-3 * a.value.abs().max(1.0))
		.take(8)
		.map(|(a, b)| format!("{} {} -> {}", a.name, a.value, b.value))
		.collect();
	if bad.is_empty() && touch2.len() + keys2.len() != touch.len() + keys.len() {
		return Err(Error::Failed("!! the board lists other settings after the reboot".into()));
	}
	if !bad.is_empty() {
		return Err(Error::Failed(format!("!! saved values differ after reboot: {bad:?}")));
	}
	let _ = writeln!(out, "touch and key settings saved and verified after reboot");
	Ok(())
}

#[cfg(test)]
mod tests {
	use super::*;
	use crate::uf2::tests::block;
	use crate::uf2::{CONFIG_START, FAMILY};

	#[test]
	fn a_backup_is_the_drive_and_its_parts() {
		let tmp = tempfile::Builder::new().prefix("striso_cli_backup_").tempdir().unwrap();
		let drive = tmp.path().join("drive");
		std::fs::create_dir_all(&drive).unwrap();
		let current: Vec<u8> = [
			block(CONFIG_START, &[1; 256], 0, 4, FAMILY),
			block(APP_START, &[2; 256], 1, 4, FAMILY),
			block(PRESETS_START, &[3; 256], 2, 4, FAMILY),
			block(SETTINGS_START, &[4; 256], 3, 4, FAMILY),
		]
		.concat();
		std::fs::write(drive.join("CURRENT.UF2"), &current).unwrap();
		std::fs::write(drive.join("INFO_FW.TXT"), "Firmware version: striso_control_2026-12-19_v2.2.4-1-gabc/def\r\n").unwrap();
		let mut log = Vec::new();
		let dest = backup(&drive, &tmp.path().join("backups"), &mut log).unwrap();
		let name = dest.file_name().unwrap().to_string_lossy().into_owned();
		assert!(name.ends_with("_striso_control_2026-12-19_v2.2.4-1-gabc_def"), "{name}");
		assert_eq!(std::fs::read(dest.join("CURRENT.UF2")).unwrap(), current);
		assert!(std::fs::read(dest.join("INFO_FW.TXT")).is_ok());
		for (f, first) in [("RESTORE_app_only.uf2", 2u8), ("RESTORE_presets.uf2", 3), ("RESTORE_settings_sector.uf2", 4)] {
			let d = std::fs::read(dest.join(f)).unwrap();
			assert_eq!((d.len(), d[32]), (512, first), "{f}");
		}
		assert!(String::from_utf8(log).unwrap().starts_with("backed up striso_control_"));
		// no firmware info: no backup
		std::fs::remove_file(drive.join("INFO_FW.TXT")).unwrap();
		assert!(backup(&drive, &tmp.path().join("backups"), &mut Vec::new()).is_err());
	}

	#[test]
	fn the_recovery_names_the_releases() {
		let releases = Path::new("/x/firmware");
		let r = recovery(releases, "VERSION MISMATCH");
		let release = releases.join("<official release>.uf2");
		assert!(
			r.contains("!! VERSION MISMATCH")
				&& r.contains("hold the square button")
				&& r.contains(&format!("striso flash {}\n", release.display())),
			"{r}"
		);
	}

	#[test]
	fn the_default_folders_are_beside_the_checkout_as_written() {
		// (before: canonicalized, `\\?\D:\...` on Windows, which a path joined to it doesn't read)
		let manifest = Path::new("/work").join("fw").join("tools").join("striso");
		assert_eq!(beside_checkout(&manifest), Path::new("/work"));
		let f = Folders::from_env();
		assert!(!f.releases.to_string_lossy().starts_with(r"\\?\"), "{}", f.releases.display());
	}
}
