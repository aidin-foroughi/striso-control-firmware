// What src/app/bank2_flash.cpp takes from ChibiOS and CMSIS, on the PC: FLASH's registers, the
// system clock, sleeping and the caches go to the controller model (../flash_model.hpp). The bit
// definitions are stm32h743xx.h's.
#pragma once

#include <cstdint>

#include "flash_model.hpp"

struct FLASH_TypeDef {
	fm::Reg KEYR1{fm::KEYR1}, CR1{fm::CR1}, SR1{fm::SR1}, CCR1{fm::CCR1}, OPTKEYR{fm::OPTKEYR}, OPTCR{fm::OPTCR};
	fm::Reg OPTSR_CUR{fm::OPTSR_CUR};
	fm::Reg KEYR2{fm::KEYR2}, CR2{fm::CR2}, SR2{fm::SR2}, CCR2{fm::CCR2};
	fm::Reg PRAR_CUR2{fm::PRAR_CUR2}, SCAR_CUR2{fm::SCAR_CUR2}, WPSN_CUR2{fm::WPSN_CUR2};
};
inline FLASH_TypeDef flash_registers;
#define FLASH (&flash_registers)

#define FLASH_CR_LOCK (1u << 0)
#define FLASH_CR_PG (1u << 1)
#define FLASH_CR_SER (1u << 2)
#define FLASH_CR_BER (1u << 3)
#define FLASH_CR_PSIZE (3u << 4)
#define FLASH_CR_PSIZE_1 (2u << 4)
#define FLASH_CR_START (1u << 7)
#define FLASH_CR_SNB_Pos 8u
#define FLASH_CR_SNB (7u << 8)
#define FLASH_SR_BSY (1u << 0)
#define FLASH_SR_WBNE (1u << 1)
#define FLASH_SR_QW (1u << 2)
#define FLASH_SR_WRPERR (1u << 17)
#define FLASH_SR_PGSERR (1u << 18)
#define FLASH_SR_STRBERR (1u << 19)
#define FLASH_SR_INCERR (1u << 21)
#define FLASH_SR_OPERR (1u << 22)
#define FLASH_SR_SNECCERR (1u << 25)
#define FLASH_SR_DBECCERR (1u << 26)
#define FLASH_CCR_CLR_EOP (1u << 16)
#define FLASH_CCR_CLR_WRPERR (1u << 17)
#define FLASH_CCR_CLR_PGSERR (1u << 18)
#define FLASH_CCR_CLR_STRBERR (1u << 19)
#define FLASH_CCR_CLR_INCERR (1u << 21)
#define FLASH_CCR_CLR_OPERR (1u << 22)
#define FLASH_CCR_CLR_RDPERR (1u << 23)
#define FLASH_CCR_CLR_RDSERR (1u << 24)
#define FLASH_CCR_CLR_SNECCERR (1u << 25)
#define FLASH_CCR_CLR_DBECCERR (1u << 26)
#define FLASH_CCR_CLR_CRCEND (1u << 27)
#define FLASH_CCR_CLR_CRCRDERR (1u << 28)
#define FLASH_OPTSR_SWAP_BANK_OPT (1u << 31)

// CMSIS: the bus-fault masking read() uses, barriers, the caches
struct SCB_Type {
	uint32_t CCR;
};
inline SCB_Type scb_registers;
#define SCB (&scb_registers)
#define SCB_CCR_BFHFNMIGN_Msk (1u << 8)
inline int faultmask_sets = 0; // (the times FAULTMASK was set: a guarded read sets it once a flash word)
inline void __set_FAULTMASK(uint32_t on) { faultmask_sets += on != 0; }
inline void __DSB() {}
inline void __ISB() {}
inline void SCB_InvalidateDCache_by_Addr(void* addr, int32_t bytes) { fm::dcache_invalidate(reinterpret_cast<uintptr_t>(addr), bytes); }
inline void SCB_InvalidateICache() { fm::icache_invalidate(); }

// ChibiOS: the 2 kHz system tick (the board's), sleeping, the kernel lock
using systime_t = uint32_t;
using sysinterval_t = uint32_t;
#define TIME_MS2I(ms) (static_cast<sysinterval_t>((ms)*2u))
#define TIME_I2MS(i) (static_cast<uint32_t>((static_cast<uint64_t>(i) * 1000u + 1999u) / 2000u))
inline systime_t chVTGetSystemTimeX() { return static_cast<systime_t>(fm::now_us() / 500u); }
inline sysinterval_t chVTTimeElapsedSinceX(systime_t start) { return chVTGetSystemTimeX() - start; }
inline void chThdSleepMilliseconds(uint32_t ms) { fm::advance_us(1000u * static_cast<uint64_t>(ms)); }
inline void chSysLock() {}
inline void chSysUnlock() {}
