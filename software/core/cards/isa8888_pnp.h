/* SPDX-License-Identifier: MIT */
/*
 * isa8888_pnp - ISA Plug and Play cards behind an IT8888 that setup.h has
 * opened: finds them, reads what each part of a card can use, and switches the
 * parts on at ports, an IRQ and a DMA channel that nothing else has.  Such a
 * card answers nowhere until this is done, once after every power-on.
 *
 * Plug and Play ISA Specification 1.0a.  ISA port 279h takes a register's
 * number, A79h its value, and a port chosen here (READ_DATA) gives values back.
 * A79h goes out as 8A79h, through a window that setup.h opens for it.
 *
 * Ports: every ISA port is reached at another host port (isa8888_setup_port,
 * 220h at 8220h).  A card part that looks at 10 address bits gets the ISA port;
 * one that looks at all 16 gets the host port, or it would never answer.
 *
 * What a part gets is the first of its own choices, in the maker's order of
 * preference, that fits: ports in the setup's windows and free, IRQ 3-7 or 9,
 * 8-bit DMA 1 or 3.  (Channel 2 is the floppy's and 0 is not used.)  The slot
 * has no lines for IRQ 10 and up or for 16-bit DMA, so a 16-bit channel is
 * left out: a Sound Blaster 16 then plays 16-bit sound over its 8-bit one.
 * Parts that need card memory stay off, except an NE2000 (PNP80D6), whose memory
 * is only a boot ROM; it gets 300h and IRQ 3 when they are free.  No allocation; not reentrant.
 */
#ifndef ISA8888_PNP_H
#define ISA8888_PNP_H

#include "isa8888_find.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ISA8888_PNP_CARDS 4
#define ISA8888_PNP_PARTS 12
#define ISA8888_PNP_IO    4     /* port ranges of one part */

enum isa8888_pnp_state {
  ISA8888_PNP_OFF = 0,     /* not on: no usable description, or a placeholder (PNPFFFF) */
  ISA8888_PNP_SET,         /* switched on now */
  ISA8888_PNP_ON,          /* was on already, left as it is */
  ISA8888_PNP_NO_FIT,      /* left off: none of its choices is free and reachable */
  ISA8888_PNP_MEMORY,      /* left off: it needs card memory */
  ISA8888_PNP_REFUSED      /* left off: its registers did not take the values */
};

typedef struct isa8888_pnp_part {
  uint8_t card;                    /* index in card[] */
  uint8_t number;                  /* logical device number on the card */
  uint8_t state;
  uint8_t n_io;
  uint32_t id, compat;             /* as isa8888_pnp_id takes them; compat 0 = none */
  uint16_t io[ISA8888_PNP_IO];     /* ISA ports, 0 = not used */
  uint16_t base[ISA8888_PNP_IO];   /* what the card's register holds */
  uint8_t irq, dma;                /* 0 = none */
} isa8888_pnp_part;

typedef struct isa8888_pnp_card {
  uint32_t id, serial;
  int sum_ok;                      /* 0 = its description has a wrong checksum or ends too early */
  char name[40];
} isa8888_pnp_card;

typedef struct isa8888_pnp {
  int n_cards, n_parts;
  int more;                        /* cards or parts beyond the room above: left off */
  uint16_t read_port;              /* the ISA port used for READ_DATA */
  isa8888_pnp_card card[ISA8888_PNP_CARDS];
  isa8888_pnp_part part[ISA8888_PNP_PARTS];
} isa8888_pnp;

/* "CTL0070" from an ID as in the structures above; out has 8 bytes. */
void isa8888_pnp_id(uint32_t id, char *out);

/*
 * After isa8888_find_cards and before isa8888_sb16_config, once the setup has
 * opened A79h.  `f`: what answered without Plug and Play; its ports, IRQs and
 * DMA channels are not given away.  If a part was switched on, a Sound Blaster
 * is looked for again and `f` updated.
 * A part that is on already stays as it is: a later run in the same boot
 * changes nothing, and neither does a first run on a card that starts up
 * switched on, as some network cards do.
 * 0 = done (also with no such card); -1 = an access failed: nothing more was sent.
 */
int isa8888_pnp_setup(const isa8888_backend *be, uint16_t alias, isa8888_found *f, isa8888_pnp *p);

/* Right after isa8888_pnp_setup, for a part it left off: on at the host ports base[0..n_io-1],
   which are open, without IRQ and DMA.  Reads the first one's 8 ports and the others: if
   something answers there it stays off, ISA8888_PNP_NO_FIT.  A Sound Blaster's IDE
   port wants IRQ 10 or higher, which the setup cannot give, and works without.  *t gets the
   new state and what the registers hold.  0 or -1. */
int isa8888_pnp_switch_on(const isa8888_backend *be, uint16_t alias, const isa8888_pnp *p, isa8888_pnp_part *t, const uint16_t *base, int n_io);

#ifdef __cplusplus
}
#endif

#endif
