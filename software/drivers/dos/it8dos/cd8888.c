/* SPDX-License-Identifier: MIT */
/*
 * cd8888 - the CD-ROM drive of a PicoGUS on an ISA8888, a resident CD driver for
 * real-mode DOS (DOS 3.3 and later, FreeDOS).
 *
 *   it8dos setup              once per boot
 *   cd8888                    the driver, a device named CD8888
 *   shsucdx /D:CD8888         or MSCDEX /D:CD8888: the drive letter
 *   cd8888 /s                 what it did so far
 *   cd8888 /u                 take it out of memory again (shsucdx /U first)
 *
 * The disc is an .iso or .cue/.bin image on the USB stick in the card.  The card
 * shows it as a Panasonic drive at 250h in its Sound Blaster and USB modes;
 * music comes out of the card's own jack.  core/cards/isa8888_mke.c talks to it by
 * port access alone, by the rules in it8share.h, so sound, floppy and network on
 * the same ISA8888 go on meanwhile.
 *
 * A CD driver is a character device that MSCDEX or SHSUCDX sends requests to
 * (Microsoft's "CD-ROM Extensions Hardware-Dependent Device Driver
 * Specification").  DOS reads its drivers from CONFIG.SYS, before there is a
 * chance to set the bridge up.  So this program puts its device into DOS's list
 * itself, as hd8888 does.
 *
 * CD_QEMU: a simulated card and disc (cd8888_qemu.c).
 */
#include "dos_it8888.h"

#include <stdlib.h>
#include <string.h>

/* Only the part that loads, shows and unloads needs what is in TRANS_TEXT (it8trans.h). */
#pragma code_seg("TRANS_TEXT", "TRANS")
#include "it8trans.h"
#include "../../../core/hw/it8888_cfg.c"
#include "../../../core/hw/pci_path.c"
#include "../../../core/hw/setup.c"
#pragma code_seg()
#include "../../../core/cards/isa8888_mke.c"

#define CD_VERSION    0x0100u
#define CD_NAME       "CD8888  "
#define CD_BASE       0x250u
#define CD_STACK      2048u
#define CD_CHUNK      8u              /* sectors for one command */
#define CD_WAIT_US    12000000ul      /* the card reads its USB stick after it started */

typedef struct cd_stats {
  u32 accesses, slow_us, max_us, upload_waits;
  u16 slow_port;
  u8 stopped;
  u8 last_cmd;               /* the last request that failed, and with what */
  u16 last_err;
  u32 calls, errors, sectors, again, us_read, plays;
  u16 discs;                 /* how often another one came */
} cd_stats;
static cd_stats st;

#ifdef CD_QEMU
#define IT8TSR_HW "cd8888_qemu.c"
#endif
#include "it8tsr.h"
#define BUS_LOOK ((u16)(it8_alias + CD_BASE + 1u))
#define BUS_BYTES
#include "it8bus.h"

#pragma pack(push, 1)
typedef struct request {
  u8 len, unit, cmd;
  u16 status;
  u8 rsv[8];
  u8 mode;                   /* 0Dh: 0 = sector numbers, 1 = minute, second, frame */
  u32 buf;                   /* 0Eh; play: the start */
  u16 count;                 /* 12h; play: the number of sectors, 32 bits */
  u32 start;                 /* 14h */
  u8 raw;                    /* 18h */
} request;
#pragma pack(pop)
#define W(p, o) (*(u16 IT8_FAR *)((p) + (o)))
#define D(p, o) (*(u32 IT8_FAR *)((p) + (o)))

/* What DOS has a pointer to; cd8888 /s and /u find the rest from here. */
typedef struct cd_front {
  u32 next;
  u16 attr, strategy, entry;
  char name[8];
  u16 zero;
  u8 letter, units;          /* the letter is for MSCDEX to fill in */
  u8 code[18];
  char id[8];
  u16 psp;
  cd_stats IT8_FAR *stats;
  u8 IT8_FAR *stack;
  char version[13];
} cd_front;
static cd_front front;

static request IT8_FAR *rq;           /* DOS's, from the strategy call */
static isa8888_backend be;
static volatile int busy;
static u8 stk[CD_STACK];


/* ---- the disc ---- */

