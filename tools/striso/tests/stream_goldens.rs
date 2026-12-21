//! striso-proto's StreamParser (the host's parser of the board's stream: Striso Live's and this
//! tool's) against tests/console_sim/stream_goldens.txt, the stream's one truth; the console
//! simulation's C parser reads the same (tests/console_sim/test_stream_goldens.c).
use std::cell::RefCell;
use std::path::Path;
use std::rc::Rc;

use striso_proto::protocol::StreamParser;

#[derive(Default)]
struct Case {
	name: String,
	pushes: Vec<Vec<u8>>,
	lines: Vec<String>,
	msgs: Vec<Vec<i32>>,
	truncated: u64,
}

fn cases(text: &str) -> Vec<Case> {
	let mut out = Vec::new();
	let mut c = Case::default();
	for l in text.lines().map(str::trim_end).filter(|l| !l.is_empty() && !l.starts_with('#')) {
		if let Some(name) = l.strip_prefix("case ") {
			c = Case { name: name.to_string(), ..Case::default() };
		} else if let Some(bytes) = l.strip_prefix("in ") {
			for piece in bytes.split('|') {
				c.pushes.push(piece.split_whitespace().map(|b| u8::from_str_radix(b, 16).expect("a hex byte")).collect());
			}
		} else if l == "line" {
			c.lines.push(String::new());
		} else if let Some(t) = l.strip_prefix("line ") {
			c.lines.push(t.to_string());
		} else if let Some(m) = l.strip_prefix("msg ") {
			c.msgs.push(m.split_whitespace().map(|v| v.parse().expect("a number")).collect());
		} else if let Some(n) = l.strip_prefix("truncated ") {
			c.truncated = n.parse().expect("a count");
		} else if l == "end" {
			out.push(std::mem::take(&mut c));
		} else {
			panic!("stream_goldens.txt: what is {l:?}");
		}
	}
	out
}

#[test]
fn the_stream_parser_reads_every_golden_as_it_says() {
	let path = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../tests/console_sim/stream_goldens.txt");
	let text = std::fs::read_to_string(&path).expect("tests/console_sim/stream_goldens.txt");
	let all = cases(&text);
	assert!(all.len() >= 5, "the goldens' cases");
	for c in all {
		let lines = Rc::new(RefCell::new(Vec::new()));
		let msgs = Rc::new(RefCell::new(Vec::new()));
		let (l2, m2) = (lines.clone(), msgs.clone());
		let mut p = StreamParser::new(
			Box::new(move |src, id, v, n| {
				let mut m = vec![src as i32, id];
				m.extend_from_slice(&v[..n]);
				m2.borrow_mut().push(m);
			}),
			Box::new(move |line| l2.borrow_mut().push(line)),
		);
		for piece in &c.pushes {
			p.push(piece);
		}
		assert_eq!(*lines.borrow(), c.lines, "{}: the lines", c.name);
		assert_eq!(*msgs.borrow(), c.msgs, "{}: the messages", c.name);
		assert_eq!(p.stats.truncated, c.truncated, "{}: the messages cut", c.name);
	}
}
