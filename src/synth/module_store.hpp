// The engine-module slots (research/board_engine_modules.md §2, §4): installing a package (.awvapkg)
// streamed over the console into a slot, listing and erasing slots, and the checks that decide
// whether a slot's module may run. The same code on the board and on the virtual board; only the
// storage differs (Storage: on the board 15 slots, three in each of bank 2's sectors 2..6, through
// bank2_flash; on Virtual a file) and the image each takes (Target: the board's armv7em image,
// relocated into its slot as it is programmed; the PC's DLL / dylib / so, stored as it is).
//
// A slot shares its flash sector, the unit of erasing, with the others of its sector (the board's
// research/board_slot_layout.md: 43,680 bytes, three to a 128 KB sector). Erasing one (an install
// over it, Stcz) keeps the others: their bytes are copied into a staging buffer (EraseGuard: on the
// board the synth's bulk arena, the engines held silent meanwhile), the sector is erased, and they
// are programmed back as they were, word by word in order (each one's header, at its end, last). A
// power cut in between can lose them; a slot left without its header lists as partial, as after
// any interrupted install.
//
// A slot (Storage::slot_bytes() long, flash discipline: erased bytes are 0xff, a 32-byte word is
// programmed once):
//   [0, image_size)              the image, as it runs (relocated to the slot's base on the board)
//   [S - 320, S - 288)           the fault mark (a word programmed after the module faulted:
//                                module_fault.hpp)
//   [S - 288, S - 256)           the record: 'NSCS', the base it was relocated to, its size, its crc
//   [S - 256, S)                 the package's module header, programmed last
// The header goes in last, after the image is read back and its crc checked: a slot with a valid
// header is a whole module by construction, and an interrupted install leaves no header (the slot
// lists as "partial" and the next install there erases it).
//
// Install: Installer::begin(length, guard), then feed() the package's bytes as they come, then, once
// feed() says verified, commit(). The image is received into the guard's buffer (the synth held
// meanwhile), not into a slot: nothing is erased before every check of the package has passed, the
// crcs of its image at its end too, so a damaged package leaves the slots as they were. commit()
// then erases the slot (the one holding the same engine, replaced; else the first empty one) and
// programs the image into it. Nothing here allocates; the board's buffers are static.
#pragma once

#include <stddef.h>
#include <stdint.h>

#include "nsc/package.h"

namespace modules {

constexpr int kSlots = 15;                                           // the board's: 3 in each of bank 2's sectors 2..6
constexpr uint32_t kWord = 32;                                       // a flash word: the unit of programming
constexpr uint32_t kHeaderAt = 256, kRecordAt = 288, kFaultAt = 320; // from the slot's end
constexpr uint32_t kRecordMagic = 0x5343534eu;                       // "NSCS"

// slots are numbered 0..kSlots-1
[[nodiscard]] constexpr bool valid_slot(int k) { return k >= 0 && k < kSlots; }

struct SlotInfo;
class Storage;
const SlotInfo& inspect(Storage& s, int slot, const nscpkg::Target& t);

// Where slots live. The arguments are checked here, once, for every storage (a slot that exists,
// a whole flash word or a range inside it, a sector of the slots'): a storage's own do_ functions
// take checked ones only. Every write passes here too, so the store's one cache is kept here:
// each slot's image crc as inspect() last checked it (a whole image's crc, 2-3 ms on the board),
// forgotten whenever the slot is written.
class Storage {
public:
	virtual uint32_t slot_bytes() const = 0;
	// the address the slot's image runs at (the board: its flash address, which the image is
	// relocated to); 0 where the image isn't run in place (Virtual: the OS loads it)
	virtual uint32_t base(int slot) const = 0;
	// the slots of one erase unit (the board: 3 to a sector); a slot's sector is slot / this
	virtual int slots_per_sector() const = 0;

	// every slot of the sector; false: failed
	bool erase_sector(int sector) {
		if (sector < 0 || sector >= kSlots / slots_per_sector()) return false;
		for (int k = sector * slots_per_sector(); k < (sector + 1) * slots_per_sector(); k++) checked_[k] = {};
		return do_erase_sector(sector);
	}
	// kWord bytes at offset (a multiple of kWord), onto erased flash
	bool program(int slot, uint32_t offset, const uint8_t* word) {
		if (!valid_slot(slot) || offset % kWord != 0 || offset > slot_bytes() - kWord) return false;
		checked_[slot] = {};
		return do_program(slot, offset, word);
	}
	// false: no such range, or unreadable (ECC)
	bool read(int slot, uint32_t offset, void* out, uint32_t n) {
		return valid_slot(slot) && offset <= slot_bytes() && n <= slot_bytes() - offset && do_read(slot, offset, out, n);
	}

protected:
	~Storage() = default;

private:
	friend const SlotInfo& inspect(Storage& s, int slot, const nscpkg::Target& t);
	// the image's crc checked against the record whose own crc is record_crc: ok or not
	struct Checked {
		bool valid = false, ok = false;
		uint32_t record_crc = 0;
	};
	Checked checked_[kSlots]{};

