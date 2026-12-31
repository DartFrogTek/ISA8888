/* SPDX-License-Identifier: MIT */
/*
 * hd8888 - the hard disk on an ISA8888's SCSI card as a drive letter, a resident
 * program for real-mode DOS (DOS 5 and later, FreeDOS).
 *
 *   it8dos setup scsi         once per boot, first after the PC was switched on
 *   hd8888                    the disk is the next free drive letter
 *   hd8888 e:                 ... or this one
 *   hd8888 /s                 what it did so far
 *   hd8888 /u                 take it out of memory again
 *
 * The card is a UMAX UDS-IS11 or another with a 53C400(A), the disk whatever is
 * on its cable, such as a BlueSCSI with an image on its SD card.  DOS uses its
 * first FAT12 or FAT16 partition.
 *
 * The SCSI card works by port access alone, for milliseconds at a time.  On the
 * ISA8888 that the sound, floppy and network drivers use it keeps their rules about
 * who touches a card when (it8bus.h, it8share.h).  On a second one
 * (`it8dos -c 2 setup scsi`) it has an ISA bus of its own, and none of that applies.
 * Interrupts stay on either way: the music plays on while a file loads.
 *
 * DOS gives out drive letters when it starts, before there is a chance to set the
 * bridge up.  So this program enters its block device itself, as DOS would have:
 * a device header, a drive parameter block at the end of DOS's list, and the
 * drive's place in the current directory structure.  DOS asks for sectors, and
 * core/cards/isa8888_scsi_disk.c moves them.  Every sector written is read back
 * and compared before DOS hears "done"; nothing waits in memory.
 *
 * One port access of 20 ms or more stops all of them until the PC is powered
 * off (behind an ASM1083 the next one would freeze the PC).
 *
 * HD_IDE: the same for a disk on an IDE port (id8888.c).
 * HD_RAM: extended memory in place of a card (rd8888.c).
 * HD_QEMU: a simulated card and disk (hd8888_qemu.c).
 */
#include "dos_it8888.h"

#include <stdlib.h>
#include <string.h>

/* Only the part that loads, shows and unloads needs what is in TRANS_TEXT: it lies
   behind the data and the stack and does not stay in memory (it8tsr.h). */
#pragma code_seg("TRANS_TEXT", "TRANS")
#ifdef HD_RAM
#define TRANS_NO_ENV
#define IT8TSR_NO_CARD
#endif
#include "it8trans.h"
#ifndef HD_RAM
#include "../../../core/hw/it8888_cfg.c"
#include "../../../core/hw/pci_path.c"
#include "../../../core/hw/setup.c"
#endif
#ifdef HD_IDE
#ifndef HD_QEMU
#include "../../../core/cards/isa8888_mem.c"
#include "../../../core/cards/isa8888_gf1.c"
#undef W
#include "../../../core/cards/isa8888_find.c"
#include "../../../core/cards/isa8888_pnp.c"
#endif
#include "../../../core/cards/isa8888_part.h"
#endif
#pragma code_seg()
#ifndef HD_RAM
#include "../../../core/cards/isa8888_fat16.h"
#endif
#ifdef HD_RAM
#include "rd8888_ram.h"
#elif defined(HD_IDE)
#include "../../../core/cards/isa8888_ide.c"
#include "../../../core/cards/isa8888_ide_disk.c"
#define DISK isa8888_ide_disk
#define DISK_MAX ISA8888_ID_MAX
#define disk_read isa8888_ide_disk_read
#define disk_write isa8888_ide_disk_write
#define disk_partition isa8888_part_find
#define HD_NAME "ID8888"
#define HD_ME "id8888"
#define HD_KIND "IDE"
#define HD_SETUP "setup"
#define HD_OPEN ISA8888_OPEN_IDE
#define HD_LOOK 0x7EEu               /* 3EEh as the PC sees it: the drive's second status */
#define HD_FORMAT "ISAIDE"
#define BT_KIND 1u
#else
#define ISA8888_SCSI_SMALL
#include "../../../core/cards/isa8888_scsi.c"
#include "../../../core/cards/isa8888_scsi_disk.c"
#define DISK isa8888_scsi_disk
#define DISK_MAX ISA8888_SD_MAX
#define disk_read isa8888_scsi_disk_read
#define disk_write isa8888_scsi_disk_write
#define disk_partition isa8888_scsi_disk_partition
#define HD_NAME "HD8888"
#define HD_ME "hd8888"
#define HD_KIND "SCSI"
#define HD_SETUP "setup scsi"
#define HD_OPEN ISA8888_OPEN_SCSI
#define HD_FORMAT "ISASCSI"
#define BT_KIND 2u
#endif

#define HD_VERSION    0x0101u
#define HD_SLOW_US    20000ul      /* one bus access this slow: stop for good */
#define HD_STACK      3072u
#if !defined(HD_IDE) && !defined(HD_RAM)
#define HD_BASE       0x340u        /* where the card is told to answer on its ISA bus, if 280h is closed and no GUS has it */
#endif

typedef struct hd_stats {
  u32 calls, errors;
  u8 last_fn;                /* the last call that failed, and with what */
  u16 last_err;
  u8 stopped;
  u16 slow_port;
  u32 slow_us, max_us, accesses;
  u32 us_read, us_write;     /* time spent */
  u32 upload_waits;          /* for the sound card's memory */
} hd_stats;

#pragma pack(push, 1)
typedef struct dev_header {
  u32 next;
  u16 attr, strategy, entry;
  u8 units;
  char name[7];
} dev_header;
typedef struct request {
  u8 len, unit, cmd;
  u16 status;
  u8 rsv[8];
  u8 media;                  /* 0Dh; removable media and so on have nothing here */
  u32 buf;                   /* 0Eh; media check: the answer is its first byte */
  u16 count, start;          /* 12h, 14h; build BPB: a pointer to the BPB at 12h */
  u32 volume;
  u32 big_start;             /* 1Ah */
} request;
typedef struct dpb {         /* DOS 4 and later; from 21h on only DOS 7.1 and FreeDOS with FAT32 */
  u8 drive, unit;
  u16 bytes;
  u8 cluster_mask, cluster_shift;
  u16 reserved;
  u8 fats;
  u16 root_entries, data, max_cluster, per_fat, root;
  u32 dev;                   /* 13h */
  u8 media, access;          /* 17h, 18h: FFh = not used yet */
  u32 next;                  /* 19h: offset FFFFh = the last */
  u8 rest[0x3D - 0x1D];
} dpb;
#pragma pack(pop)

