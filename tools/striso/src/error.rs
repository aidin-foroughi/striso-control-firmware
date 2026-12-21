//! What a command of the tool ran into: one error for the library (E15), so a caller can tell no
//! board, no reply, a refusal and a bad file apart. The board's answers are striso-proto's
//! [`ClientError`] and the console's link its [`UsbError`], as Striso Live has them. The command
//! line prints it (its Display) and exits 1, 2 for the usage.
use std::fmt;
use std::path::{Path, PathBuf};

use striso_proto::UsbError;
use striso_proto::client::ClientError;

#[derive(Debug)]
pub enum Error {
	/// The command line: the usage, or an argument the command can't take (or the board has
	/// nothing for).
	Usage(String),
	/// The board's console can't be reached, or failed: not on USB, held by another program,
	/// unplugged, a write it didn't take; the virtual board that didn't boot.
	Link(UsbError),
	/// The board's answer to what was asked: none in time, one that doesn't read, its refusal.
	Board { asked: String, error: ClientError },
	/// A file, and what the system said.
	File { path: PathBuf, error: std::io::Error },
	/// A check refused to act (a file, a package, a backup, the board's state): nothing was changed.
	Refused(String),
	/// An action stopped part way: what it had done, and the way back (the flash's recovery, an
	/// install's).
	Stopped(String),
	/// A check found problems: the health check, the smoke test, the scanner's, an install's verify.
	Failed(String),
}

impl Error {
	pub fn usage(s: impl Into<String>) -> Self {
		Self::Usage(s.into())
	}

	/// No reply to `asked` in time.
	pub fn no_reply(asked: impl Into<String>) -> Self {
		Self::Board { asked: asked.into(), error: ClientError::TimedOut }
	}

	/// A reply to `asked` that doesn't read as the firmware writes it (what it was).
	pub fn malformed(asked: impl Into<String>, what: impl Into<String>) -> Self {
		Self::Board { asked: asked.into(), error: ClientError::Malformed(what.into()) }
	}

	/// The board refused `asked`, with its reason.
	pub fn board_refused(asked: impl Into<String>, why: impl Into<String>) -> Self {
		Self::Board { asked: asked.into(), error: ClientError::Refused(why.into()) }
	}

	/// For `map_err`: an I/O error on `path`.
	pub fn file(path: &Path) -> impl Fn(std::io::Error) -> Self + '_ {
		move |error| Self::File { path: path.to_path_buf(), error }
	}
}

impl fmt::Display for Error {
	fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
		match self {
			Self::Usage(s) | Self::Stopped(s) | Self::Failed(s) => f.write_str(s),
			Self::Link(e) => write!(f, "{e}"),
			Self::Board { asked, error } => write!(f, "{asked}: {error}"),
			Self::File { path, error } => write!(f, "{}: {error}", path.display()),
			Self::Refused(s) => write!(f, "REFUSED: {s}"),
		}
	}
}

impl std::error::Error for Error {
	fn source(&self) -> Option<&(dyn std::error::Error + 'static)> {
		match self {
			Self::Link(e) => Some(e),
			Self::Board { error, .. } => Some(error),
			Self::File { error, .. } => Some(error),
			_ => None,
		}
	}
}

impl From<UsbError> for Error {
	fn from(e: UsbError) -> Self {
		Self::Link(e)
	}
}

pub type Result<T> = std::result::Result<T, Error>;
