/* SPDX-License-Identifier: MIT */
/*
 * isa8888_find - which cards answer behind an IT8888 that setup.h has opened.
 * `opened`: what setup.h says is open.  With ISA8888_OPEN_PGUS the PicoGUS's
 * control port is asked too (without it a PicoGUS is found as the card it plays,
 * only not by name); with ISA8888_OPEN_VGA a sleeping VGA is also woken through
 * 102h.  Plug and Play cards answer nowhere before isa8888_pnp_setup.
 *
 * Runs on the service contract (isa8888_backend), so on the Windows driver, on
 * DOS and on the simulators.  Most checks only read.  What is written: the
 * PicoGUS's control port (select a register), the index register of a video
 * card and its cursor position (put back), the VGA enable ports when no video
 * card answers, and a Sound Blaster reset when something answers at 220h
 * (from DSP 4 on also its mixer's index register, to read which
 * DMA channel it uses).  isa8888_sb16_config writes to a Sound Blaster 16's
 * mixer.  No allocation, no globals.
 */
#ifndef ISA8888_FIND_H
#define ISA8888_FIND_H

#include "isa8888_bridge.h"
#include "isa8888_mem.h"
#include "../include/isa8888/setup.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ISA8888_PGUS_MODE_GUS  1u
#define ISA8888_PGUS_MODE_SB   5u
#define ISA8888_PGUS_MODE_NE2K 7u
const char *isa8888_pgus_mode_name(unsigned mode);
/* The mode a PicoGUS firmware string runs in, e.g. "picogus-gus v4.1.1" = GUS;
   `saved` (register 03h) when the string does not say.  The two differ after a
   change of mode, until the card's next power-on. */
unsigned isa8888_pgus_mode_now(const char *fw, unsigned saved);

enum isa8888_video_kind {
  ISA8888_VIDEO_NONE = 0,
  ISA8888_VIDEO_VGA,          /* VGA registers answer */
  ISA8888_VIDEO_COLOR,        /* a 6845 at 3D4h: CGA, Tandy or EGA type */
  ISA8888_VIDEO_MONO          /* a 6845 at 3B4h: MDA or Hercules type */
};

#define ISA8888_FOUND_AREAS 16
typedef struct isa8888_found {
  int fdc;  uint8_t fdc_msr;          /* 3F4h */
  int gus;  uint8_t gus_status;       /* a GF1 at 240h, 246h as read */
  int sb;   uint8_t sb_major, sb_minor; /* a DSP at 220h, a PicoGUS's too */
  uint8_t sb_dma;                     /* 1 or 3 as its mixer says (DSP 4 and up); 0 = not known */
  uint8_t sb_irq;                     /* 2, 5, 7 or 10 the same way; 0 = not known */
  int sb_pnp;                         /* 1 = switched on by isa8888_pnp_setup; IRQ and DMA are from there */
  int sb_cfg;                         /* enum isa8888_sb_cfg, after isa8888_sb16_config */
  int pgus; uint8_t pgus_protocol, pgus_mode; char pgus_fw[48];
  int ne2k; uint8_t ne2k_cr;          /* 300h */
  int picomem;                        /* its counter port 2A3h counts */
  int pgfx; uint8_t pgfx_ver;         /* a PicoGFX: its ID D2h at 2A0h; 2A5h as read */
  int video; int video_bios;          /* enum isa8888_video_kind; a BIOS at C0000h */
  int video_woken;                    /* it answered only after the enable ports */
  uint32_t ortec;                     /* the user named an Ortec card: its memory address (isa8888_ortec.h); never set by the search */
  isa8888_mem_area area[ISA8888_FOUND_AREAS];
  int n_areas;                        /* 0 = no ISA memory */
} isa8888_found;

enum isa8888_sb_cfg {
  ISA8888_SB_CFG_NONE = 0,    /* no Sound Blaster 16, or no mixer answers */
  ISA8888_SB_CFG_KEPT,        /* it had an IRQ and one 8-bit DMA channel */
  ISA8888_SB_CFG_SET,         /* set now */
  ISA8888_SB_CFG_FIXED,       /* it does not take the write: Plug and Play, a PicoGUS */
  ISA8888_SB_CFG_PNP          /* set by Plug and Play; its mixer may not show it */
};

/* 0 = looked at everything; -1 = an access failed: nothing more was sent. */
int isa8888_find_cards(const isa8888_backend *be, uint16_t alias, int opened, isa8888_found *f);
/* only the Sound Blaster at 220h, after something was switched on; sets sb.. in f */
int isa8888_find_sb(const isa8888_backend *be, uint16_t alias, isa8888_found *f);

/* only the PicoGUS's control port (with ISA8888_OPEN_PGUS); sets pgus.. in f */
int isa8888_find_pgus(const isa8888_backend *be, uint16_t alias, isa8888_found *f);

/*
 * A Sound Blaster 16 without IRQ and DMA jumpers (CT2230 and the like) keeps
 * both in its mixer, registers 80h and 81h, and loses them with the power: on
 * a PC, Creative's DOS or Windows driver writes them.  This does it here, after
 * isa8888_find_cards: what is missing becomes IRQ 5 and DMA 1, one valid IRQ
 * and one valid 8-bit channel stay.  With a GUS next to it, which has IRQ 5 and
 * DMA 1, it becomes IRQ 7 and DMA 3 instead, also when it had the GUS's.  A 16-bit channel (5-7) is taken out: the
 * bridge has 8-bit DMA, and with none set the card sends 16-bit sound over the
 * 8-bit channel.  Sets sb_irq, sb_dma and sb_cfg from what the card then reads.
 * 0 = done or nothing to do; -1 = an access failed.  Card idle only.
 */
int isa8888_sb16_config(const isa8888_backend *be, uint16_t alias, isa8888_found *f);

/*
 * The DMA channels these cards use, bit n = channel n; 0 = none of them uses DMA.
 * Only these should be allowed: an open DREQ line can start a transfer by itself.
 * Floppy controller: 2.  Sound card: what it says (sb_dma).  A GUS and a Sound
 * Blaster before DSP 4 cannot say, so for them it is 1, or 3 when `allowed` (the
 * channels allowed so far, chosen by hand) has 3 and not 1.
 */
uint8_t isa8888_found_channels(const isa8888_found *f, unsigned allowed);

#ifdef __cplusplus
}
#endif

#endif
