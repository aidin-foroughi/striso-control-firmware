//! UF2 files: the firmware image the tool flashes (it must stay inside the app region, bank 1),
//! the version it carries, a backup's parts, and the board-built config (Stcc) save-touch copies.
use std::sync::LazyLock;

use regex::bytes::Regex;
pub use striso_proto::save_touch::{CONFIG_END, CONFIG_START};

use crate::error::{Error, Result};

pub const MAGIC0: u32 = 0x0A32_4655;
pub const MAGIC1: u32 = 0x9E5D_5157;
pub const MAGIC_END: u32 = 0x0AB1_6F30;
pub const FAMILY: u32 = 0xA21E_1295;
/// The flags' "family id present" bit.
pub const FLAG_FAMILY: u32 = 0x2000;
/// The flags' "not main flash" bit (a block the bootloader skips).
pub const FLAG_NOT_MAIN_FLASH: u32 = 0x0001;
/// A block's payload room.
pub const MAX_PAYLOAD: u32 = 476;

/// The application: bank 1 from the app's start (ld/STM32H743xI_uf2.ld); below it the bootloader
/// and the config, above it bank 2 (the preset store, the module slots, the devspec).
pub const APP_START: u32 = 0x0804_0000;
pub const APP_END: u32 = 0x0810_0000;
/// Bank 2's sound preset store.
pub const PRESETS_START: u32 = 0x0810_0000;
pub const PRESETS_END: u32 = 0x0814_0000;
/// The settings sector (bank 2's last: the devspec, serial and calibration).
pub const SETTINGS_START: u32 = 0x081E_0000;
pub const FLASH_END: u32 = 0x0820_0000;

fn u32_at(d: &[u8], o: usize) -> u32 {
	u32::from_le_bytes([d[o], d[o + 1], d[o + 2], d[o + 3]])
}

/// One block's header: (magic0, magic1, flags, address, size, number, count, family).
fn header(d: &[u8], i: usize) -> [u32; 8] {
	let o = i * 512;
	std::array::from_fn(|k| u32_at(d, o + 4 * k))
}

/// Every block of a UF2 whole, as the bootloader takes them: the magics at both ends, the Striso
/// family (its flag set), main flash, its number and the file's count (a file cut short or put
/// together from two is refused), a payload that fits (of `size` bytes when given), and inside
/// `lo..hi`. `what` names the file in the refusals ("" or "config ").
fn check_blocks(data: &[u8], what: &str, lo: u32, hi: u32, size: Option<u32>) -> std::result::Result<(), String> {
	if data.is_empty() || !data.len().is_multiple_of(512) {
		return Err(format!("not a {what}UF2 file (its size is not a whole number of 512-byte blocks)"));
	}
	let total = (data.len() / 512) as u32;
	for i in 0..total {
		let [m0, m1, flags, addr, len, n, count, family] = header(data, i as usize);
		let end = u32_at(data, i as usize * 512 + 508);
		if (m0, m1, end) != (MAGIC0, MAGIC1, MAGIC_END) || flags & FLAG_FAMILY == 0 || family != FAMILY {
			return Err(format!("{what}block {i} is not a Striso UF2 block"));
		}
		if flags & FLAG_NOT_MAIN_FLASH != 0 || len > MAX_PAYLOAD || size.is_some_and(|s| len != s) {
			return Err(format!("{what}block {i} is not a main-flash block of the size it should be"));
		}
		if n != i || count != total {
			return Err(format!("{what}block {i} is out of order (block {n} of {count}, in a file of {total})"));
		}
		if !(lo <= addr && u64::from(addr) + u64::from(len) <= u64::from(hi)) {
			return Err(format!("{what}block {i} writes 0x{addr:08X}, outside 0x{lo:08X}-0x{hi:08X}"));
		}
	}
	Ok(())
}

/// Refuses anything that is not a whole Striso app image confined to the app region (the
/// bootloader, the config, bank 2: the preset store, the module slots and the devspec are never
/// written).
pub fn check_uf2(data: &[u8]) -> Result<()> {
	check_blocks(data, "", APP_START, APP_END, None).map_err(|e| {
		Error::Refused(if e.contains("outside") { e + " (the app region: bootloader/settings/preset store protection)" } else { e })
	})
}

