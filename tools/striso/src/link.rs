//! The board's console (interface 2, bulk 0x02 / 0x82), on USB (striso-usb, nusb) or on the
//! virtual board (striso-virtual: the firmware compiled for this computer), behind one [`Link`].
//!
//! A command is "Stc" and its bytes. A list's reply ends with its end line (the voice list's
//! "v end", the slots' "slot end", the engines' "e end": [`Link::list`]), and one without it is an
//! error; any other reply is what the board sends until it goes quiet. On the virtual board the tool runs the board's time itself: its waits ([`Link::sleep`], a read's
//! timeout) are the board's time, not the wall clock's.
use std::path::{Path, PathBuf};
use std::time::{Duration, Instant};

use futures::StreamExt;
use futures::channel::mpsc;
use striso_proto::{Transport, UsbError, UsbErrorCode};
use striso_usb::{UsbService, UsbTransport};
use striso_virtual::{BoardOptions, VirtualBoard};

use crate::error::{Error, Result};

/// A write's longest wait on USB: an engine install's slot erase holds the board's console for up
/// to 2.2 s while its USB queue (512 bytes) is full; the board takes the rest after it.
pub const USB_WRITE_TIMEOUT: Duration = Duration::from_secs(20);

pub trait Link {
	/// Bytes to the board's console (all of them, or an error: the board is not there).
	fn write(&mut self, bytes: &[u8]) -> Result<()>;

	/// What the board sends within `timeout`: the bytes that came first (and whatever came with
	/// them), empty when nothing came.
	fn read(&mut self, timeout: Duration) -> Vec<u8>;

	/// Waits: the wall clock on USB, the board's time on the virtual board.
	fn sleep(&mut self, d: Duration);

	/// The board's console is on USB (not resetting, not in its bootloader). Err: the USB devices
	/// could not be listed.
	fn present(&mut self) -> Result<bool>;

	/// The bootloader's update drive, when it is there.
	fn drive(&mut self) -> Result<Option<PathBuf>>;

	/// Connects to the console now (a command connects by itself, and answers nothing without a
	/// board): Err says why there is no board to talk to.
	fn connect(&mut self) -> Result<()> {
		if self.present()? { Ok(()) } else { Err(not_found()) }
	}

	/// Lets go of the console (the next command connects again): after the board reset.
	fn disconnect(&mut self);

	/// A power cycle the tool does itself (the virtual board); false: only the user can (unplug
	/// and replug the board).
	fn reboot(&mut self) -> Result<bool> {
		Ok(false)
	}

	/// For the reports: "Striso (USB, bus 1 port 4 address 7)", "virtual board".
	fn label(&self) -> String;

	/// "Stc" + `cmd`, and the reply: everything until the board is quiet for `wait` (at most
	/// `wait` + 3 s, as a stream left on never goes quiet). Empty when the board is not there.
	fn command(&mut self, cmd: &[u8], wait: Duration) -> String {
		let mut c = b"Stc".to_vec();
		c.extend_from_slice(cmd);
		if self.write(&c).is_err() {
			return String::new();
		}
		self.read_quiet(wait)
	}

	/// "Stc" + `cmd`, a list whose last line is `end`: its lines up to that one. Err when `end`
	/// doesn't come within `timeout` (a list cut short is never read as the whole list).
	fn list(&mut self, cmd: &[u8], end: &str, timeout: Duration) -> Result<String> {
		let asked = format!("Stc{}", latin1(cmd));
		let mut c = b"Stc".to_vec();
		c.extend_from_slice(cmd);
		self.write(&c)?;
		let (mut text, deadline) = (String::new(), self.clock() + timeout);
		while self.clock() < deadline {
			text += &latin1(&self.read(Duration::from_millis(50)));
			if let Some(i) = text.split_inclusive('\n').position(|l| l.trim() == end) {
				return Ok(text.split_inclusive('\n').take(i + 1).collect());
			}
		}
		Err(if text.trim().is_empty() {
			Error::no_reply(asked)
		} else {
			Error::malformed(asked, format!("cut short, no {end:?} line: {:?}", text.trim()))
		})
	}

	/// What comes until the board is quiet for `wait` (at most `wait` + 3 s).
	fn read_quiet(&mut self, wait: Duration) -> String {
		let mut out = Vec::new();
		let deadline = self.clock() + wait + Duration::from_secs(3);
		while self.clock() < deadline {
			let r = self.read(wait);
			if r.is_empty() {
				break;
			}
			out.extend_from_slice(&r);
		}
		latin1(&out)
	}

	/// The time the link's waits count in (the wall clock, or the board's).
	fn clock(&mut self) -> Duration;
}

