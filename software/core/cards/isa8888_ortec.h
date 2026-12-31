/* SPDX-License-Identifier: MIT */
/*
 * isa8888_ortec - an Ortec ISA card (ADC) with 64 KB of memory and 17 ports.
 *
 *   ports   292h-2A2h
 *   memory  64 KB at C0000h or D0000h, chosen by a jumper on the card
 *
 * From the settings of its own Windows XP software (WinRT, 2026-12-29) and its
 * owner.  What the registers do is not known, nor whether it uses an IRQ.
 *
 * There is no known read that tells this card from another, so nothing here
 * looks for it: the user names it, with its jumper.  Naming it writes nothing
 * to the card.  Its ports 2A0h-2A2h are also a PicoGFX's (2A0h-2AFh) and a
 * PicoMEM's (2A0h-2A7h): one of those cannot be on the same ISA8888.
 *
 * With isa8888_backend, once the setup has run:
 *   ports   isa8888_setup_port(alias, 0x292), if the card looks at 10 address
 *           bits, as most do (not known for this one)
 *   memory  mem_read and mem_write at the ISA address, D0000h and up, in a
 *           window below 1 MB only.  In a high window it reads FFh: this is an
 *           8-bit card, and the IT8888 drives SMEMR# and SMEMW# only for PCI
 *           addresses under 1 MB (measured with a PicoMEM, 2026-12-31; this
 *           card's owner saw no answer at C00D0000h and F00D0000h)
 */
#ifndef ISA8888_ORTEC_H
#define ISA8888_ORTEC_H

#include "isa8888_pnp.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ISA8888_ORTEC_PORT  0x292u
#define ISA8888_ORTEC_PORTS 17u
#define ISA8888_ORTEC_PORT_LAST (ISA8888_ORTEC_PORT + ISA8888_ORTEC_PORTS - 1u)
#define ISA8888_ORTEC_MEM_BYTES 0x10000ul
#define ISA8888_ORTEC_MEM_LOG2  16       /* for isa8888_cfg_mem_decode */

enum isa8888_ortec_result {
  ISA8888_ORTEC_OK = 0,
  ISA8888_ORTEC_BAD_MEM,     /* not C0000h or D0000h: nothing was noted in f */
  ISA8888_ORTEC_PORTS_TAKEN, /* a PicoGFX or a PicoMEM answers at 2A0h */
  ISA8888_ORTEC_MEM_TAKEN    /* another card's BIOS is in its 64 KB */
};

/* "c000" or "d000" (also with h, or C0000) to the memory address; 0 = neither. */
uint32_t isa8888_ortec_mem(const char *s);

/*
 * The user says the card is fitted, with its memory at `mem`.  After
 * isa8888_find_cards, which must have looked, and before isa8888_pnp_setup,
 * which then gives its ports to no Plug and Play card.  Sets f->ortec, also
 * when something is in its way (PORTS_TAKEN, MEM_TAKEN): then nothing more
 * should be sent to the cards until one of the two is taken out.  No access.
 */
int isa8888_ortec_declare(isa8888_found *f, uint32_t mem);

/* After isa8888_pnp_setup: a part that an earlier setup of this boot switched on
   at 280h-2A2h, where it may reach into the card's ports (how many it has is not
   read back).  Its index in p->part, or -1. */
int isa8888_ortec_pnp_clash(const isa8888_pnp *p);

#ifdef __cplusplus
}
#endif

#endif