/// The firmware version a UF2 carries (`striso_control_<...>_v<...>`, what the board reports).
pub fn uf2_version(data: &[u8]) -> Option<String> {
	static RE: LazyLock<Regex> = LazyLock::new(|| Regex::new(r"striso_control_([\x21-\x7e]+_v[\x21-\x7e]+)").expect("a regex"));
	let payload: Vec<u8> = (0..data.len() / 512).flat_map(|i| data[i * 512 + 32..i * 512 + 288].iter().copied()).collect();
	RE.captures(&payload).map(|c| String::from_utf8_lossy(&c[1]).into_owned())
}

/// The flash `lo..hi` as the UF2's blocks hold it; None when a byte of it is in no block.
pub fn flash_range(data: &[u8], lo: u32, hi: u32) -> Option<Vec<u8>> {
	let mut out = vec![0u8; (hi - lo) as usize];
	let mut have = vec![false; out.len()];
	for i in 0..data.len() / 512 {
		let [_, _, _, addr, size, ..] = header(data, i);
		for k in 0..size.min(MAX_PAYLOAD) {
			let a = addr.wrapping_add(k);
			if (lo..hi).contains(&a) {
				out[(a - lo) as usize] = data[i * 512 + 32 + k as usize];
				have[(a - lo) as usize] = true;
			}
		}
	}
	have.iter().all(|&h| h).then_some(out)
}

/// The blocks with `lo <= address < hi` that are not erased flash, renumbered into a UF2 of their
/// own (a backup's parts, each restorable by itself).
pub fn uf2_extract(data: &[u8], lo: u32, hi: u32) -> Vec<u8> {
	let keep: Vec<&[u8]> = (0..data.len() / 512)
		.map(|i| &data[i * 512..(i + 1) * 512])
		.filter(|b| {
			let (addr, size) = (u32_at(b, 12), u32_at(b, 16) as usize);
			lo <= addr && addr < hi && b[32..(32 + size).min(512)].iter().any(|&x| x != 0xFF)
		})
		.collect();
	let n = keep.len() as u32;
	let mut out = Vec::with_capacity(keep.len() * 512);
	for (k, b) in keep.iter().enumerate() {
		out.extend_from_slice(&b[..20]);
		out.extend_from_slice(&(k as u32).to_le_bytes());
		out.extend_from_slice(&n.to_le_bytes());
		out.extend_from_slice(&b[28..]);
	}
	out
}

/// Refuses a config UF2 that is not whole Striso-family blocks of 256 bytes, in order, each inside
/// the config sector (the board builds it, Stcc; this is the copier's own check before the drive).
pub fn check_config_uf2(data: &[u8]) -> Result<()> {
	check_blocks(data, "config ", CONFIG_START, CONFIG_END, Some(256)).map_err(Error::Refused)
}

/// The config UF2 of a Stcc reply (`c uf2 <bytes>`, hex lines, `c end`), checked.
pub fn config_uf2_from_reply(reply: &str) -> Result<Vec<u8>> {
	const STCC: &str = "Stcc (the board-built config)";
	let lines: Vec<&str> = reply.lines().map(str::trim).filter(|l| !l.is_empty()).collect();
	if lines.is_empty() {
		return Err(Error::no_reply(format!("{STCC}: a firmware before it has none, flash a newer one")));
	}
	if let Some(why) = lines[0].strip_prefix("c err") {
		return Err(Error::board_refused(STCC, why.trim_start_matches(':').trim()));
	}
	// (striso-proto's reading and its check, as Striso Live's Save to Striso; then the copier's
	// stricter check. Its error is text: its check's refusals are the ones that say so)
	let data = striso_proto::save_touch::parse_config_reply(&lines).map_err(|e| match e.message.strip_prefix("REFUSED: ") {
		Some(why) => Error::Refused(format!("config {why}")),
		None => Error::malformed(STCC, e.message),
	})?;
	check_config_uf2(&data)?;
	Ok(data)
}

