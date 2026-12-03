#include "flash.h"

// Read function for memory-mapped (XIP) flash, usable as mg_flash read_fn
bool mg_flash_read_xip(void *addr, void *buf, size_t len) {
  memmove(buf, addr, len);
  return true;
}