static struct {
  u8 there, changed, first, last;     /* changed: not told yet */
  u8 playing, paused;
  u32 total;                          /* sectors, where the lead-out starts */
  u32 from, to;                       /* the music that plays, or where a pause left it */
  u8 volume[8];
} cd = { 0, 1, 0, 0, 0, 0, 0, 0, 0, { 0, 255, 1, 255, 2, 255, 3, 255 } };

#define PORT ((u16)(it8_alias + CD_BASE))

#define RQ_DONE 0x0100u
#define RQ_BUSY 0x0200u
#define RQ_ERR(n) (0x8100u | (n))
#define E_UNIT 1u
#define E_NOT_READY 2u
#define E_COMMAND 3u
#define E_NOT_FOUND 8u
#define E_READ 11u
#define E_GENERAL 12u
#define E_CHANGED 15u

/* What the drive says now: another disc, no disc, music over?  0 = it answered. */
static int look(void) {
  u8 s, code = 0;
  if (isa8888_mke_status(&be, PORT, &s) != 0)
    return 1;
  if ((s & ISA8888_MKE_ERROR) && isa8888_mke_errors(&be, PORT, &code) != 0)
    return 1;
  if (code == ISA8888_MKE_CHANGED || cd.there != ((s & ISA8888_MKE_DISC) != 0)) {
    if (cd.there || code)
      cd.changed = 1;
    cd.there = 0;
    cd.playing = cd.paused = 0;
    cd.from = cd.to = 0;
    if ((s & ISA8888_MKE_DISC) && isa8888_mke_info(&be, PORT, &cd.first, &cd.last, &cd.total) == 0 && cd.first && cd.total) {
      cd.there = 1;
      st.discs++;
    }
  }
  if (cd.playing && !(s & ISA8888_MKE_PLAYING))
    cd.playing = 0;
  return 0;
}

static u32 to_red(u32 lba) {          /* minute, second, frame: the frame is the low byte */
  lba += 150u;
  return lba / 4500u << 16 | (u32)((u16)(lba % 4500u) / 75u) << 8 | (u16)(lba % 75u);
}
static u32 from_red(u32 r) {
  u32 f = ((r >> 16 & 0xFFu) * 60u + (r >> 8 & 0xFFu)) * 75u + (r & 0xFFu);
  return f > 150u ? f - 150u : 0;
}

static u16 read_long(void) {
  u32 lba = rq->mode == 1 ? from_red(rq->start) : rq->start, t = now32();
  u16 n = rq->count, m, bseg = (u16)(rq->buf >> 16), boff = (u16)rq->buf, r = RQ_DONE;
  unsigned bad = 0;
  if (rq->mode > 1u || rq->raw)
    return RQ_ERR(E_COMMAND);
  rq->count = 0;
  if (look())
    return RQ_ERR(E_NOT_READY);
  if (!cd.there)
    return RQ_ERR(E_NOT_READY);
  if (n && (lba >= cd.total || n > cd.total - lba))
    return RQ_ERR(E_NOT_FOUND);
  while (n) {
    bseg += boff >> 4;                /* a place inside one segment for each part */
    boff &= 15u;
    m = n > CD_CHUNK ? CD_CHUNK : n;
    if (isa8888_mke_read(&be, PORT, lba, m, (u8 IT8_FAR *)MK_FP(bseg, boff)) != 0) {
      u16 was = st.discs;
      if (look() || !cd.there) {
        r = RQ_ERR(E_NOT_READY);
        break;
      }
      if (st.discs != was) {
        r = RQ_ERR(E_CHANGED);
        break;
      }
      if (++bad >= 3u) {
        r = RQ_ERR(E_READ);
        break;
      }
      st.again++;
      continue;
    }
    rq->count += m;
    st.sectors += m;
    lba += m;
    n -= m;
    bseg += m * 128u;
  }
  st.us_read += now32() - t;
  return r;
}

/* ---- music ---- */

