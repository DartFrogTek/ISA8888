/* SPDX-License-Identifier: MIT */
/*
 * setup - one setup per boot for every card behind one IT8888: which port
 * windows it opens, in which order the steps run, and whether a boot has had
 * it already.
 *
 * The IT8888 is set up once after power-on: a second default init in one boot
 * froze the PC (2026-12-11), and no window may change once a card has been
 * used.  So everything is opened at the start, whichever cards are fitted:
 *
 *   ISA ports          host ports (block 8000h)     cards
 *   200h-27Fh          8200h-827Fh                  Sound Blaster 220h, GUS 240h
 *   300h-37Fh          8300h-837Fh                  NE2000 300h, GUS 340h
 *   380h-3FFh          8780h-87FFh (10-bit alias)   AdLib 388h, video 3B0h-3DFh, floppy 3F0h
 *   280h-2FFh, 46E8h   8680h-86FFh (10-bit alias)   PicoMEM 2A0h, VGA enable
 *   the fifth, one of:
 *     100h-107h        8500h-8507h (10-bit alias)   VGA 102h (ISA8888_SETUP_VGA)
 *     1D0h-1D3h        85D0h-85D3h (10-bit alias)   PicoGUS control (ISA8888_SETUP_PGUS)
 *
 * A window has at most 128 ports (data sheet, cfg 58h-6Ch bits 26:24), so the
 * PicoGUS control port and the VGA's 102h do not fit together.  Only changing
 * the PicoGUS's mode needs the first one: a boot for that asks for it.
 *
 * 8380h-83FFh are the IT8888's own DMA registers, so ports from 380h on are
 * reached 400h higher, and 280h-2FFh too, to share a window with 46E8h; the
 * cards look at the low 10 address bits.  Register 58h is left as the chip has
 * it.
 *
 * What a step does is the caller's (Windows: it8888ctl and its driver; DOS:
 * it8dos); the order, the checks and the result are here.  No allocation, no
 * globals, no 64-bit math; builds as 16-bit DOS code.
 */
#ifndef ISA8888_SETUP_H
#define ISA8888_SETUP_H

#include "types.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct isa8888_setup_window {
  uint8_t reg;           /* 5Ch-6Ch */
  uint8_t size_log2;     /* 2^n ports */
  uint16_t base;         /* in the card's port block (alias added) */
} isa8888_setup_window;
#define ISA8888_SETUP_WINDOWS 5
#define ISA8888_SETUP_VGA  0 /* what the fifth window is for */
#define ISA8888_SETUP_PGUS 1
/* The windows for port block `alias` (0 = 8000h).  Returns ISA8888_SETUP_WINDOWS. */
int isa8888_setup_windows(uint16_t alias, int fifth, isa8888_setup_window *out);

/* Host port of an ISA port (0-3FFh) with these windows, alias 0 = 8000h. */
uint16_t isa8888_setup_port(uint16_t alias, uint16_t isa_port);

/* What a boot's IT8888 registers say. */
#define ISA8888_SETUP_NONE    0 /* power-on values: the setup can run */
#define ISA8888_SETUP_READY   1 /* it has run: every window is open */
#define ISA8888_SETUP_PARTIAL 2 /* something set the IT8888 up, but not all of this */
#define ISA8888_SETUP_SILENT  3 /* no answer (all ones) */

enum isa8888_setup_step {
  ISA8888_STEP_CHECK = 0,  /* is it set up already?  config reads */
  ISA8888_STEP_INIT,       /* command bits and the default init (it8888_cfg) */
  ISA8888_STEP_BRIDGES,    /* the port block on the bridges above (pci_path) */
  ISA8888_STEP_MEMORY,     /* ISA memory A0000h-FFFFFh */
  ISA8888_STEP_WINDOWS,    /* the windows above, written and read back */
  ISA8888_STEP_ASPM,       /* PCIe link power saving off */
  ISA8888_STEP_DMA,        /* the DMA buffer below 16 MB */
  ISA8888_STEPS
};
const char *isa8888_setup_step_name(int step);

/* Each returns 0 on success.  memory, aspm and dma may be NULL (skipped). */
typedef struct isa8888_setup_ops {
  void *ctx;
  int fifth;             /* ISA8888_SETUP_VGA or _PGUS */
  int (*cfg_read)(void *ctx, uint8_t off, uint32_t *value);   /* IT8888 config dword */
  int (*cfg_write)(void *ctx, uint8_t off, uint32_t value);
  int (*init)(void *ctx);
  int (*bridges)(void *ctx);
  int (*memory)(void *ctx);
  int (*aspm)(void *ctx);
  int (*dma)(void *ctx);
  /* 1 = an access was slow or refused: nothing more may be sent.  NULL = never. */
  int (*stopped)(void *ctx);
  /* before a step (result -1) and after it (0 done, 1 failed, 2 skipped).  May be NULL. */
  void (*say)(void *ctx, int step, int result);
} isa8888_setup_ops;

#define ISA8888_SETUP_OK       0
#define ISA8888_SETUP_ALREADY  1 /* nothing was written; the DMA buffer was checked */
#define ISA8888_SETUP_REFUSED  2 /* a partial setup, or no answer: nothing was written */
#define ISA8888_SETUP_FAILED   3 /* `step` failed: nothing more was sent */
typedef struct isa8888_setup_report {
  int state;             /* ISA8888_SETUP_NONE.. as found */
  int step;              /* the last one that ran */
  int fifth;             /* the fifth window as found or opened */
  int memory, aspm, dma; /* 1 = this one worked */
  uint8_t bad_reg;       /* a window that did not hold its value (0 = none) */
  uint32_t wrote, read;  /* and what went out and came back */
} isa8888_setup_report;

/* *fifth: which fifth window a READY boot has.  A run that asks for the
   PicoGUS control port in a boot without it is refused; one that asks for the
   VGA takes either. */
int isa8888_setup_state(const isa8888_setup_ops *ops, uint16_t alias, int *fifth);
/* The whole setup.  Memory, ASPM and the DMA buffer may fail without ending
   it (the report says so); an access that was slow always ends it. */
int isa8888_setup_run(const isa8888_setup_ops *ops, uint16_t alias, isa8888_setup_report *r);

#ifdef __cplusplus
}
#endif

#endif
