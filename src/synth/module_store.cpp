// The engine-module slots: see module_store.hpp.
#include "module_store.hpp"

#include <string.h>

namespace modules {

nscpkg::Reason& hex(nscpkg::Reason& r, uint32_t v) {
	char b[11] = "0x";
	for (int i = 0; i < 8; i++) b[2 + i] = "0123456789abcdef"[(v >> (28 - 4 * i)) & 15];
	b[10] = 0;
	return r.s(b);
}

const char* fault_name(uint32_t kind) {
	switch (static_cast<FaultKind>(kind)) {
	case FaultKind::hardfault: return "hardfault";
	case FaultKind::memmanage: return "memmanage";
	case FaultKind::busfault: return "busfault";
	case FaultKind::usagefault: return "usagefault";
	case FaultKind::hang: return "hang";
	}
	return "fault";
}

namespace {

using nscpkg::ModuleHeader;
using nscpkg::Reason;

// inspect()'s answer and buffers (off main's stack, which runs the console)
SlotInfo inspected;
uint8_t inspect_header[sizeof(ModuleHeader)];
SlotRecord inspect_record;
FaultMark inspect_fault;
uint8_t inspect_first[kWord];

bool blank(const uint8_t* p, uint32_t n) {
	for (uint32_t i = 0; i < n; i++)
		if (p[i] != 0xff) return false;
	return true;
}

// the fault the last reset was for (note_fault)
NotedFault noted;

// "faulted (<kind>, pc 0x.., cfsr 0x..)"
void fault_reason(Reason& r, uint32_t kind, uint32_t pc, uint32_t cfsr) {
	hex(hex(r.s("faulted (").s(fault_name(kind)).s(", pc "), pc).s(", cfsr "), cfsr).s(")");
}

// crc32 of a slot's first n bytes, read in pieces; false: unreadable
bool crc_of(Storage& s, int slot, uint32_t n, uint32_t& crc) {
	static uint8_t buf[256]; // (static: off main's stack)
	crc = 0;
	for (uint32_t at = 0; at < n; at += sizeof buf) {
		const uint32_t k = n - at < sizeof buf ? n - at : static_cast<uint32_t>(sizeof buf);
		if (!s.read(slot, at, buf, k)) return false;
		crc = nscpkg::crc32(crc, buf, k);
	}
	return true;
}

} // namespace

const SlotInfo& inspect(Storage& s, int slot, const nscpkg::Target& t) {
	SlotInfo& info = inspected;
	info = SlotInfo{};
	if (!valid_slot(slot)) {
		info.state = SlotState::disabled;
		info.reason.s("no such slot");
		return info;
	}
	const uint32_t S = s.slot_bytes();
	uint8_t* const h = inspect_header;
	SlotRecord& rec = inspect_record;
	FaultMark& fault = inspect_fault;
	uint8_t* const first = inspect_first;
	// the header first: a slot is a module by its header (programmed last), and keeps its id for a
	// reinstall to find it whatever else of it doesn't read
	if (!s.read(slot, S - kHeaderAt, h, sizeof inspect_header)) {
		info.state = SlotState::partial; // (a header word cut short: an unfinished install)
		return info;
	}
	if (blank(h, sizeof inspect_header)) {
		const bool rest = s.read(slot, S - kRecordAt, &rec, sizeof rec) && s.read(slot, 0, first, sizeof inspect_first);
		info.state = rest && blank(first, sizeof inspect_first) && blank(reinterpret_cast<const uint8_t*>(&rec), sizeof rec) ? SlotState::empty : SlotState::partial;
		return info;
	}
	memcpy(&info.header, h, sizeof inspect_header);
	const ModuleHeader& m = info.header;
	if (m.magic != nscpkg::MODULE_MAGIC || nscpkg::crc32(0, h, 252) != m.header_crc) {
		info.state = SlotState::partial; // (a header cut short)
		return info;
	}
	info.state = SlotState::disabled;
	if (!s.read(slot, S - kFaultAt, &fault, sizeof fault)) { // (its mark's program cut short: it faulted)
		info.faulted = true;
		info.reason.s("faulted (its mark cut short)");
		return info;
	}
	if (fault.magic == kFaultMagic) {
		info.faulted = true;
		info.pc = fault.pc;
		info.cfsr = fault.cfsr;
		info.kind = fault.kind;
		fault_reason(info.reason, fault.kind, fault.pc, fault.cfsr);
		return info;
	}
	if (noted.slot == slot) { // (its mark couldn't be written: for this boot)
		info.faulted = true;
		info.pc = noted.pc;
		info.cfsr = noted.cfsr;
		info.kind = noted.kind;
		fault_reason(info.reason, noted.kind, noted.pc, noted.cfsr);
		info.reason.s(" this boot");
		return info;
	}
	if (!nscpkg::check_module(m, 0, t, info.reason)) return info; // (its image_max: a slot's)
	if (!s.read(slot, S - kRecordAt, &rec, sizeof rec)) {
		info.reason.s("flash error, reinstall");
		return info;
	}
	if (rec.magic != kRecordMagic || nscpkg::crc32(0, &rec, 28) != rec.crc || rec.image_size != m.image_size) {
		info.reason.s("bad slot record, reinstall");
		return info;
	}
	if (rec.base != s.base(slot)) {
		hex(hex(info.reason.s("relocated for "), rec.base).s(", the slot is at "), s.base(slot));
		return info;
	}
	Storage::Checked& c = s.checked_[slot];
	if (!c.valid || c.record_crc != rec.crc) {
		uint32_t crc;
		if (!crc_of(s, slot, m.image_size, crc)) {
			info.reason.s("flash error, reinstall");
			return info;
		}
		c = {true, crc == rec.image_crc, rec.crc};
	}
	if (!c.ok) {
		info.reason.s("crc");
		return info;
	}
	info.state = SlotState::ok;
	return info;
}

namespace {
// the staging an erase needs: the other slots of the sector
uint32_t staging_bytes(const Storage& s) { return static_cast<uint32_t>(s.slots_per_sector() - 1) * s.slot_bytes(); }

// neighbour k back as staged: each word that reads otherwise and is erased is programmed, in order,
// the header's words (at its end) only when everything before them is in place; true: the slot
// reads as staged, whole
bool restore(Storage& s, int k, const uint8_t* staged) {
	const uint32_t S = s.slot_bytes();
	bool whole = true;
	for (uint32_t o = 0; o < S; o += kWord) {
		alignas(4) uint8_t now[kWord];
		if (!s.read(k, o, now, kWord)) {
			whole = false;
			continue;
		}
		if (memcmp(now, staged + o, kWord) == 0) continue; // (as it was: not erased, or erased and blank)
		const bool header = o >= S - kHeaderAt;
		if (!blank(now, kWord) || (header && !whole) || !s.program(k, o, staged + o)) whole = false;
	}
	return whole;
}

// Slot's sector erased (held), the others of it programmed back from staging; then every slot of
// the sector whose module isn't whole any more retired (its engine never runs again). Whatever the
// erase did (done, refused with nothing touched, or failed part way, the controller still busy
// past its timeout), the flash is read back: a neighbour that reads as staged is kept as it is, one
// that doesn't is programmed back, and one that can't be, or couldn't be staged (ECC), is retired
// (lost); the slot itself is retired, and its noted fault forgotten, only when it no longer holds
// the module it held (or a module that was ok is no longer ok). (Out of line: its frame stays off
// the guard's wait, on the board's 1 KB main stack.)
__attribute__((noinline)) Erased erase_staged(Storage& s, int slot, EraseGuard& guard, uint8_t* staging, const nscpkg::Target& t) {
	const uint32_t S = s.slot_bytes();
	const int per = s.slots_per_sector();
	const int first = slot / per * per;
	bool kept[kSlots] = {};
	uint8_t* at = staging;
	for (int k = first; k < first + per; k++) {
		if (k == slot) continue;
		kept[k] = s.read(k, 0, at, S);
		// A bad padding word can make the whole-slot read fail while the image is
		// still valid. Never erase a sector containing a live, unstaged neighbour.
		if (!kept[k] && inspect(s, k, t).state == SlotState::ok) return {};
		at += S;
	}
	// (the store's buffer: what matters of it kept) a module's header: ok, or disabled with one
	const SlotInfo& before = inspect(s, slot, t);
	const bool had = before.state == SlotState::ok || before.state == SlotState::disabled;
	const bool was_ok = before.state == SlotState::ok;
	const uint32_t was = before.header.header_crc;
	Erased r;
	r.erased = s.erase_sector(slot / per);
	at = staging;
	for (int k = first; k < first + per; k++) {
		if (k == slot) continue;
		if (!kept[k] || !restore(s, k, at)) {
			guard.retire(k);
			r.lost |= 1u << k;
		}
		at += S;
	}
	const SlotInfo& after = inspect(s, slot, t);
	const bool same = had && (after.state == SlotState::ok || after.state == SlotState::disabled) && after.header.header_crc == was;
	if (!same) {
		guard.retire(slot);
		if (noted.slot == slot) noted = NotedFault{}; // (its module is gone: its fault with it)
	} else if (was_ok && after.state != SlotState::ok) {
		guard.retire(slot); // (its header kept, its image not whole: it never runs again)
	}
	return r;
}
} // namespace

Erased erase_slot(Storage& s, int slot, EraseGuard& guard, const nscpkg::Target& t) {
	if (!valid_slot(slot)) return {};
	uint8_t* staging = guard.hold(staging_bytes(s));
	if (staging == nullptr) return {};
	const Erased r = erase_staged(s, slot, guard, staging, t);
	guard.release();
	return r;
}

bool mark_faulted(Storage& s, int slot, uint32_t pc, uint32_t cfsr, uint32_t kind) {
	if (!valid_slot(slot)) return false;
	FaultMark f;
	if (!s.read(slot, s.slot_bytes() - kFaultAt, &f, sizeof f)) return false;
	if (f.magic == kFaultMagic) return true; // (marked already: a word is programmed once)
	if (!blank(reinterpret_cast<const uint8_t*>(&f), sizeof f)) return false;
	memset(&f, 0xff, sizeof f);
	f.magic = kFaultMagic;
	f.pc = pc;
	f.cfsr = cfsr;
	f.kind = kind;
	return s.program(slot, s.slot_bytes() - kFaultAt, reinterpret_cast<const uint8_t*>(&f));
}

void note_fault(int slot, uint32_t kind, uint32_t pc, uint32_t cfsr) {
	noted = NotedFault{};
	if (!valid_slot(slot)) return;
	noted.slot = slot;
	noted.kind = kind;
	noted.pc = pc;
	noted.cfsr = cfsr;
}

const NotedFault& noted_fault() { return noted; }

bool mark_noted_fault(Storage& s) {
	if (noted.slot < 0) return false;
	// (only a slot with a module's header: an empty or unfinished one has nothing to mark)
	uint32_t magic = 0;
	if (!noted.marked && s.read(noted.slot, s.slot_bytes() - kHeaderAt, &magic, sizeof magic) && magic == nscpkg::MODULE_MAGIC)
		noted.marked = mark_faulted(s, noted.slot, noted.pc, noted.cfsr, noted.kind);
	return noted.marked;
}

// --- the installer --------------------------------------------------------------------------------

namespace {
// the image's room in the guard's buffer (whole words); the erase's staging follows it
uint32_t image_room(uint32_t image_size) { return (image_size + kWord - 1) / kWord * kWord; }
} // namespace

bool Installer::begin(uint32_t length, EraseGuard& guard) {
	guard_ = &guard;
	held_ = nullptr;
	status_ = Status::running;
	phase_ = Phase::package_header;
	why_ = Reason();
	length_ = length;
	got_ = crc_all_ = have_ = 0;
	sec_crc_ = payload_crc_ = image_at_ = next_reloc_ = image_crc_ = 0;
	slot_ = -1;
	base_ = 0;
	if (length < sizeof(nscpkg::PackageHeader)) return fail("not a package (short)") == Status::running;
	return true;
}

Installer::Status Installer::fail(const char* a, const char* b) {
	if (why_.empty()) {
		why_.s(a);
		if (b) why_.s(": ").s(b);
	}
	if (held_) {
		guard_->release();
		held_ = nullptr;
	}
	status_ = Status::failed;
	return status_;
}

void Installer::abandon(const char* why) {
	if (status_ == Status::running || status_ == Status::verified) (void)fail(why);
}

// buffer bytes into `into` until it holds want; true when it does
bool Installer::take(const uint8_t*& p, uint32_t& n, uint8_t* into, uint32_t want) {
	const uint32_t k = want - have_ < n ? want - have_ : n;
	memcpy(into + have_, p, k);
	have_ += k;
	p += k;
	n -= k;
	if (have_ < want) return false;
	have_ = 0;
	return true;
}

// the slot that holds this engine (replaced), else the first empty or unfinished one; -1: none
int Installer::pick_slot() {
	for (int k = 0; k < kSlots; k++) {
		const SlotInfo& in = inspect(s_, k, t_);
		if ((in.state == SlotState::ok || in.state == SlotState::disabled) && strncmp(in.header.id, m_.id, sizeof m_.id) == 0) return k;
	}
	for (int k = 0; k < kSlots; k++) {
		const SlotState st = inspect(s_, k, t_).state;
		if (st == SlotState::empty || st == SlotState::partial) return k;
	}
	return -1;
}

bool Installer::write_slot() {
	const Erased e = erase_staged(s_, slot_, *guard_, held_ + image_room(m_.image_size), t_);
	if (!e.erased) return fail("erase failed"), false;
	for (int k = 0; k < kSlots; k++) {
		if (e.lost & (1u << k)) {
			scratch_ = nscpkg::Reason{};
			scratch_.s("slot ").u(static_cast<uint32_t>(k));
			return fail("erase lost a neighbour", scratch_.text), false;
		}
	}
	// the image, relocated to the slot, a flash word at a time
	image_crc_ = next_reloc_ = 0;
	for (uint32_t at = 0; at < m_.image_size; at += kWord) {
		const uint32_t len = m_.image_size - at < kWord ? m_.image_size - at : kWord;
		alignas(4) uint8_t w[kWord];
		memset(w, 0xff, sizeof w);
		nscpkg::relocate(w, held_ + at, at, len, relocs_, m_.reloc_count, next_reloc_, base_);
		image_crc_ = nscpkg::crc32(image_crc_, w, len);
		if (!s_.program(slot_, at, w)) return fail("program failed"), false;
	}
	uint32_t back;
	if (!crc_of(s_, slot_, m_.image_size, back) || back != image_crc_) return fail("read-back crc"), false;
	alignas(4) uint8_t w[kWord];
	SlotRecord rec;
	memset(&rec, 0xff, sizeof rec);
	rec.magic = kRecordMagic;
	rec.base = base_;
	rec.image_size = m_.image_size;
	rec.image_crc = image_crc_;
	rec.crc = nscpkg::crc32(0, &rec, 28);
	memcpy(w, &rec, sizeof w);
	const uint32_t S = s_.slot_bytes();
	if (!s_.program(slot_, S - kRecordAt, w)) return fail("program failed"), false;
	// the header last: from here on the slot is a module
	const uint8_t* h = reinterpret_cast<const uint8_t*>(&m_);
	for (uint32_t i = 0; i < sizeof m_; i += kWord) {
		memcpy(w, h + i, kWord);
		if (!s_.program(slot_, S - kHeaderAt + i, w)) return fail("program failed"), false;
	}
	return true;
}

Installer::Status Installer::commit() {
	if (status_ != Status::verified) return status_;
	if (!write_slot()) return status_;
	guard_->release();
	held_ = nullptr;
	status_ = Status::done;
	return status_;
}

// (out of line: the console calls it per piece, on main's 1 KB stack, beside its replies' printf)
__attribute__((noinline)) Installer::Status Installer::feed(const uint8_t* p, uint32_t n) {
	if (status_ != Status::running) return status_;
	if (n > length_ - got_) return fail("more bytes than announced");
	crc_all_ = nscpkg::crc32(crc_all_, p, n);
	uint32_t pos = got_; // the package offset of p
	got_ += n;
	constexpr uint32_t PH = sizeof(nscpkg::PackageHeader);
	while (n) {
		const uint8_t* const p0 = p;
		switch (phase_) {
		case Phase::package_header:
			if (take(p, n, head_, PH)) {
				const uint32_t ns = nscpkg::rd32(head_ + offsetof(nscpkg::PackageHeader, n_sections));
				if (nscpkg::rd32(head_) != nscpkg::PACKAGE_MAGIC) return fail("not a package");
				if (ns == 0 || ns > nscpkg::MAX_SECTIONS) return fail("bad section table");
				n_sections_ = ns;
				have_ = PH;
				phase_ = Phase::table;
			}
			break;
		case Phase::table: {
			const uint32_t want = PH + n_sections_ * static_cast<uint32_t>(sizeof(nscpkg::Section));
			if (take(p, n, head_, want)) {
				Reason& r = scratch_ = Reason(); // (a member: off main's stack)
				if (!nscpkg::check_package(head_, want, length_, r)) return fail(r.text);
				if (nscpkg::find_section(head_, nscpkg::KIND_IMAGE, t_.tag, &sec_) < 0) {
					r.s("no image for ").s(t_.tag);
					return fail(r.text);
				}
				// (check_module checks the section's size only when it is known, not 0: smaller than
				// a module header, the module would be read from outside its section)
				if (sec_.size < sizeof(nscpkg::ModuleHeader)) return fail("bad image section");
				phase_ = Phase::skip_to_image;
			}
			break;
		}
		case Phase::skip_to_image: {
			const uint32_t k = sec_.offset - pos < n ? sec_.offset - pos : n;
			p += k;
			n -= k;
			if (pos + k == sec_.offset) phase_ = Phase::module_header;
			break;
		}
		case Phase::module_header:
			if (take(p, n, reinterpret_cast<uint8_t*>(&m_), sizeof m_)) {
				sec_crc_ = nscpkg::crc32(0, &m_, sizeof m_);
				Reason& r = scratch_ = Reason();
				// (the target's image_max is a slot's: its bytes less the trailer)
				if (!nscpkg::check_module(m_, sec_.size, t_, r)) return fail(m_.id[0] && nscpkg::terminated(m_.id, sizeof m_.id) ? m_.id : "module", r.text);
				slot_ = pick_slot();
				if (slot_ < 0) return fail("no free slot (erase one: Stcz<slot>)");
				base_ = s_.base(slot_);
				// the image comes into the guard's buffer: no slot is touched before its end is checked
				held_ = guard_->hold(image_room(m_.image_size) + staging_bytes(s_));
				if (held_ == nullptr) return fail("busy (the synth was not held)");
				phase_ = m_.reloc_count ? Phase::relocs : Phase::image;
			}
			break;
		case Phase::relocs:
			if (take(p, n, relocs_, 4 * m_.reloc_count)) {
				Reason& r = scratch_ = Reason();
				if (!nscpkg::check_relocs(relocs_, m_.reloc_count, m_.image_size, r)) return fail(m_.id, r.text);
				phase_ = Phase::image;
			}
			sec_crc_ = nscpkg::crc32(sec_crc_, p0, static_cast<uint32_t>(p - p0));
			payload_crc_ = nscpkg::crc32(payload_crc_, p0, static_cast<uint32_t>(p - p0));
			break;
		case Phase::image: {
			const uint32_t k = m_.image_size - image_at_ < n ? m_.image_size - image_at_ : n;
			memcpy(held_ + image_at_, p, k);
			image_at_ += k;
			p += k;
			n -= k;
			if (image_at_ == m_.image_size) phase_ = Phase::rest;
			sec_crc_ = nscpkg::crc32(sec_crc_, p0, k);
			payload_crc_ = nscpkg::crc32(payload_crc_, p0, k);
			break;
		}
		case Phase::rest:
			p += n;
			n = 0;
			break;
		}
		pos += static_cast<uint32_t>(p - p0);
	}
	if (got_ == length_) {
		if (phase_ != Phase::rest) return fail("package ends early");
		if (sec_crc_ != sec_.crc) return fail("crc (image section)");
		if (payload_crc_ != m_.payload_crc) return fail("crc");
		status_ = Status::verified;
	}
	return status_;
}

} // namespace modules