struct hd_block;
/* What DOS calls; hd8888 /s and /u find the rest from here. */
typedef struct hd_front {
  dev_header h;
  u8 code[18];
  char id[8];
  struct hd_block IT8_FAR *b;
} hd_front;
/* DOS keeps pointers to this one too. */
typedef struct hd_block {
  u16 version;
  u16 psp;
  u8 drive;                  /* 0 = A: */
  u8 leaving;                /* tell DOS that the disk was changed: forget its sectors */
  u16 letters;               /* 1 = DOS's count of block devices went up */
  dpb d;
  u8 bpb[64];
  hd_stats IT8_FAR *stats;
  DISK disk;
  u32 first, size;           /* the partition */
  u8 type;
  u8 readonly;
  u16 port;                  /* the block, 8000h or 9000h ... */
  u8 with;                   /* other drivers use it too */
  u8 stk[HD_STACK];
} hd_block;
static hd_block hd;
#ifndef HD_QEMU
static hd_front front;
#endif

static hd_stats st;
#ifdef HD_QEMU
#define IT8TSR_HW "hd8888_qemu.c"
#endif
#define IT8TSR_OWN_FIND
#include "it8tsr.h"

static request IT8_FAR *rq;           /* DOS's, from the strategy call */
#ifndef HD_RAM
static isa8888_backend be;
#endif
static volatile int busy;

/* ---- the platform: every access timed with interrupts off, so an interrupt
   program's time never counts as a slow bus ---- */

static uint64_t p_now(void *c) {
  u32 t[2];
  (void)c;
  rdtsc_to(t);
  return (uint64_t)t[1] * tsc_mult + (((uint64_t)t[0] * tsc_mult) >> 32);
}

#ifndef HD_RAM
static u32 most;                      /* the slowest access so far, in counts */

static void took(const u32 *t0, u16 where) {
  u32 t[2], n;
  rdtsc_to(t);
  n = t[0] - t0[0];
  if (t[1] - t0[1] != (u32)(t[0] < t0[0]))
    n = 0xFFFFFFFFul;
#ifdef HD_QEMU
  n -= hq_lost[0];           /* the time of the PC's own disk behind the simulated one */
  hq_lost[0] = 0;
#endif
  st.accesses++;
  /* counts, not microseconds: this runs for every two bytes */
  if (n > most) {
    most = n;
    st.max_us = (u32)(((uint64_t)n * tsc_mult) >> 32);
    if (st.max_us >= HD_SLOW_US && !stopped) {
      stopped = 1;
      st.stopped = 1;
      st.slow_us = st.max_us;
      st.slow_port = where;
    }
  }
}

#define ACCESS(what, port) \
  unsigned fl; \
  u32 t[2]; \
  (void)c; \
  if (stopped) \
    return 1; \
  fl = irq_off(); \
  rdtsc_to(t); \
  what; \
  took(t, port); \
  irq_back(fl); \
  return stopped

/* an ISA8888 of its own */
static int o_r8(void *c, uint16_t p, uint8_t *v) { ACCESS(*v = hw_in8(p), p); }
static int o_w8(void *c, uint16_t p, uint8_t v) { ACCESS(hw_out8(p, v), p); }
static int o_r16(void *c, uint16_t p, uint16_t *v) { ACCESS(*v = hw_in16(p), p); }
static int o_w16(void *c, uint16_t p, uint16_t v) { ACCESS(hw_out16(p, v), p); }

/* The one of the other drivers.  The read behind a write is the Sound Blaster's status:
   the SCSI chip's own hangs when it is asked right behind an access (isa8888_scsi.c,
   nc_cs_wait), the likely reason why it fell off the bus next to a playing one on 2026-12-29. */
#define BUS_OWN_NOW
#ifndef HD_LOOK
#define HD_LOOK 0x220u
#endif
#define BUS_LOOK ((u16)(it8_alias + HD_LOOK))
#ifdef HD_IDE
#define HD_BIT IT8SH_ID
#else
#define HD_BIT IT8SH_HD
#endif
#ifdef HD_QEMU
#define BUS_LOST(n) ((n) -= hq_lost[0], hq_lost[0] = 0)
#endif
#include "it8bus.h"
#endif

/* ---- the block device ---- */

#define RQ_DONE 0x0100u
#define RQ_ERR(n) (0x8100u | (n))
#define E_PROTECT 0u
#define E_UNIT 1u
#define E_NOT_READY 2u
#define E_COMMAND 3u
#define E_NOT_FOUND 8u
#define E_WRITE 10u
#define E_READ 11u

static u16 sectors(int wr) {
  u32 lba = rq->start == 0xFFFFu && rq->len > 0x1Au ? rq->big_start : rq->start, t = (u32)p_now(NULL);
  unsigned n = rq->count, m;
  u16 bseg = (u16)(rq->buf >> 16), boff = (u16)rq->buf;
  int rc = 0;
  rq->count = 0;
  if (wr && hd.readonly)
    return RQ_ERR(E_PROTECT);
  if (lba >= hd.size || n > hd.size - lba)
    return RQ_ERR(E_NOT_FOUND);
  while (n && !rc) {
    /* a place inside one segment for each part */
    bseg += boff >> 4;
    boff &= 15u;
    m = n > DISK_MAX ? DISK_MAX : n;
    rc = wr ? disk_write(&hd.disk, hd.first + lba, m, (const u8 IT8_FAR *)MK_FP(bseg, boff))
            : disk_read(&hd.disk, hd.first + lba, m, (u8 IT8_FAR *)MK_FP(bseg, boff));
    if (rc)
      break;
    rq->count += m;
    lba += m;
    n -= m;
    bseg += m * 32u;
  }
  t = (u32)p_now(NULL) - t;
  if (wr)
    st.us_write += t;
  else
    st.us_read += t;
  if (!rc)
    return RQ_DONE;
  if (rc < 0 || hd.disk.key == 2)
    return RQ_ERR(E_NOT_READY);
  return RQ_ERR(wr ? hd.disk.key == 7 ? E_PROTECT : E_WRITE : E_READ);
}