static u16 play(void) {
  u32 at = rq->mode == 1 ? from_red(rq->buf) : rq->buf, n = D((u8 IT8_FAR *)rq, 0x12);
  cd.playing = cd.paused = 0;
  if (look() || !cd.there)
    return RQ_ERR(E_NOT_READY);
  if (at >= cd.total)
    return RQ_ERR(E_NOT_FOUND);
  if (n > cd.total - at)
    n = cd.total - at;
  if (!n)
    return RQ_DONE;
  if (isa8888_mke_play(&be, PORT, at, at + n) != 0) {
    (void)look();                     /* a data track: its error is read, and forgotten */
    return RQ_ERR(E_GENERAL);
  }
  st.plays++;
  cd.playing = 1;
  cd.from = at;
  cd.to = at + n;
  return RQ_DONE;
}

/* The first stop is a pause, the second one ends it. */
static u16 stop(void) {
  u8 track;
  u32 at, rel;
  if (look())
    return RQ_ERR(E_NOT_READY);
  if (cd.playing) {
    if (isa8888_mke_where(&be, PORT, &track, &at, &rel) == 0)
      cd.from = at;
    if (isa8888_mke_pause(&be, PORT, 0) != 0)
      return RQ_ERR(E_GENERAL);
    cd.playing = 0;
    cd.paused = 1;
    return RQ_DONE;
  }
  if (cd.paused)
    (void)isa8888_mke_stop(&be, PORT);
  cd.paused = 0;
  cd.from = cd.to = 0;
  return RQ_DONE;
}

static u16 resume(void) {
  if (look() || !cd.there)
    return RQ_ERR(E_NOT_READY);
  if (!cd.paused || cd.from >= cd.to)
    return RQ_ERR(E_GENERAL);
  /* from the start again: a file read meanwhile may have ended the pause */
  if (isa8888_mke_play(&be, PORT, cd.from, cd.to) != 0) {
    (void)look();
    return RQ_ERR(E_GENERAL);
  }
  cd.paused = 0;
  cd.playing = 1;
  return RQ_DONE;
}

/* ---- questions ---- */

static u16 ask(void) {
  u8 IT8_FAR *b = (u8 IT8_FAR *)rq->buf;
  u8 track, data;
  u32 at, rel, begin;
  switch (b[0]) {
  case 0: D(b, 1) = (u32)(void IT8_FAR *)&front; return RQ_DONE;
  case 4: _fmemcpy(b + 1, cd.volume, 8); return RQ_DONE;
  case 5: b[1] = 0; return RQ_DONE;
  case 7: W(b, 2) = b[1] ? 2352u : 2048u; return RQ_DONE;
  }
  if (look())
    return RQ_ERR(E_NOT_READY);
  switch (b[0]) {
  case 1:
    if (isa8888_mke_where(&be, PORT, &track, &at, &rel) != 0)
      return RQ_ERR(E_NOT_READY);
    D(b, 2) = b[1] == 1 ? to_red(at) : at;
    return RQ_DONE;
  case 6:                              /* not locked, plays music, both ways to count; bit 11: no disc */
    D(b, 1) = 0x0212ul | (cd.there ? 0 : 0x0800ul);
    return RQ_DONE;
  case 9:
    b[1] = cd.changed ? 0xFF : cd.there ? 1 : 0;
    if (cd.there)
      cd.changed = 0;
    return RQ_DONE;
  case 15:
    W(b, 1) = cd.paused;
    D(b, 3) = to_red(cd.from);
    D(b, 7) = to_red(cd.to);
    return RQ_DONE;
  }
  if (!cd.there)
    return RQ_ERR(E_NOT_READY);
  switch (b[0]) {
  case 8: D(b, 1) = cd.total; return RQ_DONE;
  case 10:
    b[1] = cd.first;
    b[2] = cd.last;
    D(b, 3) = to_red(cd.total);
    return RQ_DONE;
  case 11:
    if (b[1] < cd.first || b[1] > cd.last || isa8888_mke_track(&be, PORT, b[1], &at, &data) != 0)
      return RQ_ERR(E_NOT_FOUND);
    D(b, 2) = to_red(at);
    b[6] = data ? 0x41 : 0x01;
    return RQ_DONE;
  case 12:
    if (isa8888_mke_where(&be, PORT, &track, &at, &rel) != 0)
      return RQ_ERR(E_NOT_READY);
    if (isa8888_mke_track(&be, PORT, track, &begin, &data) != 0)
      data = 0;
    b[1] = data ? 0x41 : 0x01;
    b[2] = (u8)(track / 10u << 4 | track % 10u);
    b[3] = 1;
    rel = to_red(rel) - 0x0200ul;      /* to_red() counts the disc's first two seconds */
    b[4] = (u8)(rel >> 16); b[5] = (u8)(rel >> 8); b[6] = (u8)rel;
    b[7] = 0;
    at = to_red(at);
    b[8] = (u8)(at >> 16); b[9] = (u8)(at >> 8); b[10] = (u8)at;
    return RQ_DONE;
  }
  return RQ_ERR(E_COMMAND);
}