#[cfg(test)]
pub mod tests {
	use super::*;

	/// A UF2 block at `addr` with `payload` (number `n` of `total`).
	pub fn block(addr: u32, payload: &[u8], n: u32, total: u32, family: u32) -> Vec<u8> {
		let mut b = Vec::with_capacity(512);
		for w in [MAGIC0, MAGIC1, FLAG_FAMILY, addr, payload.len() as u32, n, total, family] {
			b.extend_from_slice(&w.to_le_bytes());
		}
		b.extend_from_slice(payload);
		b.resize(508, 0);
		b.extend_from_slice(&MAGIC_END.to_le_bytes());
		b
	}

	fn app(addr: u32, payload: &[u8]) -> Vec<u8> {
		block(addr, payload, 0, 1, FAMILY)
	}

	fn config_reply(blocks: &[Vec<u8>], count: Option<usize>) -> String {
		let data: Vec<u8> = blocks.concat();
		let mut s = format!("c uf2 {}\r\n", count.unwrap_or(data.len()));
		for c in data.chunks(64) {
			s += &c.iter().map(|b| format!("{b:02x}")).collect::<String>();
			s += "\r\n";
		}
		s + "c end\r\n"
	}

	fn refused(r: Result<impl Sized>) -> bool {
		matches!(r, Err(Error::Refused(_)))
	}

	fn damaged(r: Result<impl Sized>) -> bool {
		matches!(r, Err(Error::Board { error: striso_proto::client::ClientError::Malformed(_), .. }))
	}

	fn body() -> Vec<u8> {
		let mut b = b"MConfig v1.0    iGpreset1       MCfgEnd         ".to_vec();
		b.resize(256, 0xFF);
		b
	}

	#[test]
	fn the_board_built_config_is_copied_as_it_is_and_nothing_else() {
		let good = vec![block(CONFIG_START, &body(), 0, 1, FAMILY)];
		assert_eq!(config_uf2_from_reply(&config_reply(&good, None)).unwrap(), good[0]);
		assert!(
			refused(config_uf2_from_reply(&config_reply(&[block(APP_START, &body(), 0, 1, FAMILY)], None))),
			"outside the config sector"
		);
		assert!(refused(config_uf2_from_reply(&config_reply(&[block(CONFIG_START, &body(), 0, 1, 0x1234_5678)], None))), "another family");
		assert!(damaged(config_uf2_from_reply(&config_reply(&good, Some(1024)))), "a size that isn't its count");
		assert!(refused(config_uf2_from_reply(&config_reply(&[block(CONFIG_START, &body(), 1, 1, FAMILY)], None))), "out of order");
		let mut no_flag = good[0].clone();
		no_flag[8] = 0;
		no_flag[9] = 0;
		assert!(refused(config_uf2_from_reply(&config_reply(&[no_flag], None))), "no family flag");
		let e = config_uf2_from_reply("c err too large: 9000 records\r\n").unwrap_err();
		assert!(
			matches!(&e, Error::Board { error: striso_proto::client::ClientError::Refused(why), .. } if why == "too large: 9000 records"),
			"{e}"
		);
		let e = config_uf2_from_reply("").unwrap_err();
		assert!(matches!(e, Error::Board { error: striso_proto::client::ClientError::TimedOut, .. }), "{e}");
		assert!(damaged(config_uf2_from_reply("c uf2 512\r\nzz\r\nc end\r\n")), "not hex");
		assert!(damaged(config_uf2_from_reply("c uf2 512\r\n")), "no end line");
	}