static u16 caller_if;

static void __far work(void) {
  u16 r = RQ_DONE;
  _enable();                  /* as a BIOS does: under a DOS extender DOS often calls with interrupts off,
                                 and a sound program's would wait for the whole read */
  st.calls++;
  if (rq->unit && rq->cmd != 0 && rq->cmd != 13 && rq->cmd != 14)
    r = RQ_ERR(E_UNIT);
  else switch (rq->cmd) {
  case 1:                    /* media check: 1 = not changed, FFh = changed */
    *(u8 IT8_FAR *)&rq->buf = hd.leaving ? 0xFF : 1;
    *(u32 IT8_FAR *)((u8 IT8_FAR *)&rq->buf + 1) = (u32)(void IT8_FAR *)"NO NAME    ";
    break;
  case 2:                    /* build BPB */
    *(u32 IT8_FAR *)&rq->count = (u32)(void IT8_FAR *)hd.bpb;
    break;
  case 4: r = sectors(0); break;
  case 8: case 9: r = sectors(1); break;
  case 13: case 14: break;   /* open, close */
  case 15: r = RQ_DONE | 0x0200u; break;   /* removable?  "busy" = no */
  case 23: case 24: rq->unit = 0; break;   /* one letter only */
  default: r = RQ_ERR(E_COMMAND); break;
  }
  if (r & 0x8000u) {
    if (rq->cmd == 4 || rq->cmd == 8 || rq->cmd == 9) {
      st.errors++;
      st.last_fn = rq->cmd;
      st.last_err = r;
    }
  }
  rq->status = r;
}

/* DOS calls it right after the strategy call; every register comes back. */
static void __far __loadds dev_interrupt(void) {
  if (busy) {                /* DOS does not do that; a program that calls drivers itself might */
    rq->status = RQ_ERR(E_NOT_READY);
    return;
  }
  busy = 1;
  caller_if = irq_off();
  on_stack(work, (unsigned)FP_OFF(hd.stk) + HD_STACK);
  busy = 0;
  irq_back(caller_if);
}

#ifdef BT_KIND
#include "id8888_int13.h"
#endif

/* ---- the program part ---- */
#pragma code_seg("TRANS_TEXT", "TRANS")

/* DOS's list of lists */
static u8 IT8_FAR *dos_lists(void) {
  union REGS o;
  struct SREGS s;
  o.h.ah = 0x52;
  int86x(0x21, &o, &o, &s);
  return (u8 IT8_FAR *)MK_FP(s.es, o.x.bx);
}
#define LL_DPB     0x00
#define LL_SFT     0x04
#define LL_CDS     0x16
#define LL_BLOCKS  0x20
#define LL_LAST    0x21
#define CDS_SIZE   0x58u
#define CDS_ATTR   0x43
#define CDS_DPB    0x45
#define W(p, o) (*(u16 IT8_FAR *)((p) + (o)))
#define P(p, o) (*(u8 IT8_FAR *IT8_FAR *)((p) + (o)))

static u8 IT8_FAR *cds_of(unsigned drive) { return P(dos_lists(), LL_CDS) + drive * CDS_SIZE; }

#define THE(h) (((hd_front IT8_FAR *)(h))->b)

/* The one in memory: its parameter block is in DOS's list, and its header has the name.
   *link = where DOS points to that parameter block */
static dev_header IT8_FAR *resident(u32 IT8_FAR **link) {
  u32 IT8_FAR *p = (u32 IT8_FAR *)(dos_lists() + LL_DPB);
  unsigned n;
  for (n = 0; n < 27u && (u16)*p != 0xFFFFu; ++n) {
    dpb IT8_FAR *d = (dpb IT8_FAR *)*p;
    hd_front IT8_FAR *h = (hd_front IT8_FAR *)d->dev;
    if (!_fmemcmp(h->id, HD_NAME, 7)) {
      if (link)
        *link = p;
      return &h->h;
    }
    p = &d->next;
  }
  return NULL;
}

#ifdef BT_KIND
static int find_partition(void);
#include "id8888_boot.h"
#endif

static void say_rate(const char *what, u32 sectors_, u32 us) {
  say_n(what, sectors_ / 2u, 10);
  say(" KB");
  if (us / 1000u)
    say_n(" at ", (u32)((uint64_t)sectors_ * 500000ul / us), 10), say(" KB/s");
}

#ifdef HD_RAM
static int show(void) {
  dev_header IT8_FAR *h = resident(NULL);
  static char l[2];
  hd_block IT8_FAR *b;
  if (!h) {
    say(HD_ME " is not loaded.\r\n");
    return 1;
  }
  b = THE(h);
  l[0] = (char)('A' + b->drive);
  say(l);
  say_n(": is a RAM disk (", b->disk.total / 2048u, 10);
  say(" MB)");
  say_rate("\r\nread                ", b->disk.n_read, b->stats->us_read);
  say_rate("\r\nwritten             ", b->disk.n_written, b->stats->us_write);
  say_n("\r\ncalls that failed   ", b->stats->errors, 10);
  say("\r\n");
  return b->stats->errors ? 2 : 0;
}

/* The driver for extended memory, and a block of it with an empty FAT16 disk in it:
   clusters of 2 KB, 512 entries in the main directory, one FAT. */
