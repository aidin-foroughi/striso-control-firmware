//! descriptors: the USB descriptors as the board reports them, written to a file that
//! tools/usbaudio/check_descriptors.py --dump checks (as its --elf checks them as built): the
//! device and configuration descriptors, strings 1..5, the MS OS compat-ID descriptor, and the
//! UAC2 clock source's GET CUR / GET RANGE / validity (interface 3 belongs to the OS's audio
//! driver: some systems refuse them from a program, Windows always).
use std::num::NonZeroU8;
use std::path::Path;
use std::time::Duration;

use nusb::MaybeFuture;
use nusb::transfer::{ControlIn, ControlType, Recipient};
use striso_proto::protocol::Usb;
use striso_proto::{UsbError, UsbErrorCode};

use crate::error::{Error, Result};

const T: Duration = Duration::from_millis(1000);

fn hex(b: &[u8]) -> String {
	b.iter().map(|x| format!("{x:02x}")).collect()
}

/// A USB failure of `what`, for `map_err`.
fn usb(what: &'static str) -> impl Fn(nusb::Error) -> Error {
	move |e| Error::Link(UsbError::new(UsbErrorCode::Io, format!("{what}: {e}")))
}

/// Reads the board's descriptors and writes them as JSON to `out_path`.
pub fn dump(out_path: &Path, out: &mut dyn std::io::Write) -> Result<()> {
	let info = nusb::list_devices()
		.wait()
		.map_err(usb("the USB devices"))?
		.find(|d| d.vendor_id() == Usb::VENDOR_ID && d.product_id() == Usb::PRODUCT_ID)
		.ok_or_else(crate::link::not_found)?;
	let dev = info.open().wait().map_err(usb("open"))?;
	let device = dev.get_descriptor(1, 0, 0, T).wait().map_err(|e| Error::no_reply(format!("the device descriptor ({e})")))?;
	let head = dev.get_descriptor(2, 0, 0, T).wait().map_err(|e| Error::no_reply(format!("the configuration descriptor ({e})")))?;
	let total = if head.len() >= 4 { usize::from(u16::from_le_bytes([head[2], head[3]])) } else { 0 };
	let config = if head.len() >= total { head[..total].to_vec() } else { head };
	let mut strings = serde_json::Map::new();
	for i in 1..=5u8 {
		let s = dev.get_string_descriptor(NonZeroU8::new(i).expect("non-zero"), 0x0409, T).wait().unwrap_or_else(|e| format!("<{e}>"));
		strings.insert(i.to_string(), s.into());
	}
	// the vendor request and the clock's: through interface 2 (WinUSB's handle on Windows)
	let iface = dev.claim_interface(Usb::IFACE).wait().map_err(|e| {
		Error::Link(UsbError::new(UsbErrorCode::Busy, format!("{e} on claim (close Striso Live and any other program using the board)")))
	})?;
	let ask = |control_type, recipient, request, value, index, length| {
		iface.control_in(ControlIn { control_type, recipient, request, value, index, length }, T).wait()
	};
	let compat = ask(ControlType::Vendor, Recipient::Device, 0x14, 0, 4, 64).ok();
	let mut clock = serde_json::Map::new();
	for (k, req, cs, n) in [("cur", 0x01u8, 0x01u16, 4u16), ("range", 0x02, 0x01, 14), ("valid", 0x01, 0x02, 1)] {
		match ask(ControlType::Class, Recipient::Interface, req, cs << 8, (3 << 8) | 3, n) {
			Ok(d) => {
				clock.insert(k.into(), hex(&d).into());
			}
			Err(e) => {
				clock.insert(k.into(), serde_json::Value::Null);
				clock.entry("error").or_insert_with(|| e.to_string().into());
			}
		}
	}
	let j = serde_json::json!({
		"device": hex(&device),
		"config": hex(&config),
		"strings": strings,
		"compat": compat.map(|c| hex(&c)),
		"clock": clock,
	});
	std::fs::write(out_path, serde_json::to_string_pretty(&j).unwrap_or_default()).map_err(Error::file(out_path))?;
	let _ = writeln!(
		out,
		"descriptors -> {} (check: python3 tools/usbaudio/check_descriptors.py --dump {})",
		out_path.display(),
		out_path.display()
	);
	Ok(())
}
