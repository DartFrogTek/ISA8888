/* SPDX-License-Identifier: MIT */
/*
 * recover - get an IT8888 and its ISA cards back to their power-on state
 * without switching the PC off: after the slot lost its power in sleep (passed),
 * for a healthy card (passed), or after a DMA channel was left running (not
 * tried on the card).
 *
 * NOT directly after an access that timed out.  On 2026-12-24 the timed-out read
 * itself was harmless, but this sequence then froze the PC, and by hand it had not
 * brought the IT8888 back either (2026-12-17).  What worked that day, twice: only
 * the hot reset, which leaves the bridge with bus numbers 0, then sleep, which
 * takes the slot's power away, then this sequence (software/testbed/recover.ps1).
 * The caller has to know that an access timed out; it8888ctl refuses then.
 *
 * What is known (ASM1083, 2026-12-17, docs/isa8888/asm1083.md):
 * - An access the IT8888 does not answer kills the ASM1083 too: the next one
 *   to the ASM1083 itself freezes the PC.  The PCIe root port above still
 *   answers, and a hot reset from there (its register 3Eh bit 6) brings the
 *   ASM1083 back with power-on registers.
 * - The hot reset does not reach the IT8888.  A reset of the PCI bus behind the
 *   ASM1083 (its own 3Eh bit 6) does, and it pulses the ISA reset line.
 *
 * So: hot reset, wait, give the bridge its registers back, bus reset, wait,
 * read the IT8888's ID once and, when it answers, its DMA windows.  No answer: the same again with a longer reset.
 * A reset that did nothing looks like a success, because everything still
 * answers (the first run on the card, 2026-12-24: the writes never reached the
 * bridges).  So both are checked: after the hot reset the bridge's bus numbers
 * are 0, after the bus reset the IT8888's DMA windows are.
 *
 * After the last try the bridge is hot-reset once more and left at its power-on
 * registers: it then passes nothing on, and Windows' own config reads cannot
 * reach the dead bus.
 *
 * Only the root port and the bridge are written.  Afterwards the IT8888 is at
 * power-on values and the setup (hw/setup.c) has to run again.
 *
 * Save the bridge while it is healthy: at driver start, not when it is needed.
 * No allocation, no globals, no 64-bit math; builds as 16-bit DOS code.
 */
#ifndef ISA8888_RECOVER_H
#define ISA8888_RECOVER_H

#include "types.h"
#include "pci_path.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct isa8888_recover_save {
  uint8_t valid;
  uint8_t root_bus, root_dev, root_fn;     /* the PCIe root port of the slot */
  uint8_t bus, dev, fn;                    /* the PCIe-to-PCI bridge right below it */
  uint8_t it_bus, it_dev, it_fn;           /* the IT8888 */
  uint32_t header[16];                     /* the bridge's config 00h-3Fh */
  uint32_t it_id;                          /* the IT8888's config 00h */
} isa8888_recover_save;

typedef struct isa8888_recover_ops {
  void *ctx;
  isa8888_cfg_read32_fn read32;
  void (*write)(void *ctx, uint8_t bus, uint8_t dev, uint8_t fn, uint8_t off, uint8_t width, uint32_t value);
  void (*delay_ms)(void *ctx, unsigned ms);
  /* before each step, for a log (may be NULL) */
  void (*say)(void *ctx, int step, int round);
} isa8888_recover_ops;

enum isa8888_recover_step {
  ISA8888_REC_CHECK = 0,   /* root port reads only */
  ISA8888_REC_HOT_RESET,   /* root port: secondary bus reset */
  ISA8888_REC_BRIDGE,      /* the bridge answers; its registers back */
  ISA8888_REC_BUS_RESET,   /* the bridge: secondary bus reset */
  ISA8888_REC_CARD,        /* config reads of the IT8888: one, two more when it answers */
  ISA8888_REC_PARK,        /* gave up: hot reset, the bridge left closed */
  ISA8888_REC_STEPS
};
const char *isa8888_recover_step_name(int step);

#define ISA8888_RECOVER_OK          0
#define ISA8888_RECOVER_UNSUPPORTED 1 /* no healthy copy, or no root port right above the bridge: nothing was written */
#define ISA8888_RECOVER_NO_BRIDGE   2 /* the bridge did not come back: power off */
#define ISA8888_RECOVER_NO_CARD     3 /* the IT8888 did not come back: power off */
#define ISA8888_RECOVER_NOT_RESET   4 /* a reset had no effect.  Step HOT_RESET: nothing has changed; else power off */
#define ISA8888_RECOVER_ROUNDS      3 /* resets of 100 ms, 1 s and 5 s */

typedef struct isa8888_recover_report {
  int step;                 /* the last one that ran */
  int rounds;               /* tries used */
  uint32_t bridge_id;       /* config 00h as last read */
  uint32_t it_id;
} isa8888_recover_report;

/* While everything is healthy: fills *s from the bridge's config space.
   Returns 1 if a recovery will be possible (s->valid). */
int isa8888_recover_prepare(isa8888_cfg_read32_fn rd, void *ctx, const isa8888_pci_node *root,
                            const isa8888_pci_node *bridge, uint8_t it_bus, uint8_t it_dev, uint8_t it_fn,
                            isa8888_recover_save *s);

/* Takes about 3 seconds when the first try works, 20 when none does. */
int isa8888_recover_run(const isa8888_recover_ops *ops, const isa8888_recover_save *s, isa8888_recover_report *r);

#ifdef __cplusplus
}
#endif

#endif
