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
 * HD_QEMU: a simulated card and disk (hd8888_qemu.c).
 */
#include "dos_it8888.h"

#include <stdlib.h>
#include <string.h>

/* Only the part that loads, shows and unloads needs what is in TRANS_TEXT: it lies
   behind the data and the stack and does not stay in memory (it8tsr.h). */
#pragma code_seg("TRANS_TEXT", "TRANS")
#include "it8trans.h"
#include "../../../core/hw/it8888_cfg.c"
#include "../../../core/hw/pci_path.c"
#include "../../../core/hw/setup.c"
#pragma code_seg()
#define ISA8888_SCSI_SMALL
#include "../../../core/cards/isa8888_scsi.c"
#include "../../../core/cards/isa8888_scsi_disk.c"

#define HD_VERSION    0x0101u
#define HD_NAME       "HD8888"
#define HD_SLOW_US    20000ul      /* one bus access this slow: stop for good */
#define HD_STACK      3072u
#define HD_BASE       0x340u        /* where the card is told to answer on its ISA bus */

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
  isa8888_scsi_disk disk;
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
#include "it8tsr.h"

static request IT8_FAR *rq;           /* DOS's, from the strategy call */
static isa8888_backend be;
static volatile int busy;

/* ---- the platform: every access timed with interrupts off, so an interrupt
   program's time never counts as a slow bus ---- */

static uint64_t p_now(void *c) {
  u32 t[2];
  (void)c;
  rdtsc_to(t);
  return (uint64_t)t[1] * tsc_mult + (((uint64_t)t[0] * tsc_mult) >> 32);
}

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
#define HD_LOOK 0x220u
#define BUS_LOOK ((u16)(it8_alias + HD_LOOK))
#ifdef HD_QEMU
#define BUS_LOST(n) ((n) -= hq_lost[0], hq_lost[0] = 0)
#endif
#include "it8bus.h"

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
    m = n > ISA8888_SD_MAX ? ISA8888_SD_MAX : n;
    rc = wr ? isa8888_scsi_disk_write(&hd.disk, hd.first + lba, m, (const u8 IT8_FAR *)MK_FP(bseg, boff))
            : isa8888_scsi_disk_read(&hd.disk, hd.first + lba, m, (u8 IT8_FAR *)MK_FP(bseg, boff));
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
  if (caller_if & 0x200u)
    _enable();                /* on_stack() comes here with interrupts off */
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

static void say_rate(const char *what, u32 sectors_, u32 us) {
  say_n(what, sectors_ / 2u, 10);
  say(" KB");
  if (us / 1000u)
    say_n(" at ", (u32)((uint64_t)sectors_ * 500000ul / us), 10), say(" KB/s");
}

static int show(void) {
  dev_header IT8_FAR *h = resident(NULL);
  hd_stats s;
  const isa8888_scsi_disk IT8_FAR *d;
  unsigned free_stk = 0;
  static char l[2];
  if (!h) {
    say("hd8888 is not loaded.\r\n");
    return 1;
  }
  _fmemcpy(&s, THE(h)->stats, sizeof s);
  d = &THE(h)->disk;
  while (free_stk < HD_STACK && THE(h)->stk[free_stk] == 0xA5)
    ++free_stk;
  l[0] = (char)('A' + THE(h)->drive);
  say(l);
  say(": is the SCSI disk ");
  say(d->name);
  say_n(" (ID ", d->id, 10);
  say_n(", ", d->total / 2048u, 10);
  say(!d->fast ? " MB, by hand" : d->s.how & ISA8888_SCSI_BYTES ? " MB, through the chip's buffer, a byte at a time"
                                                              : " MB, through the chip's buffer, 16 bits at a time");
  say(THE(h)->readonly ? ", read only)" : ")");
  say_rate("\r\nread                ", d->n_read, s.us_read);
  say_n(", ", d->n_cached / 2u, 10);
  say(" KB of it asked for from memory");
  say_rate("\r\nwritten, compared   ", d->n_written, s.us_write);
  say_n("\r\ncommands sent again ", d->n_again, 10);
  say_n(" (", d->n_refused, 10);
  say_n(" bad transfers, the card woken again ", d->n_woken ? d->n_woken - 1u : 0, 10);
  say_n(" times, ", d->n_lost, 10);
  say_n(" of them found off the bus)\r\nwritten again       ", d->n_rewritten, 10);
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
  if (THE(h)->with) {
    say_n(" us\r\nwaited              ", s.upload_waits, 10);
    say(" times for the sound card's memory");
  } else
    say(" us");
  say_n("\r\nstack never used    ", free_stk, 10);
  if (s.stopped) {
    say_n("\r\nSTOPPED: an access at ", s.slow_port, 16);
    say_n("h took ", s.slow_us, 10);
    say(" us. Power off at the wall for 30 seconds.");
  } else if (THE(h)->with && share_find() && sh->stopped)
    say("\r\nSTOPPED: another card took too long to answer. Power off at the wall for 30 seconds.");
  else if (d->gone)
    say("\r\nThe card is gone: nothing is read or written any more. Power off at the wall for 30 seconds.");
  say("\r\n");
  return s.errors || s.stopped || d->gone ? 2 : 0;
}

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
    say("hd8888 is not loaded.\r\n");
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
    say("DOS's list of devices is not as it was: hd8888 stays.\r\n");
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
  if (b->with && share_find() && sh->guard == (u16)(b->port + HD_LOOK))
    sh->guard = sh->net_port;
  free_program(b->psp);
  say("hd8888 is out of memory, and its drive letter is free.\r\n");
  return 0;
}