	virtual bool do_erase_sector(int sector) = 0;
	virtual bool do_program(int slot, uint32_t offset, const uint8_t* word) = 0;
	virtual bool do_read(int slot, uint32_t offset, void* out, uint32_t n) = 0;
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
	uint32_t kind; // FaultKind
	uint32_t reserved[4];
};
static_assert(sizeof(FaultMark) == kWord, "a fault mark is one flash word");
constexpr uint32_t kFaultMagic = 0x544c4146u; // "FALT"

// what a module's fault was (module_fault.hpp): the Cortex-M7 exception its CFSR names, or a call
// that never returned
enum class FaultKind : uint32_t { hardfault = 1,
	memmanage = 2,
	busfault = 3,
	usagefault = 4,
	hang = 5 };
// its name, as Stco and Stce show it ("fault" for a value that is none of them)
const char* fault_name(uint32_t kind);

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
	bool faulted = false;          // it faulted when it ran: marked in its flash, or this boot's
	uint32_t pc = 0, cfsr = 0;     // (faulted)
	uint32_t kind = 0;             // (faulted) FaultKind
};

// a slot's state, every check of research/board_engine_modules.md §4.4 (the header, the ABI and
// architecture, the limits, the image's crc as stored, the fault mark). In the store's own buffer
// (off the board's 1 KB main stack, which runs the console): the next inspect() overwrites it.
const SlotInfo& inspect(Storage& s, int slot, const nscpkg::Target& t);

// What an erase and an install need from the rest of the firmware: that no code runs from a slot's
// sector while it is erased and programmed back, nor from the erased slot after it (its module is
// gone), and a buffer: an install's image while it comes, the slots that share the erased one's
// sector ((slots_per_sector - 1) x slot_bytes; 0 with one slot to a sector).
class EraseGuard {
public:
	// no engine runs from now until release(), and the buffer, bytes long, is the caller's
	// (nullptr: refused, nothing held)
	virtual uint8_t* hold(uint32_t bytes) = 0;
	// slot's module is gone or no longer whole (held: an erase took it, or left it part restored):
	// its engine never runs again
	virtual void retire(int slot) = 0;
	// the engines run again (done or failed)
	virtual void release() = 0;

protected:
	~EraseGuard() = default;
};

// What an erase did: erased, the sector's erase was done (false: no such slot, refused by the guard,
// or the erase refused by the flash or failed part way); lost, the neighbours (bit k: slot k) that
// are gone or no longer whole, retired (an erase done or not: what is read back after it counts).
struct Erased {
	bool erased = false;
	uint32_t lost = 0;
};

// erase slot k, the other slots of its sector kept (staged, programmed back). Whatever happened,
// the flash is read back after it: only a module that is gone or no longer whole is retired (a
// refused erase retires nothing). A neighbour that can't be programmed back whole never gets its
// header back (it lists as partial); one that couldn't be staged (a word that doesn't read, so it
// was disabled already: "flash error") is erased with the sector (it lists as empty).
Erased erase_slot(Storage& s, int slot, EraseGuard& guard, const nscpkg::Target& t);

// mark slot k faulted (the fault handler's record of the module that was running: one flash word
// of its trailer, programmed once onto erased flash): it lists as disabled until it is reinstalled
bool mark_faulted(Storage& s, int slot, uint32_t pc, uint32_t cfsr, uint32_t kind);

// The fault the last reset was for (module_fault.hpp take_record, at boot): its slot is disabled
// this boot ("faulted (<kind>, pc .., cfsr ..)") whether or not its mark can be written, and the
// loader marks it in the slot's flash (mark_noted_fault, once). Erasing the slot (an install over
// it, Stcz) forgets it.
struct NotedFault {
	int slot = -1; // -1: none
	uint32_t kind = 0, pc = 0, cfsr = 0;
	bool marked = false; // its mark is in the slot's flash (mark_noted_fault, or marked already)
};
void note_fault(int slot, uint32_t kind, uint32_t pc, uint32_t cfsr);
const NotedFault& noted_fault();
// the noted fault marked in its slot's flash; false: nothing noted, or not written (the bank-2
// writes off, a flash error: the slot is then disabled for this boot only)
bool mark_noted_fault(Storage& s);

// v as 0x and eight hex digits
nscpkg::Reason& hex(nscpkg::Reason& r, uint32_t v);

// The installer: one package streamed in, in pieces of any size.
class Installer {
public:
	enum class Status : uint8_t { idle,
		running,
		verified, // every byte came and was checked: commit() writes it into its slot
		done,
		failed };

	Installer(Storage& s, const nscpkg::Target& t) :
	    s_(s), t_(t) {}

	// a package of length bytes is coming; guard: for erasing the slot it goes into (erase_slot);
	// false (reason()) when one can't be taken
	bool begin(uint32_t length, EraseGuard& guard);
	// the package's next bytes; returns the status after them
	Status feed(const uint8_t* p, uint32_t n);
	// the verified package into its slot (slot() says which, from verified on): done or failed
	Status commit();
	// a stalled upload: the install is abandoned (no slot touched)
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
	int pick_slot();   // the slot it goes into
	bool write_slot(); // erase it, the image (relocated), read back, record, header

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
	EraseGuard* guard_ = nullptr;
	uint8_t* held_ = nullptr; // the guard's buffer (held): the image, then the erase's staging
	alignas(4) uint8_t head_[sizeof(nscpkg::PackageHeader) + nscpkg::MAX_SECTIONS * sizeof(nscpkg::Section)];
	alignas(4) uint8_t relocs_[4 * nscpkg::MAX_RELOCS];
};

} // namespace modules
