/* SPDX-License-Identifier: MIT */
#ifndef ISA8888_PAIR_SIM_H
#define ISA8888_PAIR_SIM_H
/* The simulated Sound Blaster (isa8888_sim_open) and a simulated PicoGUS in
   GUS mode (isa8888_fdc_sim_open with gus_base) as two cards on one ISA8888,
   for isa8888_pair: ports by address, one DMA channel and one buffer for both.
   Counts what the real bridge must not see. */
#include "../../cards/isa8888_bridge.h"
#ifdef __cplusplus
extern "C" {
#endif

typedef struct isa8888_pair_sim {
  isa8888_backend sb, gus;  /* opened and closed by the caller */
  uint16_t sb_base;         /* 16 ports; all the others are the PicoGUS's */
  int armed;                /* channel, 0 = none */
  int bus;               /* 1: each access takes the time it takes on the card */
  int wrote;
  uint32_t arms_sb, arms_gus;
  uint32_t bad_arm;         /* armed while armed, or a channel of neither card */
  uint32_t bad_last;        /* an arm or a finish right after a card write */
  uint32_t ww;              /* two card writes in a row while the Sound Blaster's channel was armed */
} isa8888_pair_sim;

/* Fills in `be` on s, whose sb, gus and sb_base are set. */
void isa8888_pair_sim_open(isa8888_pair_sim *s, isa8888_backend *be);

#ifdef __cplusplus
}
#endif
#endif
