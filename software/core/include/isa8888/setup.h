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
 *   A78h-A7Fh          8A78h-8A7Fh                  Plug and Play cards (A79h), or in its place
 *   100h-107h          8500h-8507h (10-bit alias)   VGA 102h, when the caller asks for it (`vga`)
 *   1C0h-1FFh          85C0h-85FFh (10-bit alias)   PicoGUS control 1D0h, IDE 1E8h and 1F0h, or in its place
 *   778h-77Bh          8778h-877Bh                  wake-up of a DTCT-436 SCSI card (779h), when asked for (`scsi`);
 *                                                  with `disks` it takes the place of 280h-2FFh, so SCSI and IDE are both open
 *   280h-2FFh          8280h-82FFh                  with `scsi`, in place of 8680h-86FFh: that card looks at 11 address bits,
 *                                                  so only here it can have port 280h, which no other card uses
 *
 * A window has at most 128 ports (data sheet, cfg 58h-6Ch bits 26:24), so this
 * takes all six.  Until 2026-12-26 only 5Ch-6Ch were used, and the PicoGUS's
 * control port (now in 58h) needed a boot of its own.  Register 58h was avoided
 * because of config time-outs seen with 8220h in it (2026-12-12); the windows
 * were fast then, which was the cause (docs/isa8888/asm1083.md).
 *
 * 8380h-83FFh are the IT8888's own DMA registers, so ports from 380h on are
 * reached 400h higher, and 280h-2FFh too, to share a window with 46E8h; the
 * cards look at the low 10 address bits.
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
  uint8_t reg;           /* 58h-6Ch */
  uint8_t size_log2;     /* 2^n ports */
  uint16_t base;         /* in the card's port block (alias added) */
} isa8888_setup_window;
#define ISA8888_SETUP_WINDOWS 6
/* The windows for port block `alias` (0 = 8000h).  Returns ISA8888_SETUP_WINDOWS.
   Two of the six have two uses, chosen with the bits of `alt`:
   1 = 102h, which some VGA cards want before they switch on, in place of A79h,
       which ISA Plug and Play cards are set up through (isa8888_pnp.h);
   2 = 779h, which a DTCT-436 SCSI card is woken through (isa8888_scsi.h), in place
       of the PicoGUS's control port and IDE, and 280h-2FFh at its own address for it, not
       for PicoMEM, PicoGFX or a VGA;
   4 = 779h in place of 280h-2FFh and 46E8h (PicoMEM, PicoGFX, a VGA's switch):
       the PicoGUS's control port, IDE and SCSI in one boot. */
#define ISA8888_SETUP_ALT_VGA  1
#define ISA8888_SETUP_ALT_SCSI 2
#define ISA8888_SETUP_ALT_DISKS 4
int isa8888_setup_windows(uint16_t alias, int alt, isa8888_setup_window *out);
/* Host port of A79h; it has 12 address bits, so isa8888_setup_port cannot give it. */
uint16_t isa8888_setup_pnp_port(uint16_t alias);
/* and of 779h, which a card with 11 address bits tells from 379h */
uint16_t isa8888_setup_scsi_port(uint16_t alias);
/* the SCSI card's base port as it sees it, with 11 address bits (280h: only with OPEN_SCSI_280) */
uint16_t isa8888_setup_scsi_base(uint16_t alias, uint16_t isa_port);

/* What a boot's setup opened besides the windows every one has (bits). */
#define ISA8888_OPEN_PGUS 1   /* 1D0h, the PicoGUS's control port */
#define ISA8888_OPEN_PNP  2   /* A79h */
#define ISA8888_OPEN_VGA  4   /* 102h */
#define ISA8888_OPEN_SCSI 8   /* 779h; without NO_280 not the PicoGUS's port and IDE */
#define ISA8888_OPEN_IDE  16  /* 1E0h-1FFh: IDE at 1E8h or 1F0h (isa8888_ide.h) */
#define ISA8888_OPEN_NO_280 32 /* 280h-2FFh are closed (`disks`): nothing there may be asked */
#define ISA8888_OPEN_SCSI_280 64 /* ... because they are at 8280h, for the SCSI card alone (`scsi`, since 2026-12-30) */

/* Host port of an ISA port (0-3FFh) with these windows, alias 0 = 8000h. */
uint16_t isa8888_setup_port(uint16_t alias, uint16_t isa_port);

/* What a boot's IT8888 registers say. */
#define ISA8888_SETUP_NONE    0 /* power-on values: the setup can run */
#define ISA8888_SETUP_READY   1 /* it has run: every window is open (58h, 6Ch: see `open`) */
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
  int vga;               /* 1 = open 102h and not A79h */
  int scsi;              /* 1 = open 779h and not the PicoGUS's control port */
  int disks;             /* 1 = open 779h and not 280h-2FFh; goes before scsi */
} isa8888_setup_ops;

#define ISA8888_SETUP_OK       0
#define ISA8888_SETUP_ALREADY  1 /* nothing was written; the DMA buffer was checked */
#define ISA8888_SETUP_REFUSED  2 /* a partial setup, or no answer: nothing was written */
#define ISA8888_SETUP_FAILED   3 /* `step` failed: nothing more was sent */
typedef struct isa8888_setup_report {
  int state;             /* ISA8888_SETUP_NONE.. as found */
  int step;              /* the last one that ran */
  int open;              /* ISA8888_OPEN_.. bits */
  int memory, aspm, dma; /* 1 = this one worked */
  uint8_t bad_reg;       /* a window that did not hold its value (0 = none) */
  uint32_t wrote, read;  /* and what went out and came back */
} isa8888_setup_report;

/* *open: ISA8888_OPEN_.. bits.  A boot set up by an older tool is READY without
   PGUS, IDE or PNP, one set up for a VGA without PNP, for a SCSI card without PGUS and IDE: every other card works, and
   nothing is opened later. */
int isa8888_setup_state(const isa8888_setup_ops *ops, uint16_t alias, int *open);
/* The whole setup.  Memory, ASPM and the DMA buffer may fail without ending
   it (the report says so); an access that was slow always ends it. */
int isa8888_setup_run(const isa8888_setup_ops *ops, uint16_t alias, isa8888_setup_report *r);

#ifdef __cplusplus
}
#endif

#endif
