/* SPDX-License-Identifier: MIT */
/*
 * isa8888_find - which cards answer behind an IT8888 that setup.h has opened.
 * `fifth` is its fifth window: the PicoGUS's control port is asked only with
 * ISA8888_SETUP_PGUS (without it a PicoGUS is found as the card it plays), and
 * a VGA is switched on only with ISA8888_SETUP_VGA.
 *
 * Runs on the service contract (isa8888_backend), so on the Windows driver, on
 * DOS and on the simulators.  Most checks only read.  What is written: the
 * PicoGUS's control port (select a register), the index register of a video
 * card and its cursor position (put back), the VGA enable ports when no video
 * card answers, and a Sound Blaster reset when something answers at 220h and
 * no PicoGUS does.  No allocation, no globals.
 */
#ifndef ISA8888_FIND_H
#define ISA8888_FIND_H

#include "isa8888_bridge.h"
#include "isa8888_mem.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ISA8888_PGUS_MODE_GUS  1u
#define ISA8888_PGUS_MODE_SB   5u
#define ISA8888_PGUS_MODE_NE2K 7u
const char *isa8888_pgus_mode_name(unsigned mode);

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
  int sb;   uint8_t sb_major, sb_minor; /* a DSP at 220h; 0.0 = not asked: `pgus` says it is one */
  int pgus; uint8_t pgus_protocol, pgus_mode; char pgus_fw[48];
  int ne2k; uint8_t ne2k_cr;          /* 300h */
  int picomem;                        /* its counter port 2A3h counts */
  int video; int video_bios;          /* enum isa8888_video_kind; a BIOS at C0000h */
  int video_woken;                    /* it answered only after the enable ports */
  isa8888_mem_area area[ISA8888_FOUND_AREAS];
  int n_areas;                        /* 0 = no ISA memory */
} isa8888_found;

/* 0 = looked at everything; -1 = an access failed: nothing more was sent. */
int isa8888_find_cards(const isa8888_backend *be, uint16_t alias, int fifth, isa8888_found *f);

#ifdef __cplusplus
}
#endif

#endif
