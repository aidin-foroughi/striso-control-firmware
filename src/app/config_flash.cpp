// The board's settings page: the config sector at 0x08020000 (128 KB, ld/STM32H743xI_uf2.ld),
// read only if it can be read safely.
#include <span>

#include "ch.h"
#include "hal.h"

#include "config_table.hpp"
#include "flash_guarded.hpp"

static_assert(config_schema::kFlashSize % sizeof(ConfigParam) == 0 && config_schema::kFlashSize % flash::kWord == 0);

namespace {

// A power loss while the bootloader programs the config sector can leave a flash word with an
// uncorrectable ECC error; reading it is a bus fault (R14). The sector is read once, guarded
// (flash_guarded.hpp): a double error anywhere in it and the user's settings are not used (the
// defaults are).
bool flash_readable() {
	static int readable = -1;
	if (readable < 0) {
		readable = 1;
		uint8_t word[flash::kWord];
		for (uint32_t off = 0; off < config_schema::kFlashSize; off += flash::kWord)
			if (!flash::guarded_read(CONFIG_FLASH_ADDRESS + off, word, sizeof word, FLASH->SR1, FLASH->CCR1)) readable = 0;
	}
	return readable != 0;
}

} // namespace

std::span<const ConfigParam> settings::user_page() {
	if (!flash_readable()) return {};
	return {flash_config, config_schema::kFlashSize / sizeof(ConfigParam)};
}