/// No board on USB.
pub fn not_found() -> Error {
	Error::Link(UsbError::new(UsbErrorCode::Unplugged, "Striso board not found on USB"))
}

/// Bytes as text, one char per byte (the console's replies are ASCII).
pub fn latin1(b: &[u8]) -> String {
	b.iter().map(|&c| c as char).collect()
}

/// `cmd` as bytes: the console's commands are characters, some with binary arguments.
pub fn cmd(s: &str) -> Vec<u8> {
	s.bytes().collect()
}

/// Waits for `pred` (every 0.5 s of the link's time), at most `timeout`; an error of `pred` ends
/// the wait with it.
pub fn wait_for<T>(
	link: &mut dyn Link,
	timeout: Duration,
	what: &str,
	mut pred: impl FnMut(&mut dyn Link) -> Result<Option<T>>,
) -> Result<T> {
	let t0 = link.clock();
	loop {
		if let Some(r) = pred(link)? {
			return Ok(r);
		}
		if link.clock() - t0 >= timeout {
			return Err(Error::no_reply(what));
		}
		link.sleep(Duration::from_millis(500));
	}
}

// --- USB ----------------------------------------------------------------------------------------

struct UsbConn {
	transport: UsbTransport,
	data: mpsc::UnboundedReceiver<Vec<u8>>,
	_service: UsbService,
}

/// The board on USB. Each command connects when there is no connection (the interface is held
/// until [`Link::disconnect`] or the end of the run).
pub struct UsbLink {
	conn: Option<UsbConn>,
	t0: Instant,
	where_: String,
}

impl Default for UsbLink {
	fn default() -> Self {
		Self::new()
	}
}

impl UsbLink {
	pub fn new() -> Self {
		Self { conn: None, t0: Instant::now(), where_: String::new() }
	}

	/// Connects (find, open, claim interface 2), drops what the board had queued.
	fn open_conn(&mut self) -> Result<()> {
		if self.conn.is_some() {
			return Ok(());
		}
		let service = UsbService::new();
		let transport = service.transport();
		futures::executor::block_on(transport.open())?;
		let data = transport.take_data();
		self.where_ = transport.where_();
		self.conn = Some(UsbConn { transport, data, _service: service });
		// what the board sent before (a stream left on, a reply nobody read)
		while !self.read(Duration::from_millis(50)).is_empty() {}
		Ok(())
	}
}

impl Link for UsbLink {
	fn write(&mut self, bytes: &[u8]) -> Result<()> {
		self.open_conn()?;
		let c = self.conn.as_ref().expect("connected");
		let r = futures::executor::block_on(c.transport.write(bytes.to_vec(), USB_WRITE_TIMEOUT)).map_err(Error::Link);
		if r.is_err() && !c.transport.is_open() {
			self.disconnect();
		}
		r
	}

	fn read(&mut self, timeout: Duration) -> Vec<u8> {
		let Some(c) = self.conn.as_mut() else { return Vec::new() };
		let first = futures::executor::block_on(async {
			let next = c.data.next();
			let delay = futures_timer::Delay::new(timeout);
			futures::pin_mut!(next);
			match futures::future::select(next, delay).await {
				futures::future::Either::Left((b, _)) => b,
				futures::future::Either::Right(_) => None,
			}
		});
		let mut out = first.unwrap_or_default();
		if !out.is_empty() {
			while let Ok(more) = c.data.try_recv() {
				out.extend_from_slice(&more);
			}
		}
		out
	}

	fn sleep(&mut self, d: Duration) {
		std::thread::sleep(d);
	}

	fn present(&mut self) -> Result<bool> {
		striso_usb::probe_blocking().map(|p| p.present).map_err(|e| Error::Link(UsbError::new(UsbErrorCode::Other, e)))
	}

	fn drive(&mut self) -> Result<Option<PathBuf>> {
		let mut found = striso_proto::save_touch::find_striso_drives(None);
		match found.len() {
			0 => Ok(None),
			1 => Ok(Some(PathBuf::from(found.remove(0)))),
			_ => Err(Error::Refused(format!("more than one Striso update drive ({}): unplug the others", found.join(", ")))),
		}
	}

	fn connect(&mut self) -> Result<()> {
		self.open_conn()
	}

	fn disconnect(&mut self) {
		if let Some(c) = self.conn.take() {
			futures::executor::block_on(c.transport.close());
		}
	}

	fn label(&self) -> String {
		if self.where_.is_empty() { "Striso (USB)".into() } else { format!("Striso (USB, {})", self.where_) }
	}

	fn clock(&mut self) -> Duration {
		self.t0.elapsed()
	}
}

impl Drop for UsbLink {
	fn drop(&mut self) {
		self.disconnect();
	}
}