static u16 tell(void) {
  u8 IT8_FAR *b = (u8 IT8_FAR *)rq->buf;
  switch (b[0]) {
  case 0: case 1: case 5: return RQ_DONE;   /* tray and lock: an image has none */
  case 2:
    (void)isa8888_mke_stop(&be, PORT);
    cd.playing = cd.paused = 0;
    cd.from = cd.to = 0;
    return look() ? RQ_ERR(E_NOT_READY) : RQ_DONE;
  case 3: _fmemcpy(cd.volume, b + 1, 8); return RQ_DONE;   /* kept, not done: the card has no command for it */
  }
  return RQ_ERR(E_COMMAND);
}

static u16 caller_if;

static void __far work(void) {
  u16 r = RQ_DONE;
  _enable();                  /* as a BIOS does: under a DOS extender DOS often calls with interrupts off,
                                 and a sound program's would wait for the whole read */
  st.calls++;
  if (stopped)
    r = RQ_ERR(E_NOT_READY);
  else if (rq->unit && rq->cmd >= 128u)
    r = RQ_ERR(E_UNIT);
  else switch (rq->cmd) {
  case 3: r = ask(); break;
  case 12: r = tell(); break;
  case 7: case 11: case 13: case 14: break;   /* flush, open, close */
  case 128: r = read_long(); break;
  case 130: case 131: break;                  /* read ahead, seek: nothing waits for the head */
  case 132: r = play(); break;
  case 133: r = stop(); break;
  case 136: r = resume(); break;
  default: r = RQ_ERR(E_COMMAND); break;
  }
  if (r & 0x8000u) {
    st.errors++;
    st.last_cmd = rq->cmd;
    st.last_err = r;
  }
  rq->status = cd.playing ? r | RQ_BUSY : r;
}

/* DOS or MSCDEX calls it right after the strategy call; every register comes back. */
static void __far __loadds dev_interrupt(void) {
  if (busy) {
    rq->status = RQ_ERR(E_NOT_READY);
    return;
  }
  busy = 1;
  caller_if = irq_off();
  on_stack(work, (unsigned)FP_OFF(stk) + CD_STACK);
  busy = 0;
  irq_back(caller_if);
}

/* ---- the program part ---- */
#pragma code_seg("TRANS_TEXT", "TRANS")

/* Where DOS's list of devices starts: the NUL device's pointer to the next one. */
static u32 IT8_FAR *devices(void) {
  union REGS o;
  struct SREGS s;
  o.h.ah = 0x52;
  int86x(0x21, &o, &o, &s);
  return (u32 IT8_FAR *)MK_FP(s.es, o.x.bx + (_osmajor < 3 ? 0x17u : _osmajor == 3 && _osminor == 0 ? 0x28u : 0x22u));
}

/* *link = what points to it */
static cd_front IT8_FAR *resident(u32 IT8_FAR **link) {
  u32 IT8_FAR *p = devices();
  unsigned n;
  for (n = 0; n < 200u && (u16)*p != 0xFFFFu; ++n) {
    cd_front IT8_FAR *f = (cd_front IT8_FAR *)*p;
    if (!_fmemcmp(f->name, CD_NAME, 8) && !_fmemcmp(f->id, "cd8888", 7)) {
      if (link)
        *link = p;
      return f;
    }
    p = (u32 IT8_FAR *)*p;
  }
  return NULL;
}