static int ram_open(u32 kb) {
  union REGS q;
  struct SREGS g;
  u8 *b = hd.stk;                       /* not in use yet */
  u32 v, i;
  u16 fat;
  q.x.ax = 0x4300;
  int86(0x2F, &q, &q);
  if (q.h.al != 0x80) {
    say("No extended memory: load JEMMEX (gusload does) or HIMEM first.\r\n");
    return 0;
  }
  q.x.ax = 0x4310;
  int86x(0x2F, &q, &q, &g);
  xms = ((u32)g.es << 16) | q.x.bx;
  v = xms_call(xms, 0x09, (u16)kb, NULL);
  if ((u16)v != 1u) {
    say_n("There are no ", kb, 10);
    say(" KB of extended memory in one piece. A smaller one: " HD_ME " kb=16384\r\n");
    return 0;
  }
  hd.disk.handle = (u16)(v >> 16);
  hd.disk.total = hd.size = kb * 2ul;
  fat = (u16)((kb / 2ul + 2ul + 255ul) / 256ul);
  memset(b, 0, 1024);
  b[0] = 0xEB; b[1] = 0x3C; b[2] = 0x90;
  memcpy(b + 3, "RD8888  ", 8);
  W(b, 11) = 512;
  b[13] = 4;
  W(b, 14) = 1;
  b[16] = 1;
  W(b, 17) = 512;
  if (hd.size < 65536ul)
    W(b, 19) = (u16)hd.size;
  else
    *(u32 *)(b + 32) = hd.size;
  b[21] = 0xF8;
  W(b, 22) = fat;
  W(b, 24) = 63;
  W(b, 26) = 16;
  b[36] = 0x80;
  b[38] = 0x29;
  memcpy(b + 43, "RAMDISK    FAT16   ", 19);
  W(b, 510) = 0xAA55u;
  memcpy(hd.bpb, b + 11, 25);
  v = disk_write(&hd.disk, 0, 1, b);
  memset(b, 0, 512);
  for (i = 1; i < 1ul + fat + 32u && !v; ++i) {
    W(b, 0) = i == 1 ? 0xFFF8u : 0;
    W(b, 2) = i == 1 ? 0xFFFFu : 0;
    v = disk_write(&hd.disk, i, 1, b);
  }
  if (v) {
    say("The memory driver refuses to copy.\r\n");
    (void)xms_call(xms, 0x0A, hd.disk.handle, NULL);
    return 0;
  }
  hd.disk.n_written = 0;
  return 1;
}
static void ram_free(u16 handle) {
  union REGS q;
  struct SREGS g;
  q.x.ax = 0x4310;
  int86x(0x2F, &q, &q, &g);
  (void)xms_call(((u32)g.es << 16) | q.x.bx, 0x0A, handle, NULL);
}
#else
static int show(void) {
  dev_header IT8_FAR *h = resident(NULL);
  hd_stats s;
  const DISK IT8_FAR *d;
  hd_block IT8_FAR *b = h ? THE(h) : NULL;
  unsigned free_stk = 0;
  static char l[2];
#ifdef BT_KIND
  if (!b)
    b = bt_here();
#endif
  if (!b) {
    say(HD_ME " is not loaded.\r\n");
    return 1;
  }
  _fmemcpy(&s, b->stats, sizeof s);
  d = &b->disk;
  while (free_stk < HD_STACK && b->stk[free_stk] == 0xA5)
    ++free_stk;
  l[0] = (char)('A' + b->drive);
  say(h ? l : "The PC started from this disk");
  say(h ? ": is the " HD_KIND " disk " : ": ");
  say(d->name);
#ifdef HD_IDE
  say(d->id ? " (slave" : " (master");
  say_n(", ", d->total / 2048u, 10);
  say(" MB");
#else
  say_n(" (ID ", d->id, 10);
  say_n(", ", d->total / 2048u, 10);
  say(!d->fast ? " MB, by hand" : d->s.how & ISA8888_SCSI_BYTES ? " MB, through the chip's buffer, a byte at a time"
                                                              : " MB, through the chip's buffer, 16 bits at a time");
#endif
  say(b->readonly ? ", read only)" : ")");
  say_rate("\r\nread                ", d->n_read, s.us_read);
  say_n(", ", d->n_cached / 2u, 10);
  say(" KB of it asked for from memory");
  say_rate("\r\nwritten, compared   ", d->n_written, s.us_write);
  say_n("\r\ncommands sent again ", d->n_again, 10);
#ifdef HD_IDE
  say_n("\r\nwritten again       ", d->n_rewritten, 10);
#else
  say_n(" (", d->n_refused, 10);
  say_n(" bad transfers, the card woken again ", d->n_woken ? d->n_woken - 1u : 0, 10);
  say_n(" times, ", d->n_lost, 10);
  say_n(" of them found off the bus)\r\nwritten again       ", d->n_rewritten, 10);
#endif
  say_n(" sectors that came back different\r\ncalls that failed   ", s.errors, 10);
  if (s.errors) {
    say_n("  (the last: function ", s.last_fn, 10);
    say_n(", error ", s.last_err & 0xFFu, 16);
    if (d->why) {
      say("h, ");
      say(d->why);
    }
    say(")");
  }
  say_n("\r\ncard accesses       ", s.accesses, 10);
  say_n("\r\nthe slowest took    ", s.max_us, 10);
  if (b->with) {
    say_n(" us\r\nwaited              ", s.upload_waits, 10);
    say(" times for the sound card's memory");
  } else
    say(" us");
  say_n("\r\nstack never used    ", free_stk, 10);
  if (s.stopped) {
    say_n("\r\nSTOPPED: an access at ", s.slow_port, 16);
    say_n("h took ", s.slow_us, 10);
    say(" us. Power off at the wall for 30 seconds.");
  } else if (b->with && share_find() && sh->stopped)
    say("\r\nSTOPPED: another card took too long to answer. Power off at the wall for 30 seconds.");
  else if (d->gone)
    say("\r\nThe card is gone: nothing is read or written any more. Power off at the wall for 30 seconds.");
  say("\r\n");
  return s.errors || s.stopped || d->gone ? 2 : 0;
}
#endif

/* a file or a directory of the drive that is still open */
static int in_use(const dpb IT8_FAR *d) {
  u8 IT8_FAR *t = P(dos_lists(), LL_SFT);
  unsigned i, n;
  for (n = 0; n < 32u && FP_OFF(t) != 0xFFFFu; ++n, t = P(t, 0))
    for (i = 0; i < W(t, 4); ++i) {
      u8 IT8_FAR *e = t + 6u + i * 0x3Bu;
      if (W(e, 0) && !(W(e, 5) & 0x8080u) && P(e, 7) == (u8 IT8_FAR *)d)
        return 1;
    }
  return 0;
}

