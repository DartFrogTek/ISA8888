/* SPDX-License-Identifier: MIT */
/*
 * isa8888_pgus.h - what a PicoGUS can be besides a GUS and a Sound Blaster
 * =======================================================================
 * MPU-401 MIDI, Tandy 3-voice, CMS/Game Blaster, AdLib, the Panasonic CD-ROM drive, the
 * serial mouse, and the settings that switch them.  All but the settings are the
 * standard registers of those devices, so a real MPU-401, CMS or AdLib card, or a
 * Panasonic drive on a Sound Blaster, can be driven by the same calls.
 *
 * Port I/O by hand: no DMA, no interrupt.  A read follows every write (rule 6).
 * All calls take host ports.  0 = yes, 1 = no answer, -1 = an access failed and nothing
 * more is sent.  They need now_us in the backend.  No globals; builds as 16-bit DOS code.
 */
#ifndef ISA8888_PGUS_H
#define ISA8888_PGUS_H

#include "isa8888_bridge.h"
#include "isa8888_mke.h"   /* its CD-ROM drive */

#ifdef __cplusplus
extern "C" {
#endif

/* what a mode of its firmware has (v3.0 and later), for isa8888_pgus_has() */
#define ISA8888_PGUS_MPU    0x01u   /* every mode */
#define ISA8888_PGUS_JOY    0x02u   /* every mode; off until it is switched on */
#define ISA8888_PGUS_TANDY  0x04u
#define ISA8888_PGUS_CMS    0x08u
#define ISA8888_PGUS_OPL    0x10u
#define ISA8888_PGUS_MOUSE  0x20u   /* off until it gets a port */
#define ISA8888_PGUS_CD     0x40u
unsigned isa8888_pgus_has(unsigned mode);

/* settings: `ctrl` = host port of 1D0h.  Live at once, gone at the next start of the card
   unless saved.  A port setting of 0 = that part is off. */
#define ISA8888_PGUS_SET_OPLPORT   0x05
#define ISA8888_PGUS_SET_MPUPORT   0x07
#define ISA8888_PGUS_SET_TANDYPORT 0x08
#define ISA8888_PGUS_SET_CMSPORT   0x09
#define ISA8888_PGUS_SET_JOY       0x0F   /* 8 bits: 0 or 1 */
#define ISA8888_PGUS_SET_MOUSEPORT 0x40
#define ISA8888_PGUS_SET_CDPORT    0x60
#define ISA8888_PGUS_SET_HWTYPE    0xF0   /* 8 bits, read only: 1 = PicoGUS 2.0 */
int isa8888_pgus_get(const isa8888_backend *be, uint16_t ctrl, uint8_t cmd, uint16_t *v);
int isa8888_pgus_get8(const isa8888_backend *be, uint16_t ctrl, uint8_t cmd, uint8_t *v);
int isa8888_pgus_set(const isa8888_backend *be, uint16_t ctrl, uint8_t cmd, uint16_t v);
int isa8888_pgus_set8(const isa8888_backend *be, uint16_t ctrl, uint8_t cmd, uint8_t v);

/* ---- MPU-401 at `port` (data) and port + 1 (status, command) ---- */
typedef struct isa8888_mpu { uint8_t version, revision, tempo; int smart; } isa8888_mpu;   /* smart = it answers the questions of an intelligent one */
int isa8888_mpu_open(const isa8888_backend *be, uint16_t port, isa8888_mpu *m);   /* reset, ask, then UART mode */
int isa8888_mpu_send(const isa8888_backend *be, uint16_t port, const uint8_t *p, unsigned n);
int isa8888_mpu_close(const isa8888_backend *be, uint16_t port);                  /* all notes off, then reset */

/* ---- sound chips: one tone.  hz = 0 switches the voice off.  `quiet` = a port to read
   after the writes, for chips that cannot be read ---- */
int isa8888_tandy_tone(const isa8888_backend *be, uint16_t port, uint16_t quiet, int voice, unsigned hz);  /* 0-2 */
int isa8888_cms_find(const isa8888_backend *be, uint16_t port);
int isa8888_cms_tone(const isa8888_backend *be, uint16_t port, int voice, unsigned hz);   /* 0-11, the odd ones on the right */
int isa8888_opl_find(const isa8888_backend *be, uint16_t port);       /* by its two timers */
int isa8888_opl_tone(const isa8888_backend *be, uint16_t port, unsigned hz);

/* ---- a serial mouse at `port`, 1200 bit/s ---- */
typedef struct isa8888_mouse { char id[4]; uint8_t pkt[3]; int have; long x, y; unsigned packets, buttons; } isa8888_mouse;
int isa8888_mouse_open(const isa8888_backend *be, uint16_t port, isa8888_mouse *m);
int isa8888_mouse_poll(const isa8888_backend *be, uint16_t port, isa8888_mouse *m);   /* 0 = a packet more, 1 = nothing new */
int isa8888_mouse_close(const isa8888_backend *be, uint16_t port);

#ifdef __cplusplus
}
#endif
#endif
