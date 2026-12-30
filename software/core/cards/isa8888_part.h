/* SPDX-License-Identifier: MIT */
/* The first partition DOS can use, from sector 0 of a hard disk; for isa8888_scsi_disk.c and
   the IDE drivers.  Static: it goes where the file that includes it goes. */
#ifndef ISA8888_PART_H
#define ISA8888_PART_H
#include <stdint.h>

static uint32_t part_get32(const uint8_t *p) { return (uint32_t)p[3] << 24 | (uint32_t)p[2] << 16 | (uint32_t)p[1] << 8 | p[0]; }

/* 1 = found (*first, *size, *type), 0 = a partition table without one, 2 = this is a boot
   sector itself (no table) */
static int isa8888_part_find(const uint8_t *mbr, uint32_t *first, uint32_t *size, uint8_t *type)
{
  int i;
  *first = *size = 0;
  *type = 0;
  if (mbr[510] != 0x55 || mbr[511] != 0xAA) return 0;
  /* a boot sector: a jump, 512-byte sectors, 1 or 2 file tables, a hard disk's media byte */
  if ((mbr[0] == 0xEB || mbr[0] == 0xE9) && !mbr[11] && mbr[12] == 2 && (mbr[16] == 1 || mbr[16] == 2) && mbr[21] == 0xF8) return 2;
  for (i = 0; i < 4; ++i) {
    const uint8_t *p = mbr + 446 + 16 * i;
    uint8_t t = p[4];
    if (!t) continue;
    if (!*type) *type = t;                  /* what is there, for a message */
    if (t != 1 && t != 4 && t != 6 && t != 0x0E) continue;
    *type = t;
    *first = part_get32(p + 8);
    *size = part_get32(p + 12);
    if (*first && *size) return 1;
  }
  return 0;
}
#endif