/* MSCDEX or SHSUCDX has a drive letter on it */
static int in_use(cd_front IT8_FAR *f) {
  union REGS q;
  struct SREGS s;
  static u8 list[26 * 5];
  unsigned i, n;
  memset(&q, 0, sizeof q);
  q.x.ax = 0x1500;
  int86(0x2F, &q, &q);
  n = q.x.bx;
  if (!n || n > 26u)
    return 0;
  segread(&s);
  s.es = FP_SEG(list);
  q.x.ax = 0x1501;
  q.x.bx = FP_OFF(list);
  int86x(0x2F, &q, &q, &s);
  for (i = 0; i < n; ++i)
    if (*(u32 *)(list + i * 5u + 1u) == (u32)f)
      return 1;
  return 0;
}

static int show(void) {
  cd_front IT8_FAR *f = resident(NULL);
  cd_stats s;
  static char v[13];
  unsigned free_stk = 0;
  if (!f) {
    say("cd8888 is not loaded.\r\n");
    return 1;
  }
  _fmemcpy(&s, f->stats, sizeof s);
  _fmemcpy(v, f->version, 13);
  while (free_stk < CD_STACK && f->stack[free_stk] == 0xA5)
    ++free_stk;
  say("The PicoGUS's CD-ROM drive is the device CD8888 (");
  say(v);
  say_n(")\r\nread                ", s.sectors * 2u, 10);
  say(" KB");
  if (s.us_read / 1000u)
    say_n(" at ", (u32)((uint64_t)s.sectors * 2000000ul / s.us_read), 10), say(" KB/s");
  say_n(", ", s.again, 10);
  say_n(" times asked again\r\npieces of music     ", s.plays, 10);
  say_n("\r\ndiscs seen          ", s.discs, 10);
  say_n("\r\nrequests            ", s.calls, 10);
  say_n(", ", s.errors, 10);
  say(" failed");
  if (s.errors) {
    say_n(" (the last: number ", s.last_cmd, 10);
    say_n(", error ", s.last_err & 0xFFu, 10);
    say(")");
  }
  say_n("\r\ncard accesses       ", s.accesses, 10);
  say_n(", the slowest took ", s.max_us, 10);
  say_n(" us\r\nwaited              ", s.upload_waits, 10);
  say_n(" times for a sound upload\r\nstack never used    ", free_stk, 10);
  if (s.stopped && s.slow_us) {
    say_n("\r\nSTOPPED: an access at ", s.slow_port, 16);
    say_n("h took ", s.slow_us, 10);
    say(" us. Power off at the wall for 30 seconds.");
  } else if (s.stopped || (share_open() && sh->stopped))
    say("\r\nSTOPPED by another driver on this card. Power off at the wall for 30 seconds.");
  say("\r\n");
  return s.stopped ? 2 : 0;
}

static int unload(void) {
  u32 IT8_FAR *link;
  cd_front IT8_FAR *f = resident(&link);
  if (!f) {
    say("cd8888 is not loaded.\r\n");
    return 1;
  }
  if (in_use(f)) {
    say("Its drive letter is still there: shsucdx /U first.\r\n");
    return 1;
  }
  _disable();
  *link = f->next;
  _enable();
  _fmemset(f->id, 0, 8);
  if (share_open()) {
    sh->cd = 0;
    if ((sh->guard & 0xFFFu) == CD_BASE + 1u)
      sh->guard = IT8SH_LOOK(it8_alias);
  }
  free_program(f->psp);
  say("cd8888 is out of memory.\r\n");
  return 0;
}

/* From here on DOS knows the device. */
static void enter_device(void) {
  u32 IT8_FAR *p = devices();
  u8 *k = front.code;
  /* strategy: keep ES:BX.  interrupt: go to dev_interrupt() */
  k[0] = 0x2E; k[1] = 0x89; k[2] = 0x1E; *(u16 *)(k + 3) = FP_OFF(&rq);
  k[5] = 0x2E; k[6] = 0x8C; k[7] = 0x06; *(u16 *)(k + 8) = (u16)(FP_OFF(&rq) + 2u);
  k[10] = 0xCB;
  k[11] = 0xEA; *(u32 *)(k + 12) = (u32)(void __far *)dev_interrupt;
  front.attr = 0xC800u;                /* a character device with IOCTL, open and close */
  front.strategy = FP_OFF(k);
  front.entry = (u16)(FP_OFF(k) + 11u);
  memcpy(front.name, CD_NAME, 8);
  front.units = 1;
  memcpy(front.id, "cd8888", 7);
  front.psp = _psp;
  front.stats = &st;
  front.stack = stk;
  _disable();
  front.next = *p;                     /* right behind the NUL device */
  *p = (u32)(void IT8_FAR *)&front;
  _enable();
}

