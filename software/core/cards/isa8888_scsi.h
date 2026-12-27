/* SPDX-License-Identifier: MIT */
/*
 * isa8888_scsi - a SCSI card with an NCR 5380 inside, behind the IT8888: is it
 * there, are its bus lines in order, and commands to a drive.
 *
 * Made for the UMAX UDS-IS11 (chip DTCT-436, a 53C400A look-alike): Linux's
 * g_NCR5380.c runs that chip with the 5380's registers at base+0..7 and its own
 * at +9; a plain 53C400 has its own at base+0 and the 5380 at +8..15.  Both are
 * tried.
 *
 * The UDS-IS11 answers at no port after power-on, whatever its jumpers say (seen
 * 2026-12-26): it wants a key at 779h and 379h first, and takes its base port with
 * it.  It has 11 address lines, so its base cannot be where the setup puts
 * 280h-2FFh (680h higher, with A10 on).
 *
 * Port I/O only, a byte at a time by hand: no DMA, no interrupt.  Data goes to a
 * drive through isa8888_scsi_write alone: after isa8888_scsi_cmd a drive that asks
 * for some gets a bus reset.  A read follows every write before a call returns
 * (rule 6).  No allocation, no globals; builds as 16-bit DOS code.
 */
#ifndef ISA8888_SCSI_H
#define ISA8888_SCSI_H

#include "isa8888_bridge.h"

#ifdef __cplusplus
extern "C" {
#endif

/* The bus lines, one bit each: 0-7 data, 8 parity, then these. */
enum isa8888_scsi_line {
  ISA8888_SCSI_L_PARITY = 8, ISA8888_SCSI_L_SEL, ISA8888_SCSI_L_BSY, ISA8888_SCSI_L_ATN, ISA8888_SCSI_L_ACK,
  ISA8888_SCSI_L_REQ, ISA8888_SCSI_L_MSG, ISA8888_SCSI_L_CD, ISA8888_SCSI_L_IO, ISA8888_SCSI_L_RST,
  ISA8888_SCSI_LINES
};
const char *isa8888_scsi_line_name(int line);
/* its pin on the 50-pin connector */
int isa8888_scsi_line_pin(int line);

typedef struct isa8888_scsi {
  const isa8888_backend *be;
  uint16_t base;           /* host port of the 5380's registers */
  uint16_t csr;            /* host port of the 53C400's control register */
  int plain400;            /* 1 = the 53C400's layout */
  int failed;              /* an access failed: nothing more is sent */
  const char *why;         /* what went wrong in the last command */
  unsigned long parity_bad; /* bytes from a drive with the wrong parity */
  int no_identify;         /* set it: select without ATN, as before SCSI-2: no message goes out */
  /* bytes of each phase in the last command, to say how far it came */
  unsigned n_message_out, n_command, n_status, n_message_in;
  uint32_t n_data;
  /* the last selection: when BSY came to stay and how long it then stayed on if nothing
     followed; and all the times it came on for a moment only, since open */
  uint32_t bsy_after_us, bsy_for_us;
  unsigned long blips;
} isa8888_scsi;

typedef struct isa8888_scsi_lines_report {
  uint32_t idle;           /* asserted with nobody driving them: held low */
  uint32_t dead;           /* driven by the chip and not seen */
  uint32_t with[ISA8888_SCSI_LINES]; /* what else came on with this one */
} isa8888_scsi_lines_report;

/* `port` is the card's base as the bus sees it (8340h).  0 = a 5380, with every
   line released, 1 = something else or nothing, -1 = an access failed. */
int isa8888_scsi_open(isa8888_scsi *s, const isa8888_backend *be, uint16_t port);
/* The key, then base port `isa_port` (220h, 240h, 300h, 320h or 340h) and no interrupt.
   `wake` and `p379` are the host ports of 779h and 379h, `port` that of the base.
   0 = sent, 1 = no such base, -1 = an access failed.  isa8888_scsi_open tells if it worked. */
int isa8888_scsi_wake(const isa8888_backend *be, uint16_t wake, uint16_t p379, uint16_t isa_port, uint16_t port);
/* Drive each line but RST alone and look at all of them.  Needs no drive; one that is
   connected takes no notice.  A line that ends at a bad joint is not seen here: the chip
   reads its own pin.  0 = in order, 1 = not, -1. */
int isa8888_scsi_lines(isa8888_scsi *s, isa8888_scsi_lines_report *r);
/* Nobody drives the bus for `ms` milliseconds: how many of the looks at it (the result is their
   number) found each line on.  -1 = an access failed. */
long isa8888_scsi_quiet(isa8888_scsi *s, uint32_t ms, uint32_t on[ISA8888_SCSI_LINES]);
/* `n` changing bytes on the data lines, each read back twice: how many came back wrong;
   *lines = which lines were wrong.  -1 = an access failed. */
long isa8888_scsi_patterns(isa8888_scsi *s, unsigned n, uint32_t *lines);
/* Bus reset, then the 500 ms that drives may take.  0 or -1. */
int isa8888_scsi_reset(isa8888_scsi *s);
/* One command to drive `id`, LUN 0; up to `len` bytes from it into `buf`.
   0 = done (*status: 0 = good, 2 = ask for the sense data), 1 = no such drive,
   2 = it went wrong (s->why; the bus has been reset), -1 = an access failed. */
int isa8888_scsi_cmd(isa8888_scsi *s, int id, const uint8_t *cdb, int n, uint8_t *buf, uint32_t len, uint32_t *got, uint8_t *status);
/* The same for a command that takes exactly `len` bytes: *put = how many the drive took. */
int isa8888_scsi_write(isa8888_scsi *s, int id, const uint8_t *cdb, int n, const uint8_t *data, uint32_t len, uint32_t *put, uint8_t *status);

#ifdef __cplusplus
}
#endif
#endif
