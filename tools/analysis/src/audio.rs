//! The measured files: the harness's raw renders (float32, native little endian; the fx renders
//! stereo interleaved) and WAV recordings.
use std::path::Path;

pub const SR: f64 = 48000.0;

/// A raw float32 file's samples (every channel, interleaved as in the file).
pub fn load_f32(path: &Path) -> Result<Vec<f64>, String> {
	let b = std::fs::read(path).map_err(|e| format!("{}: {e}", path.display()))?;
	Ok(b.as_chunks::<4>().0.iter().map(|c| f32::from_le_bytes(*c) as f64).collect())
}

/// A stereo render: its whole frames (L, R interleaved).
pub fn load_stereo(path: &Path) -> Result<Vec<f64>, String> {
	let mut x = load_f32(path)?;
	x.truncate(x.len() / 2 * 2);
	Ok(x)
}

/// A mono 16-bit WAV at 48 kHz of `x` scaled by `gain`, clipped at full scale.
pub fn write_wav16(path: &Path, x: &[f64], gain: f64) -> Result<(), String> {
	let data: Vec<u8> = x.iter().flat_map(|v| (((gain * v).clamp(-1.0, 1.0) * 32767.0) as i16).to_le_bytes()).collect();
	let mut w = Vec::with_capacity(44 + data.len());
	w.extend_from_slice(b"RIFF");
	w.extend_from_slice(&(36 + data.len() as u32).to_le_bytes());
	w.extend_from_slice(b"WAVEfmt ");
	w.extend_from_slice(&16u32.to_le_bytes());
	w.extend_from_slice(&1u16.to_le_bytes()); // PCM
	w.extend_from_slice(&1u16.to_le_bytes()); // mono
	w.extend_from_slice(&48000u32.to_le_bytes());
	w.extend_from_slice(&(48000u32 * 2).to_le_bytes());
	w.extend_from_slice(&2u16.to_le_bytes());
	w.extend_from_slice(&16u16.to_le_bytes());
	w.extend_from_slice(b"data");
	w.extend_from_slice(&(data.len() as u32).to_le_bytes());
	w.extend_from_slice(&data);
	std::fs::write(path, w).map_err(|e| format!("{}: {e}", path.display()))
}

/// A WAV recording: its sample rate, channel count and samples (interleaved, full scale 1).
pub struct Wav {
	pub rate: u32,
	pub channels: usize,
	pub samples: Vec<f64>,
}

impl Wav {
	/// Channel `c`'s samples.
	pub fn channel(&self, c: usize) -> Vec<f64> {
		self.samples.iter().skip(c).step_by(self.channels).copied().collect()
	}

	pub fn frames(&self) -> usize {
		self.samples.len() / self.channels
	}
}

/// Reads a WAV file: PCM 16, 24 or 32 bit, or float32 (as Audacity exports), also in a
/// WAVE_FORMAT_EXTENSIBLE header.
pub fn read_wav(path: &Path) -> Result<Wav, String> {
	let d = std::fs::read(path).map_err(|e| format!("{}: {e}", path.display()))?;
	let not_wav = || format!("{}: not a WAV file", path.display());
	if d.len() < 12 || &d[..4] != b"RIFF" || &d[8..12] != b"WAVE" {
		return Err(not_wav());
	}
	let u16_at = |b: &[u8], i: usize| u16::from_le_bytes([b[i], b[i + 1]]);
	let u32_at = |b: &[u8], i: usize| u32::from_le_bytes([b[i], b[i + 1], b[i + 2], b[i + 3]]);
	let (mut fmt, mut data) = (None, None);
	let mut i = 12;
	while i + 8 <= d.len() {
		let n = u32_at(&d, i + 4) as usize;
		let body = &d[i + 8..(i + 8 + n).min(d.len())];
		match &d[i..i + 4] {
			b"fmt " if body.len() >= 16 => {
				let mut tag = u16_at(body, 0);
				if tag == 0xFFFE && body.len() >= 26 {
					tag = u16_at(body, 24); // the real format: the sub-format GUID's first word
				}
				fmt = Some((tag, u16_at(body, 2) as usize, u32_at(body, 4), u16_at(body, 14)));
			}
			b"data" => data = Some(body),
			_ => {}
		}
		i += 8 + n + (n & 1);
	}
	let (Some((tag, channels, rate, bits)), Some(data)) = (fmt, data) else { return Err(not_wav()) };
	if channels == 0 {
		return Err(not_wav());
	}
	let samples: Vec<f64> = match (tag, bits) {
		(3, 32) => data.as_chunks::<4>().0.iter().map(|c| f32::from_le_bytes(*c) as f64).collect(),
		(1, 16) => data.as_chunks::<2>().0.iter().map(|c| i16::from_le_bytes(*c) as f64 / 32768.0).collect(),
		(1, 24) => data.as_chunks::<3>().0.iter().map(|c| (i32::from_le_bytes([0, c[0], c[1], c[2]]) >> 8) as f64 / 8388608.0).collect(),
		(1, 32) => data.as_chunks::<4>().0.iter().map(|c| i32::from_le_bytes(*c) as f64 / 2147483648.0).collect(),
		_ => return Err(format!("{}: unsupported WAV format {tag}, {bits} bit", path.display())),
	};
	let frames = samples.len() / channels;
	Ok(Wav { rate, channels, samples: samples[..frames * channels].to_vec() })
}
