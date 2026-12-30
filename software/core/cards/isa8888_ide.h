/* SPDX-License-Identifier: MIT */
/*
 * isa8888_ide - an IDE port on an ISA card (a Sound Blaster's, for one) behind the
 * IT8888: which drives are on it, and reading from them.  Hard disks (ATA, LBA or
 * cylinders) and CD drives (ATAPI).  Only isa8888_ide_write writes to a drive's medium.
 *
 * IDE's registers are bytes, but its data port gives 16 bits at each access and
 * has no other way.  So this needs the 16 data lines of a 16-bit slot, and a
 * backend with port_read16 and port_write16.  In an 8-bit slot the IT8888 makes two
 * byte accesses of one: the high byte is then the error register, the same at each
 * word, and isa8888_ide_identify says so (ISA8888_IDE_8BIT).
 *
 * Port I/O by hand: no DMA, and the drive's interrupt stays off.  A read follows
 * every write before a call returns (rule 6).  No allocation, no globals; builds
 * as 16-bit DOS code.
 */
#ifndef ISA8888_IDE_H
#define ISA8888_IDE_H

#include "isa8888_bridge.h"

#ifdef __cplusplus
extern "C" {
#endif

/* results; -1 = an access failed: nothing more is sent */
enum { ISA8888_IDE_OK = 0, ISA8888_IDE_NONE, ISA8888_IDE_ERROR, ISA8888_IDE_8BIT };

typedef struct isa8888_ide_drive {
  int packet;              /* 1 = ATAPI (a CD drive) */
  int kind;                /* of an ATAPI drive: 5 = CD, 0 = disk */
  char model[41], firmware[9];
  uint32_t sectors;        /* of 512 bytes, up to 2^28; 0 for ATAPI */
  int lba;                 /* 0 = by cylinder, head and sector */
  uint16_t cyls, heads, secs;
} isa8888_ide_drive;

typedef struct isa8888_ide {
  const isa8888_backend *be;
  uint16_t cmd;            /* host port of the 8 command registers (1E8h, 1F0h ..) */
  uint16_t ctl;            /* host port of the control register (3EEh, 3F6h ..) */
  int failed;
  const char *why;         /* what went wrong last */
  uint8_t status, error;   /* the drive's, then */
} isa8888_ide;

/* Looks at the registers and resets the drives.  0 = something keeps values there, 1 = no drive. */
int isa8888_ide_open(isa8888_ide *s, const isa8888_backend *be, uint16_t cmd, uint16_t ctl);
/* Drive 0 (master) or 1 (slave): what it is. */
int isa8888_ide_identify(isa8888_ide *s, int unit, isa8888_ide_drive *d);
/* `n` sectors (1 to 128) of 512 bytes from a hard disk. */
int isa8888_ide_read(isa8888_ide *s, int unit, const isa8888_ide_drive *d, uint32_t lba, unsigned n, uint8_t *buf);
/* ... to a hard disk, and what its own memory holds goes to the medium.  Nothing is compared here. */
int isa8888_ide_write(isa8888_ide *s, int unit, const isa8888_ide_drive *d, uint32_t lba, unsigned n, const uint8_t *buf);
/* A command of 12 bytes to an ATAPI drive that gives data or none; one that wants data is an error. */
int isa8888_ide_packet(isa8888_ide *s, int unit, const uint8_t *cdb, uint8_t *buf, uint32_t len, uint32_t *got);

#ifdef __cplusplus
}
#endif
#endif