static unsigned this_drive(void) {
  unsigned d;
  _dos_getdrive(&d);
  return d - 1u;
}

static int unload(void) {
  union REGS q;
  u32 IT8_FAR *link;
  dev_header IT8_FAR *h = resident(&link);
  u8 IT8_FAR *ll = dos_lists(), IT8_FAR *c;
  u32 IT8_FAR *p;
  hd_block IT8_FAR *b;
  unsigned n;
  if (!h) {
    say(HD_ME " is not loaded.\r\n");
    return 1;
  }
  b = THE(h);
  if (this_drive() == b->drive) {
    say("This is the drive you are on: go to another one first.\r\n");
    return 1;
  }
  if (in_use(&b->d)) {
    say("A file on the drive is still open.\r\n");
    return 1;
  }
  for (n = 0, p = (u32 IT8_FAR *)(ll + LL_LAST + 1); n < 200u && (u16)*p != 0xFFFFu && *p != (u32)h; ++n)
    p = (u32 IT8_FAR *)*p;
  if (*p != (u32)h) {
    say("DOS's list of devices is not as it was: " HD_ME " stays.\r\n");
    return 1;
  }
  bdos(0x0D, 0, 0);             /* what waits in DOS's buffers goes out */
  b->leaving = 1;               /* and then DOS forgets what it knows of the drive */
  q.h.ah = 0x36;
  q.h.dl = (u8)(b->drive + 1u);
  int86(0x21, &q, &q);
  c = cds_of(b->drive);
  _disable();
  W(c, CDS_ATTR) = 0;
  P(c, CDS_DPB) = NULL;
  *link = b->d.next;
  *p = h->next;
  if (b->letters)
    ll[LL_BLOCKS]--;
  _enable();
  _fmemset(((hd_front IT8_FAR *)h)->id, 0, 8);
#ifndef HD_RAM
  if (b->with && share_find()) {
    sh->disks &= (u8)~HD_BIT;
    if (sh->guard == (u16)(b->port + HD_LOOK))
      sh->guard = IT8SH_LOOK(b->port);
  }
#endif
#ifdef HD_RAM
  ram_free(b->disk.handle);
#endif
  free_program(b->psp);
  say(HD_ME " is out of memory, and its drive letter is free.\r\n");
  return 0;
}

#ifndef HD_RAM
/* The ISA8888 with the SCSI card: the one that was set up with "scsi". */
static int hd_open;                    /* ISA8888_OPEN_.. of its setup */
#ifndef HD_QEMU
static int find_scsi(void) {
  isa8888_setup_ops op;
  int any = 0, open;
  bus = dev = 0;
  fn = 0xFF;
  memset(&op, 0, sizeof op);
  op.cfg_read = su_rd;
  while (next_it8888()) {
    any = 1;
    it8_alias = (u16)(isa8888_cfg_ddma_base(cfg_rd32(bus, dev, fn, ISA8888_CFG_DDMA_CH01), 1) & 0xF000u);
    if (it8_alias && is_set_up() && isa8888_setup_state(&op, it8_alias, &open) == ISA8888_SETUP_READY && (open & HD_OPEN)) {
      hd_open = open;
      return 1;
    }
  }
  say(any ? "No ISA8888 is set up for the " HD_KIND " port in this boot. The first setup after the PC was switched on must be\r\n"
            "it8dos " HD_SETUP ", or for a second ISA8888 it8dos -c 2 " HD_SETUP ".\r\n"
          : "No IT8888 on the PCI bus.\r\n");
  return 0;
}
#else
static int find_scsi(void) { it8_alias = HDQ_ALIAS; hd_open = HDQ_OPEN; return 1; }
#endif

/* The ISA8888 that the other drivers use?  They go by IT8ALIAS, and may load later. */
static int shared(void) {
  const char *a = trans_env("IT8ALIAS");
  u16 first = a && *a ? (u16)(strtoul(a, NULL, 16) & 0xF000u) : 0x8000u;
  if (first == it8_alias)
    return 1;
  if (!share_find())
    return 0;
  return (sh->guard & 0xF000u) == it8_alias || (sh->net_port & 0xF000u) == it8_alias;
}

/* The partition and what its boot sector says. */
static int find_partition(void) {
  u8 *b = hd.stk;            /* not in use yet */
  DISK *d = &hd.disk;
  u32 total;
  int k;
  if (disk_read(d, 0, 1, b) != 0) {
    say("The disk's first sector cannot be read.\r\n");
    return 0;
  }
  k = disk_partition(b, &hd.first, &hd.size, &hd.type);
  if (k == 0) {
    say(hd.type == 0x0B || hd.type == 0x0C ? "The disk has a FAT32 partition. " HD_ME " needs FAT16 (2 GB at most).\r\n"
        : hd.type ? "The disk has no FAT16 partition among its first four.\r\n"
                  : "The disk is blank. " HD_FORMAT " C /FORMAT in DOSBox-X makes a DOS partition on it.\r\n");
    return 0;
  }
  if (k == 2)
    hd.size = d->total;
  if (hd.first >= d->total || disk_read(d, hd.first, 1, b) != 0) {
    say("The partition's first sector cannot be read.\r\n");
    return 0;
  }
  memset(hd.bpb, 0, sizeof hd.bpb);
  memcpy(hd.bpb, b + 11, 25);
  total = W(b, 19) ? W(b, 19) : *(u32 *)(b + 32);
  if (b[510] != 0x55 || b[511] != 0xAA || W(b, 11) != 512u || !b[13] || (b[13] & (b[13] - 1)) || !W(b, 14) || !b[16] || b[16] > 2u ||
      !W(b, 17) || !W(b, 22) || !total || total > hd.size || total > d->total - hd.first) {
    say("The partition is not formatted, or not in a way DOS can use.\r\n");
    return 0;
  }
  hd.size = total;
  return 1;
}
#endif

