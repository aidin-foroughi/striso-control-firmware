// The engine-module slots (research/board_engine_modules.md §2, §4): installing a package (.awvapkg)
// streamed over the console into a slot, listing and erasing slots, and the checks that decide
// whether a slot's module may run. The same code on the board and on the virtual board; only the
// storage differs (Storage: bank 2 sectors 2..6 through bank2_flash on the board, a file on
// Virtual) and the image each takes (Target: the board's armv7em image, relocated into its slot
// as it is programmed; the PC's DLL / dylib / so, stored as it is).
//
// A slot (Storage::slot_bytes() long, flash discipline: erased bytes are 0xff, a 32-byte word is
// programmed once):
//   [0, image_size)              the image, as it runs (relocated to the slot's base on the board)
//   [S - 320, S - 288)           the fault mark (a word programmed when the module faulted)
//   [S - 288, S - 256)           the record: 'NSCS', the base it was relocated to, its size, its crc
//   [S - 256, S)                 the package's module header, programmed last
// The header goes in last, after the image is read back and its crc checked: a slot with a valid
// header is a whole module by construction, and an interrupted install leaves no header (the slot
// lists as "partial" and the next install there erases it).
//
// Install: Installer::begin(length), then feed() the package's bytes as they come. Everything the
// package says is checked before anything is erased (header, section table, the module header
// against the target); a slot is erased only then: the slot holding the same engine (replaced),
// else the first empty one. Nothing here allocates; the board's buffers are static.
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "nsc/package.h"

namespace modules {

constexpr int kSlots = 5;                                            // bank 2 sectors 2..6 (sectors 0-1: the preset store; 7: devspec)
constexpr int kFirstSlot = 2;                                        // slots are named by their bank-2 sector: 2..6
constexpr uint32_t kWord = 32;                                       // a flash word: the unit of programming
constexpr uint32_t kHeaderAt = 256, kRecordAt = 288, kFaultAt = 320; // from the slot's end
constexpr uint32_t kRecordMagic = 0x5343534eu;                       // "NSCS"

// where slots live
class Storage {
public:
	virtual uint32_t slot_bytes() const = 0;
	// the address the slot's image runs at (the board: its flash address, which the image is
	// relocated to); 0 where the image isn't run in place (Virtual: the OS loads it)
	virtual uint32_t base(int slot) const = 0;
	virtual bool erase(int slot) = 0;                                         // false: failed
	virtual bool program(int slot, uint32_t offset, const uint8_t* word) = 0; // kWord bytes, onto erased flash
	virtual bool read(int slot, uint32_t offset, void* out, uint32_t n) = 0;  // false: unreadable (ECC)

protected:
	~Storage() = default;
};

struct SlotRecord {
	uint32_t magic; // kRecordMagic
	uint32_t base;  // what the image was relocated to
	uint32_t image_size;
	uint32_t image_crc; // crc32 of the image as stored
	uint32_t reserved[3];
	uint32_t crc; // crc32 of the 28 bytes before it
};
static_assert(sizeof(SlotRecord) == kWord, "a slot record is one flash word");

struct FaultMark {
	uint32_t magic; // kFaultMagic
	uint32_t pc, cfsr;
	uint32_t reserved[5];
};
static_assert(sizeof(FaultMark) == kWord, "a fault mark is one flash word");
constexpr uint32_t kFaultMagic = 0x544c4146u; // "FALT"

enum class SlotState : uint8_t {
	empty,    // erased
	ok,       // a module that passes every check: it runs
	disabled, // a module that doesn't (the reason says why); its bytes are kept
	partial,  // an install that didn't finish (no header): the next install here erases it
};

struct SlotInfo {
	SlotState state = SlotState::empty;
	nscpkg::ModuleHeader header{}; // (state ok / disabled)
	nscpkg::Reason reason;         // (disabled)
	bool faulted = false;          // marked: it faulted when it ran
	uint32_t pc = 0, cfsr = 0;     // (faulted)
};

// a slot's state, every check of research/board_engine_modules.md §4.4 (the header, the ABI and
// architecture, the limits, the image's crc as stored, the fault mark). In the store's own buffer
// (off the board's 1 KB main stack, which runs the console): the next inspect() overwrites it.
const SlotInfo& inspect(Storage& s, int slot, const nscpkg::Target& t);

// erase slot k; false: no such slot or the erase failed
bool erase_slot(Storage& s, int slot);

// mark slot k faulted (the fault handler's record of the module that was running): it lists as
// disabled until it is reinstalled
bool mark_faulted(Storage& s, int slot, uint32_t pc, uint32_t cfsr);

// The installer: one package streamed in, in pieces of any size.
class Installer {
public:
	enum class Status : uint8_t { idle,
		running,
		done,
		failed };

	Installer(Storage& s, const nscpkg::Target& t) :
	    s_(s), t_(t) {}

	// a package of length bytes is coming; false (reason()) when one can't be taken
	bool begin(uint32_t length);
	// the package's next bytes; returns the status after them
	Status feed(const uint8_t* p, uint32_t n);
	// a stalled upload: the install is abandoned (a slot erased for it stays erased)
	void abandon(const char* why);

	Status status() const { return status_; }
	uint32_t received() const { return got_; }
	uint32_t length() const { return length_; }
	uint32_t running_crc() const { return crc_all_; }
	const char* reason() const { return why_.text; }
	int slot() const { return slot_; }
	const nscpkg::ModuleHeader& header() const { return m_; }

private:
	enum class Phase : uint8_t { package_header,
		table,
		skip_to_image,
		module_header,
		relocs,
		image,
		rest };
	Status fail(const char* a, const char* b = nullptr);
	bool take(const uint8_t*& p, uint32_t& n, uint8_t* into, uint32_t want);
	bool start_image(); // the module header checked: pick a slot and erase it
	bool image_word(const uint8_t* src, uint32_t len);
	bool finish(); // read back, record, header

	Storage& s_;
	const nscpkg::Target& t_;
	Status status_ = Status::idle;
	Phase phase_ = Phase::package_header;
	nscpkg::Reason why_, scratch_;
	uint32_t length_ = 0, got_ = 0, crc_all_ = 0;
	uint32_t have_ = 0; // bytes of the current piece buffered
	uint32_t n_sections_ = 0;
	nscpkg::Section sec_{};
	nscpkg::ModuleHeader m_{};
	uint32_t sec_crc_ = 0, payload_crc_ = 0; // over the image section, and over relocs + image
	uint32_t image_at_ = 0, next_reloc_ = 0, image_crc_ = 0;
	int slot_ = -1;
	uint32_t base_ = 0;
	alignas(4) uint8_t word_[kWord];
	alignas(4) uint8_t head_[sizeof(nscpkg::PackageHeader) + nscpkg::MAX_SECTIONS * sizeof(nscpkg::Section)];
	alignas(4) uint8_t relocs_[4 * nscpkg::MAX_RELOCS];
};

} // namespace modules
