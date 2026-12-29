/* SPDX-License-Identifier: MIT */
#ifndef ISA8888_SHARE_H
#define ISA8888_SHARE_H
/* One ISA8888 that carries two cards (a backplane): a card the bridge core
   (isa8888_bridge) passes to the emulator, and a floppy controller that
   isa8888_floppy reads.  Both run on one backend, from different threads.
   This module makes two backends from it, one for each, and keeps the rules:

   - One armed DMA channel at a time.  An arm waits for its turn; the turn ends
     with the finish.  The floppy has it for one track read (0.2-0.4 s), the
     card for one upload.  Whoever waits is next.  An upload can also ask
     (arm_ready) instead of waiting in the arm: the turn after the track is
     then kept for it, for up to 50 ms, and the game runs on until then.
   - During the card's upload the floppy's port accesses wait, so only the
     bridge's own check for the end reaches the bus.
   - During the floppy's DMA the card's ports go on, at least `pace_us` apart
     (behind an ASM1083, back to back port reads during floppy DMA twice took
     about 40 ms).  Between the arm and the end of the FDC command they wait.
   - No card access lands inside an arm or a finish, and the access before
     either is a read of the FDC's MSR when the other side wrote last (driver
     rule 6).
   - Each side has its own part of the 64 KB DMA buffer: the card the start,
     the floppy the last ISA8888_SHARE_FDC_BUF bytes.
   - A stop by either side stops both.
   - Cards without DMA (an NE2000, a video card) can have a view of their own
     (isa8888_share_net), used from the thread that runs the bridge.  Their
     accesses wait for the end of the card's upload, and go on at the same pace
     as the card's during the floppy's DMA.
   - A PicoGFX (isa8888_share_gfx) has a view that a thread of its own may use.
     It is the last in line: a picture goes out in small pieces, each only when
     nobody else waits and the other cards have been quiet for a moment, but at
     the latest after 1 ms.  It waits for the end of the card's upload.

   Time the floppy side spends waiting is left out of its clock, so the
   floppy's check for slow accesses does not count it.  The same goes for the
   third card. */
#include "isa8888_bridge.h"
#ifdef __cplusplus
extern "C" {
#endif

#define ISA8888_SHARE_FDC_BUF 9216u /* 18 sectors, a whole track side */

typedef struct isa8888_share_opts {
  uint16_t fdc_base;     /* the FDC's real base port, e.g. 87F0h */
  uint32_t pace_us;      /* 0 = 20 */
  /* a plain (not recursive) mutex, valid until isa8888_share_close */
  void *lock_ctx;
  void (*lock)(void *ctx);
  void (*unlock)(void *ctx);
  /* for isa8888_share_gfx: takes the mutex when nobody waits in lock(), or
     after some time anyway.  NULL = lock */
  void (*lock_low)(void *ctx);
} isa8888_share_opts;

typedef struct isa8888_share_stats {
  uint32_t card_turns, fdc_turns;        /* DMA transfers of each side */
  uint32_t card_waits, card_wait_max_ms; /* card uploads that waited for the floppy */
  uint64_t card_wait_ms;
  uint32_t fdc_waits;                    /* floppy accesses and arms that waited for an upload */
  uint32_t card_during_fdc;              /* card port accesses while a track came in */
  uint32_t paced;                        /* ... of them held back for pace_us */
  uint32_t guard_reads;                  /* MSR reads added before an arm or a finish */
  uint32_t net_accesses, net_during_fdc; /* the third card's port accesses, and those while a track came in */
  uint32_t net_waits;                    /* ... that waited for an upload */
  uint32_t gfx_calls, gfx_during_fdc;    /* the PicoGFX's driver calls, and those while a track came in */
  uint32_t gfx_waits, gfx_wait_max_ms;   /* ... that waited for an upload, and the longest of these waits */
  uint32_t gfx_yields;                   /* ... that let the other cards go first */
  int stopped;
} isa8888_share_stats;

typedef struct isa8888_share isa8888_share;

/* `raw` is copied; its owner closes it after isa8888_share_close.  Allocates
   the DMA buffer.  0 = ok, -1 and the reason in err. */
int isa8888_share_open(isa8888_share **sh, const isa8888_backend *raw, const isa8888_share_opts *o,
                       isa8888_backend *card, isa8888_backend *fdc, char *err, size_t errlen);
/* The view of a card without DMA: ports, and memory when `raw` has it (up to
   about 1 KB per call: the others wait meanwhile; in 16-byte pieces while the
   floppy's DMA runs).  Can be made for more than one card.  No DMA.  Gone with isa8888_share_close. */
void isa8888_share_net(isa8888_share *sh, isa8888_backend *net);
/* The view of a PicoGFX: ports only, one at a time or as a batch.  From any one
   thread at a time, also while the others run.  Its clock leaves out the time
   it waits.  A call of 20 ms stops all sides.  One per share. */
void isa8888_share_gfx(isa8888_share *sh, isa8888_backend *gfx);
/* After the bridge and the floppy reader are gone. */
void isa8888_share_close(isa8888_share *sh);
void isa8888_share_get_stats(isa8888_share *sh, isa8888_share_stats *st);

#ifdef __cplusplus
}
#endif
#endif
