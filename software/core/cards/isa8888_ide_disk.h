/* SPDX-License-Identifier: MIT */
/*
 * isa8888_ide_disk - a hard disk or a CompactFlash card on an IDE port behind the
 * IT8888 (a Sound Blaster's, for one), by sectors: finds it, reads, writes and
 * compares.  The same calls and counters as isa8888_scsi_disk.h.
 *
 * On top of isa8888_ide.h.  What it adds: a command that fails is sent again after a
 * reset of the drive, and every sector written is read back and compared.
 *
 * The port has to answer already: the IDE part of a Plug and Play card is switched on
 * first (`it8888ctl ide-test`, or isa8888_pnp_switch_on).  No allocation, no globals;
 * builds as 16-bit DOS code.  A caller's buffer must not cross the end of a 16-bit
 * segment.
 */
#ifndef ISA8888_IDE_DISK_H
#define ISA8888_IDE_DISK_H

#include "isa8888_ide.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ISA8888_ID_LINE 8u               /* sectors read ahead, and written in one go */
#define ISA8888_ID_MAX 64u               /* sectors in one read */

typedef struct isa8888_ide_disk {
  isa8888_ide s;
  isa8888_ide_drive drive;
  int id;                  /* 0 = master, 1 = slave */
  char name[25];
  uint32_t total;          /* sectors of 512 bytes */
  int gone;                /* an access failed, or no drive answers any more: nothing more is sent */
  const char *why;         /* the last thing that went wrong */
  uint8_t key;             /* 2 = not ready, 7 = write-protected, 3 = another error */
  uint8_t status, error;   /* the drive's, then */
  uint32_t line;           /* the sectors in buf: read last, or read back after a write */
  unsigned n_line;
  uint32_t n_read, n_cached, n_written;                 /* sectors */
  uint32_t n_again;        /* commands sent again */
  uint32_t n_rewritten;    /* sectors that came back different and were written again */
  uint32_t n_failed;
  uint8_t buf[ISA8888_ID_LINE * 512u];
} isa8888_ide_disk;

/* `cmd` and `ctl` = host ports of its registers (1E8h and 3EEh, or 1F0h and 3F6h, on the ISA
   bus); `want` = 0 master, 1 slave, -1 = the first hard disk.  Set nothing before.
   0 = there, 1 = not (d->why), -1 = a card access failed. */
int isa8888_ide_disk_open(isa8888_ide_disk *d, const isa8888_backend *be, uint16_t cmd, uint16_t ctl, int want);
/* 0 = done, 1 = it cannot be read or written (d->why, d->key), -1 = the drive is gone.
   A write that returns 0 was read back and is the same. */
int isa8888_ide_disk_read(isa8888_ide_disk *d, uint32_t lba, unsigned n, uint8_t *to);
int isa8888_ide_disk_write(isa8888_ide_disk *d, uint32_t lba, unsigned n, const uint8_t *from);

#ifdef __cplusplus
}
#endif
#endif