/* A free drive letter; `want` = 0 for the first. */
static int find_letter(int want) {
  u8 IT8_FAR *ll = dos_lists();
  unsigned i, last = ll[LL_LAST];
  static char l[2];
  for (i = want ? want - 'A' : 2; i < last; ++i) {
    if (W(P(ll, LL_CDS) + i * CDS_SIZE, CDS_ATTR) == 0) {
      hd.drive = (u8)i;
      return 1;
    }
    if (want)
      break;
  }
  if (want && i < last) {
    l[0] = (char)want;
    say(l);
    say(": is taken.\r\n");
  } else
    say("No free drive letter: put LASTDRIVE=Z in CONFIG.SYS (FDCONFIG.SYS).\r\n");
  return 0;
}

/* From here on DOS knows the drive. */
static void enter_drive(void) {
  union REGPACK g;
  u8 IT8_FAR *ll = dos_lists(), IT8_FAR *c;
  u32 IT8_FAR *p;
  u8 *k = front.code;
  /* strategy: keep ES:BX.  interrupt: go to dev_interrupt() */
  k[0] = 0x2E; k[1] = 0x89; k[2] = 0x1E; *(u16 *)(k + 3) = FP_OFF(&rq);
  k[5] = 0x2E; k[6] = 0x8C; k[7] = 0x06; *(u16 *)(k + 8) = (u16)(FP_OFF(&rq) + 2u);
  k[10] = 0xCB;
  k[11] = 0xEA; *(u32 *)(k + 12) = (u32)(void __far *)dev_interrupt;
  front.h.attr = 0x0802u;                  /* a block device: open and close, sector numbers of 32 bits */
  front.h.strategy = FP_OFF(k);
  front.h.entry = (u16)(FP_OFF(k) + 11u);
  front.h.units = 1;
  memcpy(front.h.name, HD_NAME, 7);
  memcpy(front.id, HD_NAME, 7);
  front.b = &hd;
  hd.version = HD_VERSION;
  hd.psp = _psp;
  hd.stats = &st;
  hd.port = it8_alias;

  memset(&g, 0, sizeof g);
  g.w.ax = 0x5300;                      /* from a BPB to a drive parameter block */
  g.w.ds = FP_SEG(hd.bpb);
  g.w.si = FP_OFF(hd.bpb);
  g.w.es = FP_SEG(&hd.d);
  g.w.bp = FP_OFF(&hd.d);
  g.w.cx = 0x4558;                      /* with the part for FAT32, if this DOS has one */
  g.w.dx = 0x4152;
  intr(0x21, &g);
  hd.d.drive = hd.drive;
  hd.d.unit = 0;
  hd.d.dev = (u32)(void IT8_FAR *)&front.h;
  hd.d.media = 0xF8;
  hd.d.access = 0xFF;
  hd.d.next = 0xFFFFFFFFul;

  c = P(ll, LL_CDS) + hd.drive * CDS_SIZE;
  for (p = (u32 IT8_FAR *)(ll + LL_DPB); (u16)*p != 0xFFFFu; p = &((dpb IT8_FAR *)*p)->next) {
  }
  _disable();
  front.h.next = *(u32 IT8_FAR *)(ll + LL_LAST + 1);      /* right behind the NUL device */
  *(u32 IT8_FAR *)(ll + LL_LAST + 1) = (u32)(void IT8_FAR *)&front.h;
  *p = (u32)(void IT8_FAR *)&hd.d;
  if (ll[LL_BLOCKS] == hd.drive) {
    ll[LL_BLOCKS]++;
    hd.letters = 1;
  }
  _fmemset(c, 0, CDS_SIZE);
  c[0] = (u8)('A' + hd.drive);
  c[1] = ':';
  c[2] = '\\';
  P(c, CDS_DPB) = (u8 IT8_FAR *)&hd.d;
  *(u32 IT8_FAR *)(c + 0x49) = 0xFFFFFFFFul;            /* no directory looked up yet */
  W(c, 0x4D) = 0xFFFF;
  W(c, 0x4F) = 2;
  W(c, CDS_ATTR) = 0x4000;                              /* a drive of DOS's own */
  _enable();
}

#ifdef HD_IDE
/* The disk at 1E8h, where the setup of a Plug and Play card puts it, or at 1F0h.  As
   isa8888_ide_disk_open. */
static int ide_look(int id) {
  static const u16 at[2][2] = { { 0x1E8, 0x3EE }, { 0x1F0, 0x3F6 } };
  int i, rc = 1;
  for (i = 0; i < 2 && rc > 0; ++i) {
    rc = isa8888_ide_disk_open(&hd.disk, &be, isa8888_setup_port(it8_alias, at[i][0]), isa8888_setup_port(it8_alias, at[i][1]), id);
    if (rc > 0 && hd.disk.s.status)          /* something is there, but no disk to use */
      break;
  }
  return rc;
}
static int ide_open(int id) {
  int rc = ide_look(id);
#ifndef HD_QEMU
  isa8888_found *f = (isa8888_found *)hd.stk;                /* not in use yet */
  isa8888_pnp *p = (isa8888_pnp *)(hd.stk + ((sizeof *f + 3u) & ~3u));
  typedef char fits[sizeof(isa8888_found) + sizeof(isa8888_pnp) + 4u <= HD_STACK ? 1 : -1];
  int i, open = 0, on = 0;
  isa8888_setup_ops op;
  if (rc <= 0 || hd.disk.s.status)
    return rc;
  if (hd.with && (sh->gus || sh->guard || sh->net_port || sh->cd)) {
    hd.disk.why = "the IDE port is off, and switching it on would disturb the drivers in memory: load " HD_ME " first";
    return rc;
  }
  memset(&op, 0, sizeof op);
  op.cfg_read = su_rd;
  if (isa8888_setup_state(&op, it8_alias, &open) != ISA8888_SETUP_READY || !(open & ISA8888_OPEN_PNP))
    return rc;
  if (isa8888_find_cards(&be, it8_alias, open, f) != 0 || isa8888_pnp_setup(&be, it8_alias, f, p) != 0)
    return -1;
  for (i = 0; i < p->n_parts && !on; ++i) {
    isa8888_pnp_part *t = &p->part[i];
    u16 want[2];
    if (t->id != 0x41D00600ul && t->compat != 0x41D00600ul)  /* PNP0600: IDE */
      continue;
    want[0] = isa8888_setup_port(it8_alias, 0x1E8);
    want[1] = isa8888_setup_port(it8_alias, 0x3EE);
    if (isa8888_pnp_switch_on(&be, it8_alias, p, t, want, 2) != 0)
      return -1;
    on = t->state == ISA8888_PNP_SET || t->state == ISA8888_PNP_ON;
    if (t->state == ISA8888_PNP_NO_FIT)
      hd.disk.why = "another card answers at the IDE port 1E8h or 3EEh, so it stays off";
  }
  if (on)
    rc = ide_look(id);
#endif
  return rc;
}
#endif

