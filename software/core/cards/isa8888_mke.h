/* SPDX-License-Identifier: MIT */
/*
 * isa8888_mke.h - a Panasonic (Matsushita, "MKE") CR-56x CD-ROM drive
 * ===================================================================
 * The drive of the first Sound Blaster CD kits, and the one that a PicoGUS shows in its USB
 * and Sound Blaster modes, with a disc image from a USB stick as its disc.  `port` is the
 * host port of its first register (ISA 250h on a PicoGUS).
 *
 * Port I/O by hand: no DMA, no interrupt.  A read follows every write (rule 6).
 * 0 = done, 1 = no answer or an error of the drive, -1 = an access failed and nothing more
 * is sent.  They need now_us in the backend.  No globals; builds as 16-bit DOS code.
 */
#ifndef ISA8888_MKE_H
#define ISA8888_MKE_H

#include "isa8888_bridge.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ISA8888_MKE_DISC  0x40u
#define ISA8888_MKE_ERROR 0x10u
#define ISA8888_MKE_READY 0x01u
int isa8888_mke_open(const isa8888_backend *be, uint16_t port, char version[13]);
int isa8888_mke_status(const isa8888_backend *be, uint16_t port, uint8_t *st);
int isa8888_mke_info(const isa8888_backend *be, uint16_t port, uint8_t *first, uint8_t *last, uint32_t *sectors);
/* `n` (up to 255) sectors of 2048 bytes; 1 = the drive reports an error or sends too little */
int isa8888_mke_read(const isa8888_backend *be, uint16_t port, uint32_t lba, unsigned n, uint8_t *buf);
/* the oldest error since the last look, 0 = none; looking clears them */
#define ISA8888_MKE_CHANGED 0x11u           /* another disc image, or none any more */
#define ISA8888_MKE_PLAYING 0x08u           /* status: music plays, or is paused */
int isa8888_mke_errors(const isa8888_backend *be, uint16_t port, uint8_t *code);
/* where a track starts; *data = 1 for a data track */
int isa8888_mke_track(const isa8888_backend *be, uint16_t port, uint8_t track, uint32_t *lba, uint8_t *data);
/* music from sector `lba` up to, not including, sector `end`, on the card's own audio jack */
int isa8888_mke_play(const isa8888_backend *be, uint16_t port, uint32_t lba, uint32_t end);
int isa8888_mke_pause(const isa8888_backend *be, uint16_t port, int resume);
int isa8888_mke_stop(const isa8888_backend *be, uint16_t port);
/* where the music is: track, sector on the disc, sector in the track */
int isa8888_mke_where(const isa8888_backend *be, uint16_t port, uint8_t *track, uint32_t *lba, uint32_t *rel);

#ifdef __cplusplus
}
#endif
#endif