int main(void) {
  int argc, i, rc;
  u32 t;
  char **argv = trans_argv;
  const char __far *a;
  trans_keep((unsigned)FP_SEG((void __far *)main));
  argc = trans_args();
  for (i = 1; i < argc; ++i) {
    if (!stricmp(argv[i], "/u"))
      return unload();
    if (!stricmp(argv[i], "/s"))
      return show();
    say("cd8888: the CD-ROM drive of a PicoGUS on an ISA8888, for SHSUCDX or MSCDEX\r\n"
        "  it8dos setup         first, once after the PC was switched on\r\n"
        "  cd8888               load it\r\n"
        "  shsucdx /D:CD8888    then the drive letter\r\n"
        "  cd8888 /s            what it did so far\r\n"
        "  cd8888 /u            take it out of memory\r\n");
    return strcmp(argv[i], "/?") ? 1 : 0;
  }
  if (resident(NULL)) {
    say("cd8888 is loaded already.\r\n");
    return 0;
  }
  a = trans_env("IT8ALIAS");
  if (a && *a)
    it8_alias = (u16)(strtoul(a, NULL, 16) & 0xF000u);
  if (old_gus8888()) {
    say("This gus8888 is an old one that does not share the card. Use all from the same build.\r\n");
    return 1;
  }
  if (!clock_start()) {
    say("The CPU's clock counter does not work here. Nothing was changed.\r\n");
    return 1;
  }
#ifdef CD_QEMU
  if (!cd_qemu())
    return 1;
#else
  if (!find_it8888())
    return 1;
#endif
  if (pg8888_here())
    return 1;
  if (!share_open()) {
    say("Not enough memory, or drivers of different versions. Use all from the same build.\r\n");
    return 1;
  }
  if (sh->stopped) {
    say("The card took too long to answer before. Power off at the wall for 30 seconds.\r\n");
    return 1;
  }
  memset(&be, 0, sizeof be);
  be.port_read = p_r8;
  be.port_write = p_w8;
  be.now_us = p_now;
  rc = isa8888_mke_open(&be, PORT, front.version);
  for (t = now32(); !rc && !(rc = look()) && !cd.there && now32() - t < CD_WAIT_US;) {
    u32 k = now32();
    while (now32() - k < 100000ul) {
    }
  }
  if (rc) {
    say(stopped ? "The card took too long to answer. Power off at the wall for 30 seconds.\r\n"
                : "No CD-ROM drive answers at 250h. The PicoGUS has one in its Sound Blaster and USB modes: it8dos mode sb\r\n");
    return 1;
  }
  sh->cd = 1;
  if (!sh->guard)
    sh->guard = BUS_LOOK;
  memset(stk, 0xA5, sizeof stk);
  enter_device();
  _dos_freemem(*(u16 IT8_FAR *)MK_FP(_psp, 0x2C));
  *(u16 IT8_FAR *)MK_FP(_psp, 0x2C) = 0;
  {
    /* what stays ends before the C stack, and TRANS_TEXT is behind that */
    u16 paras = (u16)(FP_SEG(&st) + ((_STACKLOW + 15u) >> 4) - _psp);
    say("The PicoGUS's CD-ROM drive (");
    say(front.version);
    say(") is the device CD8888 now, ");
    if (cd.there) {
      say_n("with a disc of ", cd.total / 512u, 10);
      say_n(" MB and ", cd.last, 10);
      say(cd.last == 1 ? " track.\r\n" : " tracks.\r\n");
    } else
      say("with no disc in it yet.\r\n");
    say_n("cd8888 uses ", paras / 64u + 1u, 10);
    say(" KB; cd8888 /u takes it out. For the drive letter: shsucdx /D:CD8888\r\n");
    _dos_keep(0, paras);
  }
  return 0;
}