#ifdef HD_BASE
/* Does another card answer at `port` of the ISA bus?  A GUS at 240h has 340h too. */
static int taken(u16 port) {
  uint8_t v = 0xFF;
  int i;
  if (port == HD_BASE && (be.port_read(be.ctx, (u16)(it8_alias + 0x246u), &v) != 0 || v != 0xFF))
    return 1;
  for (i = 0; i < 16 && v == 0xFF; ++i)
    if (be.port_read(be.ctx, (u16)(it8_alias + port + i), &v) != 0)
      return 1;
  return v != 0xFF;
}
/* The card goes off, then its port is chosen: `want`, or the first free one.  Nothing is
   written to a port where another card answers.  0 = none. */
static u16 choose_port(u16 want) {
  static const u16 at[3] = { 0x280u, HD_BASE, 0x320u };      /* the first is no other card's, with "setup scsi" */
  u16 p = 0;
  int i;
  if (want == 0x280u && !(hd_open & ISA8888_OPEN_SCSI_280)) {
    say("Port 280h is closed in this boot. It needs it8dos setup scsi, first after the power was off for 30 seconds.\r\n");
    return 0;
  }
  if (isa8888_scsi_off(&be, isa8888_setup_scsi_port(it8_alias), (u16)(it8_alias + 0x379u), (u16)(it8_alias + HD_LOOK)) != 0)
    return 0;
  for (i = want || (hd_open & ISA8888_OPEN_SCSI_280) ? 0 : 1; i < (want ? 1 : 3) && !p && !stopped; ++i) {
    p = want ? want : at[i];
    if (taken(p))
      p = 0;
  }
  if (stopped)
    return 0;
  if (!p) {
    say(want ? "Another card has that port. Without /port " HD_ME " looks for a free one.\r\n"
             : "Other cards have the ports 340h (a GUS has) and 320h: no port for the SCSI card.\r\n");
    return 0;
  }
  if (p == 0x320u && hd.with) {
    if (sh->midi) {
      say("The SCSI card's port 320h goes over the MIDI port, which gus8888 gives to games.\r\n"
          "Restart the PC and load " HD_ME " before gus8888: then it leaves MIDI out.\r\n");
      return 0;
    }
    sh->scsi320 = 1;
  }
  return p;
}
#endif

