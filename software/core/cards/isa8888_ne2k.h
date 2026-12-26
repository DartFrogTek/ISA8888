/* SPDX-License-Identifier: MIT */
/*
 * isa8888_ne2k - is an NE2000 there and does it work: reset, station address
 * from its PROM, a test of its buffer RAM.  The sequence of dev_ne2k_prom.ps1
 * (-Ram), proven on an Edimax EN-2000PXA behind the IT8888.
 *
 * Port I/O only.  No ISA DMA, no interrupt, and nothing goes on the wire: the
 * chip stays in internal loopback and is left stopped.  A read goes between
 * any two writes and the last access is a read (rule 6).  No allocation, no
 * globals; builds as 16-bit DOS code.
 */
#ifndef ISA8888_NE2K_H
#define ISA8888_NE2K_H

#include "isa8888_bridge.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct isa8888_ne2k {
  uint8_t cr;                 /* 00h as found; FFh = nothing there */
  uint8_t id0, id1;           /* 0Ah, 0Bh: 50h 70h = Realtek RTL8019 */
  int reset_ok;               /* ISR bit 7 came within 500 ms */
  uint8_t prom[32];
  int doubled;                /* every PROM byte twice: a 16-bit card */
  uint8_t mac[6];
  uint8_t sig[2];             /* 57h 57h = NE2000, 42h 42h = one in an 8-bit slot */
  int slot8;                  /* byte transfers and 8 KB of buffer RAM */
  unsigned words, words_bad;  /* the RAM test */
} isa8888_ne2k;

/* `base` is the card's base as the bus sees it (8300h).  Both return 0 = good,
   1 = the card does not do what an NE2000 does, -1 = an access failed: nothing
   more was sent. */
int isa8888_ne2k_probe(const isa8888_backend *be, uint16_t base, isa8888_ne2k *n);
/* After a good probe: 16 words at three places, two patterns. */
int isa8888_ne2k_ram_test(const isa8888_backend *be, uint16_t base, isa8888_ne2k *n);
/* After that: 16 words that depend on `seq` to one of 64 places and back, about
   100 accesses.  Counts in n->words and n->words_bad too.  1 = a wrong word. */
int isa8888_ne2k_ram_turn(const isa8888_backend *be, uint16_t base, isa8888_ne2k *n, uint32_t seq);

#ifdef __cplusplus
}
#endif
#endif
