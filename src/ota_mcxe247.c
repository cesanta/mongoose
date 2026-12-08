#include "flash.h"
#include "log.h"
#include "ota.h"
#include "util.h"

#if MG_OTA == MG_OTA_MCXE247

// MCXE24XRM, chapter 32: FTFC, 4 KiB sectors, 8-byte program phrases
// Use all 1.5 MiB of program flash as two 0xc0000-byte slots
// FlexNVM remains untouched, the last sector of slot 2 is swap scratch
#define MG_MCXE247_SLOT_SIZE 0xc0000U
#define MG_MCXE247_SECTOR_SIZE 0x1000U
#define MG_MCXE247_ALIGN 8U
#define MG_MCXE247_FSTAT (*(volatile uint8_t *) 0x40020000U)
#define MG_MCXE247_FCCOB(n) MG_REG(0x40020004U + (n) * 4U)
#define MG_MCXE247_CACHE 0xe0082000U     // LMEM_PCCCR
#define MG_MCXE247_PREFETCH 0x40001400U  // MSCM_OCMDR0
#define MG_MCXE247_PMSTAT 0x4007e014U    // SMC_PMSTAT

static bool mg_mcxe247_write(void *, const void *, size_t);
static bool mg_mcxe247_swap(void);

static struct mg_flash s_mg_flash_mcxe247 = {
    .start = (void *) 0,
    .size = 2U * MG_MCXE247_SLOT_SIZE,
    .secsz = MG_MCXE247_SECTOR_SIZE,
    .align = MG_MCXE247_ALIGN,
    .read_fn = mg_flash_read_xip,
    .write_fn = mg_mcxe247_write,
    .swap_fn = mg_mcxe247_swap,
};

static bool s_flash_irq_disabled;

MG_IRAM static bool mcxe247_command(uint32_t command, uint32_t addr) {
  while ((MG_MCXE247_FSTAT & 0x80U) == 0) (void) 0;  // CCIF
  MG_MCXE247_FSTAT = 0x70U;  // Clear RDCOLERR, ACCERR, FPVIOL (W1C)
  MG_MCXE247_FCCOB(0) = command << 24 | addr;
  MG_DSB();
  MG_MCXE247_FSTAT = 0x80U;  // Launch command by clearing CCIF
  while ((MG_MCXE247_FSTAT & 0x80U) == 0) (void) 0;
  return (MG_MCXE247_FSTAT & 0x71U) == 0;  // Errors, including MGSTAT0
}

MG_IRAM static bool mg_mcxe247_write(void *addr, const void *buf, size_t len) {
  uintptr_t dst = (uintptr_t) addr;
  const volatile uint8_t *src = (const volatile uint8_t *) buf;
  uint32_t prefetch;
  bool ok = true;
  if (dst >= 2U * MG_MCXE247_SLOT_SIZE ||
      len > 2U * MG_MCXE247_SLOT_SIZE - dst || dst % MG_MCXE247_ALIGN != 0 ||
      len % MG_MCXE247_ALIGN != 0) {
    return false;
  }
  if (len == 0) return true;
  if (MG_REG(MG_MCXE247_PMSTAT) != 1) return false;  // FTFC unavailable in HSRUN/VLPR
  MG_ARM_DISABLE_IRQ();
  MG_REG(0x40065080U) |= MG_BIT(30);  // PCC_FTFC: clock gate enable
  while ((MG_MCXE247_FSTAT & 0x80U) == 0) (void) 0;
  prefetch = MG_REG(MG_MCXE247_PREFETCH);
  MG_REG(MG_MCXE247_PREFETCH) = prefetch | 0x30U;  // Disable/clear speculation buffer
  MG_DSB();
  ok = (MG_REG(MG_MCXE247_PREFETCH) & 0x30U) == 0x30U;  // May be write-locked
  while (len > 0 && ok) {
    if (dst % MG_MCXE247_SECTOR_SIZE == 0) {
      ok = mcxe247_command(0x09U, (uint32_t) dst);  // Erase sector
      if (!ok) break;
    }
    // Load the source before launching FTFC, even for flash-to-flash copies
    // FCCOB words have the same byte order as the SDK's FTFC phrase driver
    for (size_t i = 0; i < 2; i++) {
      uint32_t word = 0;
      for (size_t j = 0; j < 4; j++) {
        word |= (uint32_t) src[i * 4 + j] << (j * 8);
      }
      MG_MCXE247_FCCOB(i + 1) = word;
    }
    ok = mcxe247_command(0x07U, (uint32_t) dst);  // Program phrase
    dst += MG_MCXE247_ALIGN;
    src += MG_MCXE247_ALIGN;
    len -= MG_MCXE247_ALIGN;
  }
  // Invalidate stale flash lines before any CRC, source reads or code fetches
  MG_REG(MG_MCXE247_PREFETCH) = prefetch;
  MG_DSB();
  if (!s_flash_irq_disabled) MG_ARM_ENABLE_IRQ();
  return ok;
}

MG_IRAM static void single_bank_swap(char *p1, char *p2, size_t s, size_t ss) {
  char *scratch = p2 + s;
  for (size_t ofs = 0; ofs < s; ofs += ss) {
    MG_OTA_ROLLBACK_TIMER_FEED();
    mg_mcxe247_write(scratch, p1 + ofs, ss);
    MG_OTA_ROLLBACK_TIMER_FEED();
    mg_mcxe247_write(p1 + ofs, p2 + ofs, ss);
    MG_OTA_ROLLBACK_TIMER_FEED();
    mg_mcxe247_write(p2 + ofs, scratch, ss);
  }
  *(volatile unsigned long *) 0xe000ed0c = 0x5fa0004;
}

MG_IRAM static bool mg_mcxe247_swap(void) {
  size_t ss = s_mg_flash_mcxe247.secsz;
  char *p1 = (char *) s_mg_flash_mcxe247.start;
  char *p2 = p1 + s_mg_flash_mcxe247.size / 2;
  size_t s = s_mg_flash_mcxe247.size / 2 - ss;
  if (MG_REG(MG_MCXE247_PMSTAT) != 1) return false;
  MG_INFO(("Swapping partitions, %u bytes. Do NOT power off", (unsigned) s));
  MG_OTA_ROLLBACK_TIMER_FEED();
  mg_log_level = MG_LL_NONE;
  s_flash_irq_disabled = true;
  MG_ARM_DISABLE_IRQ();
  single_bank_swap(p1, p2, s, ss);
  return true;  // Unreachable
}

bool mg_ota_begin(size_t new_firmware_size) {
  size_t max = MG_MCXE247_SLOT_SIZE - MG_MCXE247_SECTOR_SIZE;
  if (new_firmware_size == 0 || new_firmware_size > max) {
    MG_ERROR(
        ("Firmware %lu too big or empty, max %lu", new_firmware_size, max));
    return false;
  }
  if (MG_REG(MG_MCXE247_PMSTAT) != 1) {
    MG_ERROR(("MCXE247 OTA requires RUN mode"));
    return false;
  }
  return mg_ota_flash_begin(new_firmware_size, &s_mg_flash_mcxe247);
}

bool mg_ota_write(const void *buf, size_t len) {
  return mg_ota_flash_write(buf, len, &s_mg_flash_mcxe247);
}

bool mg_ota_end(void) {
  return mg_ota_flash_end(&s_mg_flash_mcxe247);
}

struct mg_flash *mg_flash = &s_mg_flash_mcxe247;
#endif
