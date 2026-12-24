/* SPDX-License-Identifier: MIT */
/*
 * isa8888_mem - what sits in memory on the ISA bus: card BIOS ROMs, card RAM,
 * nothing.  For VGA cards, the PicoMEM and other cards with memory or a BIOS.
 *
 * Runs on the service contract (isa8888_backend mem_read / mem_write), so on
 * the driver and on the simulator.  No allocation, no globals.
 */
#ifndef ISA8888_MEM_H
#define ISA8888_MEM_H

#include "isa8888_bridge.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ISA8888_MEM_STEP 2048u /* option ROMs start on 2 KB boundaries */

enum isa8888_mem_kind {
  ISA8888_MEM_EMPTY = 0, /* reads FFh everywhere: nothing there, or memory full of FFh */
  ISA8888_MEM_DATA = 1,  /* something answers */
  ISA8888_MEM_ROM = 2    /* 55h AAh and a length: a card BIOS */
};

typedef struct isa8888_mem_area {
  uint32_t first, last;
  int kind;              /* enum isa8888_mem_kind */
  uint32_t rom_bytes;    /* ROM: its length by its own header */
  int rom_sum_ok;        /* ROM: all its bytes add up to 0 */
} isa8888_mem_area;

/* Reads first..last (2 KB boundaries, ISA addresses) byte by byte and lists
   what it finds, neighbours of one kind joined.  Reads only.  Returns the
   number of areas (at most max; the last one then takes the rest), -1 = an
   access failed. */
int isa8888_mem_scan(const isa8888_backend *be, uint32_t first, uint32_t last,
                     isa8888_mem_area *areas, int max);

typedef struct isa8888_mem_test {
  uint32_t tested;       /* bytes */
  uint32_t bad;          /* bytes that read back wrong, over all patterns */
  uint32_t first_bad;    /* the first one, */
  uint8_t wrote, read;   /* ... and what it was */
  int restored;          /* the old contents are back */
} isa8888_mem_test;

/* Writes patterns to addr..addr+n-1 with accesses of `width` bytes, reads them
   back and puts the old contents back.  save: n bytes of room for them.  Only for RAM: a write can switch
   something on another kind of card.  0 = every byte right, 1 = bad bytes,
   -1 = an access failed (nothing more was sent). */
int isa8888_mem_ram_test(const isa8888_backend *be, uint32_t addr, uint32_t n, unsigned width,
                         uint8_t *save, isa8888_mem_test *t);

#ifdef __cplusplus
}
#endif

#endif
