//! Helpers for the tests (here and in tests/): a temporary directory, removed with its contents.
use std::path::{Path, PathBuf};

pub struct TempDir(PathBuf);

impl TempDir {
	pub fn new(what: &str) -> Self {
		use std::sync::atomic::{AtomicU32, Ordering};
		static N: AtomicU32 = AtomicU32::new(0);
		let p = std::env::temp_dir().join(format!("striso_cli_{what}_{}_{}", std::process::id(), N.fetch_add(1, Ordering::Relaxed)));
		let _ = std::fs::remove_dir_all(&p);
		std::fs::create_dir_all(&p).expect("a temporary directory");
		Self(p)
	}

	pub fn path(&self) -> &Path {
		&self.0
	}
}

impl Drop for TempDir {
	fn drop(&mut self) {
		let _ = std::fs::remove_dir_all(&self.0);
	}
}