// --- the virtual board ----------------------------------------------------------------------------

/// The virtual board (striso_virtual's library), its engine-module slots kept in a store file: a
/// rehearsal without the board. The tool runs its time: 20 ms steps while it waits for a reply.
pub struct VirtualLink {
	lib: PathBuf,
	store: Option<PathBuf>,
	board: Option<VirtualBoard>,
	/// the board's time the tool ran so far (in boards before a reboot too)
	elapsed: Duration,
}

impl VirtualLink {
	/// Boots a board from `lib`, its slots in `store` (None: a copy of the build's factory store,
	/// as the board's install).
	pub fn new(lib: &Path, store: Option<&Path>) -> Result<Self> {
		let mut l = Self { lib: lib.to_path_buf(), store: store.map(Path::to_path_buf), board: None, elapsed: Duration::ZERO };
		l.boot()?;
		Ok(l)
	}

	fn boot(&mut self) -> Result<()> {
		self.board = None; // (the old board is gone before the new one opens its store)
		let o = BoardOptions { module_store: self.store.as_ref().map(|s| s.to_string_lossy().into_owned()), ..BoardOptions::default() };
		let b = VirtualBoard::new(&self.lib.to_string_lossy(), o)
			.map_err(|e| UsbError::new(UsbErrorCode::Other, format!("the virtual board didn't boot: {e}")))?;
		self.board = Some(b);
		Ok(())
	}

	pub fn board(&self) -> &VirtualBoard {
		self.board.as_ref().expect("a board")
	}

	fn advance(&mut self, ms: u64) {
		let _ = self.board().advance_ms(ms as i32);
		self.elapsed += Duration::from_millis(ms);
	}
}

impl Link for VirtualLink {
	fn write(&mut self, bytes: &[u8]) -> Result<()> {
		let mut at = 0usize;
		let t0 = self.elapsed;
		while at < bytes.len() {
			let n = self.board().console_write(bytes, at);
			if n < 0 {
				return Err(UsbError::new(UsbErrorCode::Unplugged, "the virtual board is not on USB").into());
			}
			at = n as usize;
			if at < bytes.len() {
				if self.elapsed - t0 > USB_WRITE_TIMEOUT {
					return Err(UsbError::new(UsbErrorCode::Io, "the virtual board's console took nothing for 20 s").into());
				}
				self.advance(5);
			}
		}
		Ok(())
	}

	fn read(&mut self, timeout: Duration) -> Vec<u8> {
		let steps = (timeout.as_millis() as u64 / 20).max(1);
		for _ in 0..steps {
			self.advance(20);
			match self.board().console_read() {
				Some(b) if !b.is_empty() => return b,
				_ => {}
			}
		}
		Vec::new()
	}

	fn sleep(&mut self, d: Duration) {
		let mut ms = d.as_millis() as u64;
		while ms > 0 {
			let k = ms.min(100);
			self.advance(k);
			ms -= k;
		}
	}

	fn present(&mut self) -> Result<bool> {
		Ok(self.board().attached())
	}

	fn drive(&mut self) -> Result<Option<PathBuf>> {
		if !self.board().in_bootloader() {
			return Ok(None);
		}
		Ok(self.board().drive_path().map(PathBuf::from))
	}

	fn disconnect(&mut self) {}

	fn reboot(&mut self) -> Result<bool> {
		self.boot()?;
		Ok(true)
	}

	fn label(&self) -> String {
		"virtual board".into()
	}

	fn clock(&mut self) -> Duration {
		self.elapsed
	}
}

/// The link a run uses: the virtual board when `virtual_lib` names its library, else USB (not
/// connected yet: the board may be in its bootloader).
pub fn open(virtual_lib: Option<&Path>, store: Option<&Path>) -> Result<Box<dyn Link>> {
	match virtual_lib {
		Some(lib) => Ok(Box::new(VirtualLink::new(lib, store)?)),
		None => Ok(Box::new(UsbLink::new())),
	}
}

/// [`open`], connected to the board's console.
pub fn open_connected(virtual_lib: Option<&Path>, store: Option<&Path>) -> Result<Box<dyn Link>> {
	let mut l = open(virtual_lib, store)?;
	l.connect()?;
	Ok(l)
}

/// The image tag of the board a package must carry: the board's, or this PC's for the virtual board.
pub fn image_tag(virtual_board: bool) -> String {
	if !virtual_board {
		return crate::modules::BOARD_TAG.to_string();
	}
	let os = if cfg!(windows) {
		"windows"
	} else if cfg!(target_os = "macos") {
		"macos"
	} else {
		"linux"
	};
	format!("{}-{os}", striso_virtual::factory::arch())
}