/* The ISA8888 with the SCSI card: the one that was set up with "scsi". */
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
    if (it8_alias && is_set_up() && isa8888_setup_state(&op, it8_alias, &open) == ISA8888_SETUP_READY && (open & ISA8888_OPEN_SCSI))
      return 1;
  }
  say(any ? "No ISA8888 is set up for a SCSI card in this boot. The first setup after the PC was switched on must be\r\n"
            "it8dos setup scsi, or for a second ISA8888 it8dos -c 2 setup scsi.\r\n"
          : "No IT8888 on the PCI bus.\r\n");
  return 0;
}
#else
static int find_scsi(void) { it8_alias = HDQ_ALIAS; return 1; }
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
  isa8888_scsi_disk *d = &hd.disk;
  u32 total;
  int k;
  if (isa8888_scsi_disk_read(d, 0, 1, b) != 0) {
    say("The disk's first sector cannot be read.\r\n");
    return 0;
  }
  k = isa8888_scsi_disk_partition(b, &hd.first, &hd.size, &hd.type);
  if (k == 0) {
    say(hd.type == 0x0B || hd.type == 0x0C ? "The disk has a FAT32 partition. hd8888 needs FAT16 (2 GB at most).\r\n"
        : hd.type ? "The disk has no FAT16 partition among its first four.\r\n"
                  : "The disk is blank. ISASCSI C /FORMAT in DOSBox-X makes a DOS partition on it.\r\n");
    return 0;
  }
  if (k == 2)
    hd.size = d->total;
  if (hd.first >= d->total || isa8888_scsi_disk_read(d, hd.first, 1, b) != 0) {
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

int main(void) {
  int argc, i, want = 0, id = -1, fast = 1, rc;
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
      say("set HD=");
      say(l);
      say(h ? ":\r\n" : "\r\n");
      return !h;
    }
    if (!stricmp(a, "/r"))
      hd.readonly = 1;
    else if (!stricmp(a, "/hand"))
      fast = 0;
    else if (!strnicmp(a, "/id:", 4) && a[4] >= '0' && a[4] <= '6' && !a[5])
      id = a[4] - '0';
    else if (((a[0] | 0x20) >= 'c' && (a[0] | 0x20) <= 'z') && (!a[1] || (a[1] == ':' && !a[2])))
      want = a[0] & 0xDF;
    else {
      say("hd8888: the hard disk on an ISA8888's SCSI card as a drive letter\r\n"
          "  it8dos setup scsi        first, once after the PC was switched on\r\n"
          "  hd8888 [E:] [/r]         load it: the next free letter, or E:; /r = read only\r\n"
          "         [/id:n] [/hand]   the disk with SCSI ID n; not through the chip's buffer\r\n"
          "  hd8888 /s                what it did so far\r\n"
          "  hd8888 /set              its letter for a batch file: a line \"set HD=E:\"\r\n"
          "  hd8888 /u                take it out of memory\r\n");
      return strcmp(a, "/?") ? 1 : 0;
    }
  }
  if (_osmajor < 5) {
    say("hd8888 needs DOS 5 or later.\r\n");
    return 1;
  }
  if (resident(NULL)) {
    say("hd8888 is loaded already.\r\n");
    return 0;
  }
  if (!find_letter(want))
    return 1;
  if (!clock_start()) {
    say("The CPU's clock counter does not work here. Nothing was changed.\r\n");
    return 1;
  }
  if (!find_scsi())
    return 1;
  hd.with = (u8)shared();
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
  rc = isa8888_scsi_disk_open(&hd.disk, &be, (u16)(it8_alias + HD_BASE), isa8888_setup_scsi_port(it8_alias),
                              (u16)(it8_alias + 0x379u), HD_BASE, id, fast);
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
  if (!find_partition())
    return 1;
  memset(hd.stk, 0xA5, sizeof hd.stk);
  if (hd.with && !sh->guard)
    sh->guard = BUS_LOOK;
  enter_drive();
  _dos_freemem(*(u16 IT8_FAR *)MK_FP(_psp, 0x2C));
  *(u16 IT8_FAR *)MK_FP(_psp, 0x2C) = 0;
  {
    /* what stays ends before the C stack, and TRANS_TEXT is behind that */
    u16 paras = (u16)(FP_SEG(&hd) + ((_STACKLOW + 15u) >> 4) - _psp);
    l[0] = (char)('A' + hd.drive);
    say(l);
    say(": is the SCSI disk ");
    say(hd.disk.name);
    say_n(" (ID ", hd.disk.id, 10);
    say_n(", ", hd.size / 2048u, 10);
    say(hd.disk.fast ? " MB, through the chip's buffer).\r\n" : " MB, by hand: slow).\r\n");
    say_n("hd8888 uses ", paras / 64u + 1u, 10);
    say(" KB; hd8888 /u takes it out.\r\n");
    _dos_keep(0, paras);
  }
  return 0;
}
