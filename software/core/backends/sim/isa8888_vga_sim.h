/* SPDX-License-Identifier: MIT */
#ifndef ISA8888_VGA_SIM_H
#define ISA8888_VGA_SIM_H
/* A simulated VGA card behind the bridge's backend interface: no driver is
   opened and no port is touched.  For running DOSBox-X's card = vga with no
   card (backend = sim).

   It answers the VGA ports at any address whose low 10 bits match, like a
   card that decodes 10 address bits, has 256 KB in four planes with the
   write and read modes, and a BIOS ROM from a file.  It draws nothing: at the
   end it writes its registers and planes to a file for a test to look at. */
#include "isa8888_bridge.h"
#ifdef __cplusplus
extern "C" {
#endif

typedef struct isa8888_vga_sim_opts {
  const char *rom;       /* the card's BIOS (55h AAh, whole 512-byte blocks), up to 64 KB */
  const char *dump;      /* NULL/"" = none: written at close, see isa8888_vga_sim_dump */
  const char *type;      /* NULL/"" = vga; cga, hercules, mda, tandy: a card with no BIOS (rom is not used) */
  int full_decode;       /* 1 = a card that decodes 16 address bits: the alias ports read FFh */
} isa8888_vga_sim_opts;

/* The dump file: this header, then the planes 0-3 of 64 KB each.
   A card with no BIOS: magic "OLD1", pad[0] = its type (1 cga, 2 hercules, 3 mda,
   4 tandy), misc = the mode register (3D8h/3B8h), gc[0] = 3D9h, gc[1] = 3BFh,
   attr = the Tandy's registers (3DAh/3DEh), and its memory in plane 0. */
typedef struct isa8888_vga_sim_dump {
  char magic[4];         /* "VGA1" */
  uint8_t misc, seq[8], gc[16], crtc[32], attr[32], dac[768], pad[3];
  uint32_t port_reads, port_writes, mem_calls, mem_bytes;
} isa8888_vga_sim_dump;

int isa8888_vga_sim_open(isa8888_backend *be, const isa8888_vga_sim_opts *o);
void isa8888_vga_sim_close(isa8888_backend *be);

#ifdef __cplusplus
}
#endif
#endif