int main(void) {
#ifdef HD_BASE
  u16 port = 0;
#endif
  int argc, i, want = 0, id = -1, fast = 1, boot = 0, rc;
#ifdef HD_RAM
  u32 kb = RAM_KB;
#endif
  static char l[2];
  char **argv = trans_argv;
  trans_keep((unsigned)FP_SEG((void __far *)main));
  argc = trans_args();
  for (i = 1; i < argc; ++i) {
    const char *a = argv[i];
    if (!stricmp(a, "/u"))
      return unload();
    if (!stricmp(a, "/s"))
      return show();
    if (!stricmp(a, "/set")) {
      dev_header IT8_FAR *h = resident(NULL);
      l[0] = h ? (char)('A' + THE(h)->drive) : 0;
#ifdef HD_RAM
      say("set RD=");
#else
      say("set HD=");
#endif
      say(l);
      say(h ? ":\r\n" : "\r\n");
      return !h;
    }
#ifdef HD_RAM
    if (!strnicmp(a, "kb=", 3) && (kb = strtoul(a + 3, NULL, 10)) >= 8192ul && kb <= 64512ul)
      ;
#else
    if (!stricmp(a, "/r"))
      hd.readonly = 1;
#endif
#ifndef HD_RAM
    else if (!stricmp(a, "/boot"))
      boot = 1;
    else if (!stricmp(a, "/sys"))
      boot = 2;
#endif
#ifdef HD_RAM
#elif defined(HD_IDE)
    else if (!stricmp(a, "/slave"))
      id = 1;
#else
    else if (!stricmp(a, "/hand"))
      fast = 0;
    else if (!stricmp(a, "/port:280") || !stricmp(a, "/port:340") || !stricmp(a, "/port:320"))
      port = (u16)strtoul(a + 6, NULL, 16);
    else if (!strnicmp(a, "/id:", 4) && a[4] >= '0' && a[4] <= '6' && !a[5])
      id = a[4] - '0';
#endif
    else if (((a[0] | 0x20) >= 'c' && (a[0] | 0x20) <= 'z') && (!a[1] || (a[1] == ':' && !a[2])))
      want = a[0] & 0xDF;
    else {
#ifdef HD_RAM
      say(HD_ME ": a RAM disk as a drive letter, after JEMMEX or HIMEM\r\n"
          "  " HD_ME " [E:] [kb=24576]   load it: the next free letter, or E:; 8192 to 64512 KB\r\n"
          "  " HD_ME " /s                what it did so far\r\n"
          "  " HD_ME " /set              its letter for a batch file: a line \"set RD=E:\"\r\n"
          "  " HD_ME " /u                take it out of memory, with all that is on it\r\n");
      return strcmp(a, "/?") ? 1 : 0;
#else
#ifdef HD_IDE
#define HD_GAP "             "
#define HD_WHAT "a CompactFlash card or hard disk on an ISA8888's IDE port"
#define HD_MORE "         [/slave]          the second drive on the cable; without it the first hard disk\r\n" \
                "                           load it before the sound driver: it switches the port on\r\n" \
                "  " HD_ME " /boot [/slave]    ends this DOS and starts the PC from the disk\r\n" \
                "  " HD_ME " /sys [/slave]     makes the disk ready for /boot, its files stay\r\n"
#else
#define HD_GAP "        "
#define HD_WHAT "the hard disk on an ISA8888's SCSI card"
#define HD_MORE "         [/id:n] [/hand]   the disk with SCSI ID n; not through the chip's buffer\r\n" \
                "         [/port:320]       the card's port, 280, 340 or 320; without it a free one. No MIDI with 320\r\n" \
                "  " HD_ME " /boot [/id:n]     ends this DOS and starts the PC from the disk\r\n" \
                "  " HD_ME " /sys [/id:n]      makes the disk ready for /boot, its files stay\r\n"
#endif
      say(HD_ME ": " HD_WHAT " as a drive letter\r\n"
          "  it8dos " HD_SETUP HD_GAP "first, once after the PC was switched on\r\n"
          "  " HD_ME " [E:] [/r]         load it: the next free letter, or E:; /r = read only\r\n"
          HD_MORE
          "  " HD_ME " /s                what it did so far\r\n"
          "  " HD_ME " /set              its letter for a batch file: a line \"set HD=E:\"\r\n"
          "  " HD_ME " /u                take it out of memory\r\n");
      return strcmp(a, "/?") ? 1 : 0;
#endif
    }
  }
  if (_osmajor < 5) {
    say(HD_ME " needs DOS 5 or later.\r\n");
    return 1;
  }
  if (resident(NULL)) {
    say(HD_ME " is loaded already.\r\n");
    return 0;
  }
#ifdef BT_KIND
  if (bt_here()) {
    say("The PC started from that disk, so it has a drive letter already.\r\n");
    return 0;
  }
#endif
  if (!boot && !find_letter(want))
    return 1;
  if (!clock_start()) {
    say("The CPU's clock counter does not work here. Nothing was changed.\r\n");
    return 1;
  }
#ifdef HD_RAM
  rc = 0;
  (void)id, (void)fast, (void)boot, (void)rc;
  if (!ram_open(kb))
    return 1;
#else
  if (!find_scsi())
    return 1;
  hd.with = (u8)shared();
  if (boot && hd.with && share_find() && (sh->gus || sh->guard || sh->net_port || sh->cd)) {
    say("There are drivers for the ISA8888 in memory. " HD_ME " /boot goes before them.\r\n");
    return 1;
  }
  if (hd.with) {
#ifndef HD_QEMU
    if (pg8888_here())
      return 1;
#endif
    if (old_gus8888() || !share_open()) {
      say("Not enough memory, or drivers of different versions. Use all from the same build.\r\n");
      return 1;
    }
    if (sh->stopped) {
      say("The card took too long to answer before. Power off at the wall for 30 seconds.\r\n");
      return 1;
    }
  }
#ifdef HD_QEMU
  if (!hd_qemu())
    return 1;
#endif
  be.port_read = hd.with ? p_r8 : o_r8;
  be.port_write = hd.with ? p_w8 : o_w8;
  be.port_read16 = hd.with ? p_r16 : o_r16;
  be.port_write16 = hd.with ? p_w16 : o_w16;
  be.now_us = p_now;
#ifdef HD_IDE
  (void)fast;
  rc = ide_open(id);
#else
  rc = 1;
  port = choose_port(port);
  if (!port && !stopped)
    return 1;
  if (port)
    rc = isa8888_scsi_disk_open(&hd.disk, &be, (u16)(it8_alias + port), isa8888_setup_scsi_port(it8_alias),
                                (u16)(it8_alias + 0x379u), port, id, fast);
#endif
  if (stopped) {
    say_n("The card took too long to answer (", st.slow_us, 10);
    say(" us). Power off at the wall for 30 seconds.\r\n");
    return 1;
  }
  if (rc) {
    say("No disk: ");
    say(hd.disk.why ? hd.disk.why : "it is not ready");
    say(".\r\n");
    return 1;
  }
#ifdef BT_KIND
  if (boot)
    return boot == 2 ? bt_sys() : bt_start();
#endif
  if (!find_partition())
    return 1;
#endif
  memset(hd.stk, 0xA5, sizeof hd.stk);
#ifndef HD_RAM
  if (hd.with) {
    sh->disks |= HD_BIT;
    if (!sh->guard)
      sh->guard = BUS_LOOK;
  }
#endif
  enter_drive();
  _dos_freemem(*(u16 IT8_FAR *)MK_FP(_psp, 0x2C));
  *(u16 IT8_FAR *)MK_FP(_psp, 0x2C) = 0;
  {
    /* what stays ends before the C stack, and TRANS_TEXT is behind that */
    u16 paras = (u16)(FP_SEG(&hd) + ((_STACKLOW + 15u) >> 4) - _psp);
    l[0] = (char)('A' + hd.drive);
    say(l);
#ifdef HD_RAM
    say_n(": is a RAM disk (", hd.size / 2048u, 10);
    say(" MB).\r\n");
#else
    say(": is the " HD_KIND " disk ");
    say(hd.disk.name);
#ifdef HD_IDE
    say(hd.disk.id ? " (slave" : " (master");
    say_n(", ", hd.size / 2048u, 10);
    say(" MB).\r\n");
#else
    say_n(" (ID ", hd.disk.id, 10);
    say_n(", ", hd.size / 2048u, 10);
    say(hd.disk.fast ? " MB, through the chip's buffer" : " MB, by hand: slow");
    say_n(", card at ", hd.disk.isa, 16);
    say(hd.disk.isa == 0x320u ? "h: no MIDI at 330h in this boot).\r\n" : "h).\r\n");
#endif
#endif
    say_n(HD_ME " uses ", paras / 64u + 1u, 10);
    say(" KB; " HD_ME " /u takes it out.\r\n");
    _dos_keep(0, paras);
  }
  return 0;
}
