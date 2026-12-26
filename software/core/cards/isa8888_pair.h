/* SPDX-License-Identifier: MIT */
#ifndef ISA8888_PAIR_H
#define ISA8888_PAIR_H
/* Two sound cards on one ISA8888 (a backplane): a Sound Blaster and a Gravis
   Ultrasound, each with a bridge (isa8888_bridge) of its own.  This module
   makes two backends from the open one.  Both bridges run on one thread.

   The IT8888 driver has one armed DMA channel and one buffer, and a Sound
   Blaster session keeps its channel armed from its first sound to the end
   (the session ring).  So:

   - Before that the UltraSound uploads by DMA as it does alone.
   - While the ring is armed its uploads go byte by byte (be.dma_busy), and
     every write of its bridge is followed by a read of the card's IRQ status
     (base+6, no side effect), at least `pace_us` after the last access: no two
     card writes come back to back during DMA.
   - Reads of the UltraSound's base port do not go to the card while the Sound
     Blaster's DMA runs: the port says nothing, programs read it only to wait.
     The next access comes at least 1 us later for each of them, as on ISA.
   - While it runs, a voice's frequency (register 01h) goes to the card only
     when it changes.  Doom's music code writes it again for every voice in every
     tick, about 7 in 10 of all accesses, and had no time left for its effects.
     Nothing in the GF1 changes this register but the program.  Voice and
     register selects wait for the access that needs them.
   - An arm or a finish of either side has a card read as the access before it
     (driver rule 6), also when the other card was written last.
   - A stop by either side stops both. */
#include "isa8888_bridge.h"
#ifdef __cplusplus
extern "C" {
#endif

typedef struct isa8888_pair_stats {
  uint32_t gus_uploads;     /* UltraSound uploads by DMA */
  uint32_t gus_during_sb;   /* UltraSound port accesses while the Sound Blaster's DMA ran */
  uint32_t gus_writes_during_sb;
  uint32_t paced;           /* ... of all of them held back for pace_us */
  uint32_t ww_during_sb;    /* card writes right after a card write while the Sound Blaster's DMA ran (must be 0) */
  uint32_t guard_reads;     /* reads added before an arm or a finish */
  uint32_t empty_reads;     /* reads of the UltraSound's base port kept off the bus */
  uint32_t same_freq;       /* frequency writes with the value the voice had, kept off the bus */
  int stopped;
} isa8888_pair_stats;

typedef struct isa8888_pair isa8888_pair;

/* `raw` is copied; its owner closes it after isa8888_pair_close.  gus_base is
   the UltraSound's real base port, e.g. 8240h.  pace_us 0 = 20.
   0 = ok; -1: `raw` has no DMA, or no memory. */
int isa8888_pair_open(isa8888_pair **p, const isa8888_backend *raw, uint16_t gus_base, uint32_t pace_us,
                      isa8888_backend *sb, isa8888_backend *gus);
/* 1 while the Sound Blaster's DMA runs. */
int isa8888_pair_sb_runs(const isa8888_pair *p);
/* After both bridges are gone. */
void isa8888_pair_close(isa8888_pair *p);
void isa8888_pair_get_stats(const isa8888_pair *p, isa8888_pair_stats *st);

#ifdef __cplusplus
}
#endif
#endif
