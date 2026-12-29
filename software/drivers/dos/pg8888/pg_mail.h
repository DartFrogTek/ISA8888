/* SPDX-License-Identifier: MIT */
/*
 * What the two CPU cores of pg8888 tell each other: the start of the resident
 * block in low DOS memory.  The same layout for the 16-bit and the 32-bit
 * compiler, and for pg_res.asm, which has the offsets of the first part again.
 */
#ifndef PG_MAIL_H
#define PG_MAIL_H

#define PG_MAIL_ID   "PG8888 1"
#define PG_MULTIPLEX 0xD889u          /* INT 2Fh, AX: is it loaded? */
#define PG_ANSWER    0x5047u          /* then AX is this, and ES the block */

enum { PG_START = 0, PG_RUNS = 1, PG_REFUSED = 2, PG_SLOW = 3, PG_LOST = 4, PG_CRASHED = 5 };
enum { PG_OK = 0, PG_NO_CARD = 1, PG_OLD_HOST = 2, PG_NO_ANSWER = 3, PG_NO_PICO = 4, PG_OLD_PICO = 5, PG_NO_SPEED = 6 };
enum { PG_K_NONE = 0, PG_K_TEXT = 1, PG_K_CGA4 = 2, PG_K_CGA2 = 3, PG_K_PLANES = 4, PG_K_LINEAR = 5, PG_K_MODEX = 6, PG_K_VESA = 7 };

typedef struct pg_mail {
  char id[8];
  /* 8: the first core holds still while `want` is set, and says so in `parked` */
  u8 want, parked;
  u8 busy;             /* the BIOS sets a video mode: do not look */
  u8 off;              /* the user does not want the picture now */
  u8 state, why;       /* PG_START..., PG_OK... */
  u8 taken, sibling;   /* start of the second core: one has begun; one that shares a core with the first may */
  /* 16: the VESA mode that a program has set, 0 = none */
  u16 vesa, v_pitch, v_w, v_h;
  u8 v_bpp, dac_bits;
  u16 v_attr;
  u32 v_phys, v_start;
  /* 36 */
  u32 ticks;           /* of the clock chip's interrupt */
  u32 us_mult;         /* microseconds = TSC * us_mult >> 32 */
  u32 hold;            /* TSC counts that the first core holds still at most */
  u32 port, first_id, font;
  /* 60: from the second core, for /s */
  u32 my_id;
  u32 shown, bytes, read_ms, pack_ms, bus_ms, errors, resent, speed;
  u32 slow_us, slow_port, max_us;
  u32 holds, alone;    /* times that the first core held still; that it did not come */
  u32 read4_us, read16_us, wide;
  u32 kind, w, h;
  u32 fault, fault_at;
  u32 not_shown;       /* a VESA mode that it cannot show */
} pg_mail;

#endif
