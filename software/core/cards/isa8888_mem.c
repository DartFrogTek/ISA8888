/* SPDX-License-Identifier: MIT */
/* Memory on the ISA bus.  See isa8888_mem.h. */
#include "isa8888_mem.h"

#include <string.h>

#define CHUNK 1024u

static void add_area(isa8888_mem_area *areas, int max, int *count, const isa8888_mem_area *a)
{
  isa8888_mem_area *p = *count ? &areas[*count - 1] : NULL;
  if (p && (*count >= max || (p->kind == a->kind && a->kind != ISA8888_MEM_ROM))) {
    p->last = a->last;
    return;
  }
  areas[(*count)++] = *a;
}

int isa8888_mem_scan(const isa8888_backend *be, uint32_t first, uint32_t last,
                     isa8888_mem_area *areas, int max)
{
  uint8_t b[ISA8888_MEM_STEP];
  uint32_t at = first;
  int count = 0;
  if (!be->mem_read || max < 1 || first > last || (first % ISA8888_MEM_STEP) != 0 ||
      ((last + 1u) % ISA8888_MEM_STEP) != 0)
    return -1;
  while (at <= last) {
    isa8888_mem_area a;
    unsigned i;
    memset(&a, 0, sizeof(a));
    a.first = at;
    a.last = at + ISA8888_MEM_STEP - 1u;
    if (be->mem_read(be->ctx, at, 1, b, ISA8888_MEM_STEP) != 0)
      return -1;
    for (i = 0; i < ISA8888_MEM_STEP && b[i] == 0xFFu; ++i) {}
    a.kind = i < ISA8888_MEM_STEP ? ISA8888_MEM_DATA : ISA8888_MEM_EMPTY;
    if (b[0] == 0x55u && b[1] == 0xAAu && b[2] != 0 && b[2] * 512u <= last - at + 1u) {
      uint32_t left = b[2] * 512u, sum = 0, pos = at;
      a.kind = ISA8888_MEM_ROM;
      a.rom_bytes = left;
      for (;;) {
        uint32_t n = left < ISA8888_MEM_STEP ? left : ISA8888_MEM_STEP;
        for (i = 0; i < n; ++i)
          sum += b[i];
        a.last = pos + ISA8888_MEM_STEP - 1u;
        left -= n;
        pos += ISA8888_MEM_STEP;
        if (!left)
          break;
        if (be->mem_read(be->ctx, pos, 1, b, ISA8888_MEM_STEP) != 0)
          return -1;
      }
      a.rom_sum_ok = (sum & 0xFFu) == 0;
    }
    add_area(areas, max, &count, &a);
    at = a.last + 1u;
  }
  return count;
}

/* The last pattern is different at every address, so a stuck or missing
   address line shows. */
static uint8_t pattern(unsigned k, uint32_t addr)
{
  static const uint8_t fixed[4] = { 0x55, 0xAA, 0x00, 0xFF };
  return k < 4 ? fixed[k] : (uint8_t)(addr ^ (addr >> 7) ^ (addr >> 13) ^ 0x5Au);
}

int isa8888_mem_ram_test(const isa8888_backend *be, uint32_t addr, uint32_t n, unsigned width,
                         uint8_t *save, isa8888_mem_test *t)
{
  uint8_t b[CHUNK];
  uint32_t at, k, i, m;
  int failed = 0;
  memset(t, 0, sizeof(*t));
  if (!be->mem_read || !be->mem_write || !n || (width != 1 && width != 2 && width != 4) ||
      ((addr | n) & (width - 1u)) != 0)
    return -1;
  if (be->mem_read(be->ctx, addr, width, save, n) != 0)
    return -1;
  /* each pattern over the whole area before any of it is read back: two
     addresses that reach the same byte show */
  for (k = 0; k < 5 && !failed; ++k) {
    for (at = 0; at < n && !failed; at += m) {
      m = n - at < CHUNK ? n - at : CHUNK;
      for (i = 0; i < m; ++i)
        b[i] = pattern(k, addr + at + i);
      failed = be->mem_write(be->ctx, addr + at, width, b, m) != 0;
    }
    for (at = 0; at < n && !failed; at += m) {
      m = n - at < CHUNK ? n - at : CHUNK;
      failed = be->mem_read(be->ctx, addr + at, width, b, m) != 0;
      for (i = 0; i < m && !failed; ++i)
        if (b[i] != pattern(k, addr + at + i) && t->bad++ == 0) {
          t->first_bad = addr + at + i;
          t->wrote = pattern(k, addr + at + i);
          t->read = b[i];
        }
    }
  }
  if (failed || be->mem_write(be->ctx, addr, width, save, n) != 0)
    return -1;
  t->restored = 1;
  for (at = 0; at < n; at += m) {
    m = n - at < CHUNK ? n - at : CHUNK;
    if (be->mem_read(be->ctx, addr + at, width, b, m) != 0) {
      t->restored = 0;
      return -1;
    }
    if (memcmp(save + at, b, m) != 0)
      t->restored = 0;
  }
  t->tested = n;
  return t->bad || !t->restored;
}
