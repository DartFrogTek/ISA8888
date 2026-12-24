/* SPDX-License-Identifier: MIT */
#ifndef ISA8888_PICOMEM_SIM_H
#define ISA8888_PICOMEM_SIM_H
/* A simulated PicoMEM behind the bridge's backend interface: no driver is
   opened and no port is touched.  For running DOSBox-X's card = picomem with
   no card (backend = sim).

   It runs the card's real BIOS from a file and does the Pico's side of it: the
   command ports 2A0h-2A7h, the shared memory after the BIOS, the commands the
   Pico sends back to the BIOS, INT 13h on one floppy image, the interrupt
   request byte, and 4 MB of expanded memory once its setup has turned that on.  Written from the PicoMEM's published source (2026-12). */
#include "isa8888_bridge.h"
#ifdef __cplusplus
extern "C" {
#endif

typedef struct isa8888_picomem_sim_opts {
  const char *rom;       /* the PicoMEM's 16 KB BIOS */
  const char *floppy;    /* NULL/"" = none: a raw floppy image, writes stay in memory */
  const char *config;    /* NULL/"" = none: a file for what its setup saves */
  uint32_t base;         /* where the BIOS is, 0 = D0000h */
} isa8888_picomem_sim_opts;

typedef struct isa8888_picomem_sim_stats {
  uint32_t commands, unknown_commands, sectors_read, sectors_written;
  uint32_t irq_requests, irq_acks; /* test interrupts, ten a second once the BIOS is set up */
  uint32_t port_calls, mem_calls;
  uint32_t ems_maps;     /* writes to its page registers */
  uint8_t irq;           /* what the BIOS found, 0 = none */
} isa8888_picomem_sim_stats;

int isa8888_picomem_sim_open(isa8888_backend *be, const isa8888_picomem_sim_opts *o);
void isa8888_picomem_sim_get_stats(const isa8888_backend *be, isa8888_picomem_sim_stats *st);
void isa8888_picomem_sim_close(isa8888_backend *be);

#ifdef __cplusplus
}
#endif
#endif
