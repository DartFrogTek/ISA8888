/* SPDX-License-Identifier: MIT */
/*
 * Which interrupt number a card's INTA# wire arrives on (contract 6).
 *
 * The IT8888 has no PCI interrupt pin, so the firmware and Windows give it no
 * interrupt.  A bodge board can still pull the slot's INTA#.  The number then
 * follows from the PC's own table, ACPI _PRT:
 *   start with the card and pin INTA#;
 *   if the bridge above has a _PRT, its entry for this device and pin has the
 *   number; if not, the pin turns by the device number (every PCI and PCIe
 *   bridge does this) and the search goes on one bridge up.
 * No bus access here.
 */
#ifndef ISA8888_IRQ_ROUTE_H
#define ISA8888_IRQ_ROUTE_H
#ifndef ISA8888_HAVE_STDINT_TYPES
#include <stdint.h>
#endif

#define ISA8888_PRT_FOUND  0  /* *gsi is the number */
#define ISA8888_PRT_NONE   1  /* the table has no entry for this device and pin */
#define ISA8888_PRT_LINK   2  /* the entry names a link device, not a number */
#define ISA8888_PRT_BROKEN 3  /* not a table this code can read */

/* pin: 0 = INTA# ... 3 = INTD# */
unsigned isa8888_pin_above(unsigned pin, unsigned device);

/* args: the Argument[] bytes of an ACPI_EVAL_OUTPUT_BUFFER (version 1) that
   the evaluation of _PRT returned: `count` packages of four values. */
int isa8888_prt_find(const uint8_t *args, uint32_t bytes, uint32_t count,
                     unsigned device, unsigned pin, uint32_t *gsi);
#endif