	#[test]
	fn the_config_sector_is_the_firmwares() {
		assert_eq!((CONFIG_START, CONFIG_END), (0x0802_0000, 0x0804_0000));
		// the firmware's schema (src/app/config_schema.hpp) says where it is
		let h = std::fs::read_to_string(concat!(env!("CARGO_MANIFEST_DIR"), "/../../src/app/config_schema.hpp")).unwrap();
		let at = |name: &str| {
			let l = h.lines().find(|l| l.contains(&format!("{name} = "))).unwrap();
			let v = l.split('=').nth(1).unwrap().trim().trim_end_matches(';').trim_start_matches("0x");
			u32::from_str_radix(v, 16).unwrap()
		};
		assert_eq!(at("kFlashAddress"), CONFIG_START);
		assert_eq!(at("kFlashAddress") + at("kFlashSize"), CONFIG_END);
	}

	#[test]
	fn a_flash_writes_the_app_region_only() {
		let a = app(APP_START, b"striso_control_2026-10-23_v2.2.4-69-gd9d7b7c_all\r\n");
		assert!(check_uf2(&a).is_ok(), "an app block");
		assert!(refused(check_uf2(&app(0x0800_0000, b"x"))), "the bootloader");
		assert!(refused(check_uf2(&app(SETTINGS_START, b"x"))), "the settings sector");
		assert!(refused(check_uf2(&app(PRESETS_START, b"x"))), "the preset store (bank 2)");
		assert!(refused(check_uf2(&app(0x0818_0000, b"x"))), "the module slots (bank 2)");
		assert!(refused(check_uf2(&app(APP_END - 128, &[b'x'; 256]))), "across the end of bank 1");
		assert!(refused(check_uf2(&app(0xFFFF_FF00, &[b'x'; 256]))), "an address that wraps");
		assert!(refused(check_uf2(&block(APP_START, b"x", 0, 1, 0x1234_5678))), "another family");
		assert!(refused(check_uf2(&a[..100])), "a truncated file");
		let two = [block(APP_START, b"x", 0, 2, FAMILY), block(APP_START + 256, b"y", 1, 2, FAMILY)].concat();
		assert!(check_uf2(&two).is_ok(), "two blocks");
		assert!(refused(check_uf2(&two[..512])), "cut at a block's end: one block of two");
		assert!(refused(check_uf2(&[two[512..].to_vec(), two[..512].to_vec()].concat())), "out of order");
		let mut end = a.clone();
		end[508] ^= 1;
		assert!(refused(check_uf2(&end)), "a bad end magic");
		let mut not_main = a.clone();
		not_main[8] |= 1;
		assert!(refused(check_uf2(&not_main)), "not main flash");
		let mut long = a.clone();
		long[16..20].copy_from_slice(&477u32.to_le_bytes());
		assert!(refused(check_uf2(&long)), "a payload past the block's room");
		assert!(refused(check_uf2(&[])), "an empty file");
		let mut bad = a.clone();
		bad[0] ^= 1;
		assert!(refused(check_uf2(&bad)), "a bad magic");
		assert_eq!(uf2_version(&a).as_deref(), Some("2026-10-23_v2.2.4-69-gd9d7b7c_all"));
		assert_eq!(uf2_version(&app(APP_START, b"nothing here")), None);
	}

	#[test]
	fn a_backups_parts_are_its_blocks_renumbered() {
		let mut erased = vec![0xFF; 256];
		erased[0] = 0xFF;
		let all: Vec<u8> = [
			block(CONFIG_START, &[1; 256], 0, 5, FAMILY),
			block(APP_START, &[2; 256], 1, 5, FAMILY),
			block(APP_START + 256, &erased, 2, 5, FAMILY),
			block(PRESETS_START, &[3; 256], 3, 5, FAMILY),
			block(SETTINGS_START, &[4; 256], 4, 5, FAMILY),
		]
		.concat();
		let app_only = uf2_extract(&all, APP_START, APP_END);
		assert_eq!(app_only.len(), 512, "the erased block is left out");
		assert_eq!(header(&app_only, 0)[3..7], [APP_START, 256, 0, 1]);
		assert!(check_uf2(&app_only).is_ok());
		let presets = uf2_extract(&all, PRESETS_START, PRESETS_END);
		assert_eq!(header(&presets, 0)[3..7], [PRESETS_START, 256, 0, 1]);
		assert_eq!(uf2_extract(&all, SETTINGS_START, FLASH_END)[32], 4);
	}
}
