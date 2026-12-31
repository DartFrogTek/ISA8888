/* SPDX-License-Identifier: MIT */
/*
 * Several resident DOS drivers on one ISA8888: whose turn is it?
 *
 * gus8888 (32-bit, runs in interrupts and caught port accesses) and fd8888
 * (real mode, runs inside INT 13h) share one card bus and one IT8888, with the
 * network driver ne8888 and the CD-ROM driver cd8888 (real mode) if they are there.  None of them waits for
 * another in an interrupt.  The first of them to load makes a small block of DOS
 * memory, "IT8SHARE", that stays until the PC restarts; the next one finds it
 * by its name.  Both keep the rules that core/cards/isa8888_share.c keeps for
 * DOSBox-X on Windows:
 *
 *   - One armed DMA channel at a time.  `turn` says which.
 *   - During an upload to the sound card nobody else touches the card.
 *   - While the floppy's DMA runs, other accesses come at least IT8SH_PACE_US
 *     after the one before.
 *   - Nothing lands between the floppy's arm and the end of its command, or
 *     inside an arm or a finish.
 *   - The access before an arm or a finish is a read.
 *   - The network card and the CD-ROM drive have no DMA and no turn.  They wait
 *     while an upload runs.
 *   - One slow access stops all of them.
 *   - A Sound Blaster's DMA stays armed for as long as it plays: a turn with
 *     IT8SH_LONG.  The others use their ports meanwhile, IT8SH_PACE_SB_US apart
 *     and with a read right behind each write (the pattern that ran 600 000 times
 *     next to a playing Sound Blaster on 2026-12-13).  The floppy driver sets
 *     `wants` and waits for its DMA; gus8888 pauses the sound, then the turn is
 *     free.
 *
 * One CPU, so a test and the change after it are safe with interrupts off.
 * Code that runs in an interrupt must not wait for a turn of the program it
 * interrupted: that one cannot go on.  It comes back later, or does without.
 *
 * IT8SH_LAYOUT before the include: only what the block looks like.
 * IT8SH_NO_TURNS: only looks at the block, no access goes by it.
 * IT8SH_TOUCH: times its accesses itself, and notes each with it8sh_touch().
 *
 * The one who includes this has it8sh_t (a pointer type to the block that
 * reaches low memory) and it8sh_tsc(), the low half of the CPU's time stamp
 * counter.
 */
#ifndef IT8SHARE_H
#define IT8SHARE_H

#define IT8SH_NAME    "IT8SHARE"      /* in the block, and in its DOS header */
#define IT8SH_VERSION 3u
#define IT8SH_PARAS   6u              /* 96 bytes */
#define IT8SH_OWNER   8u              /* DOS itself: the block outlives the program */

#define IT8SH_PACE_US 20ul
#define IT8SH_PACE_SB_US 8ul
#define IT8SH_KEEP_US 50000ul         /* the turn after a track is kept this long for an upload that waits */
#define IT8SH_HOLD_US 5000ul          /* interrupts off after the floppy's arm: at most this */
#define IT8SH_WAIT_US 2000000ul       /* a turn that does not end */

#define IT8SH_NONE    0u              /* turn: else 1 + the DMA channel */
#define IT8SH_FDC     3u
#define IT8SH_LONG    0x80u           /* and this: a Sound Blaster plays */

#define IT8SH_LAST_WR 1u              /* last: the access was a write */
#define IT8SH_LAST_FDC 2u             /* ... the floppy driver's */
#define IT8SH_LAST_SND 4u             /* ... gus8888's */

/* The same layout for 16-bit and 32-bit compilers. */
typedef struct it8_share {
  char id[8];
  u16 version;
  u16 guard;          /* a port whose read harms nothing: the floppy controller's status, else IT8SH_LOOK.
                         0 = none of the real-mode drivers is loaded */
  u8 stopped;         /* an access was slow: nobody touches the card any more */
  u8 turn;            /* whose DMA is armed */
  u8 last;            /* the last access, IT8SH_LAST_* */
  u8 wants;           /* the floppy waits for its turn */
  u8 next;            /* an upload waits, and has the turn after this one */
  u8 gus;             /* gus8888 is there and calls net_entry */
  u8 net_wait;        /* the network driver has packets it left in the card: 1 = come again, 2 = after the track */
  u8 cd;              /* cd8888 is there */
  u32 last_tsc;       /* the end of the last access */
  u32 kept_tsc;       /* since then the turn is kept for `next` */
  u32 pace, keep;     /* IT8SH_PACE_US and IT8SH_KEEP_US in counts */
  /* what happened, for /s */
  u32 fdc_turns, fdc_waits;
  u32 deferred;       /* uploads that waited for the end of a track */
  u32 by_cpu;         /* ... that could not wait and went out by the CPU */
  u32 during_fdc;     /* accesses of others while a track came in */
  u32 paced;
  u32 guard_reads;
  /* the network driver (ne8888).  gus8888 has the card's interrupt line and the
     clock, so it looks at net_port (the card's status, 0 = no driver) and calls. */
  u32 net_entry;      /* real mode, segment:offset, a far call with interrupts off */
  u32 net_calls;
  u16 net_port;
  u8 net_bits;        /* of net_port: a packet is there */
  u8 disks;           /* IT8SH_HD, IT8SH_ID, IT8SH_BOOT: the disk drivers that are there */
  u32 pace_sb;        /* IT8SH_PACE_SB_US */
  /* A SCSI card at 320h answers at the MIDI port 330h too: one of the two, whoever is first. */
  u8 scsi320;         /* hd8888 put the card there in this boot; it stays there when hd8888 is gone */
  u8 midi;            /* gus8888 gives games the MIDI port */
  u16 spare;
} it8_share;

typedef char it8_share_fits[sizeof(it8_share) <= IT8SH_PARAS * 16u ? 1 : -1];

#ifdef IT8SH_LAYOUT
#define IT8SH_NO_TURNS
#else
static it8sh_t sh;
#endif

#define IT8SH_HD   1u                 /* hd8888 */
#define IT8SH_ID   2u                 /* id8888 */
#define IT8SH_BOOT 4u                 /* the disk that the PC started from */
/* The guard port when its owner leaves memory: another driver's that is still there. */
#define IT8SH_LOOK(alias) \
  (sh->net_port ? sh->net_port : sh->cd ? (u16)((alias) + 0x251u) : \
   (sh->disks & IT8SH_HD) ? (u16)((alias) + 0x220u) : sh->disks ? (u16)((alias) + 0x7EEu) : (u16)0)

#ifndef IT8SH_NO_TURNS
#ifdef IT8SH_TOUCH
static void it8sh_touch(u8 last)
{
  sh->last_tsc = it8sh_tsc();
  sh->last = last;
}
#endif

/* Before an access of someone else than the one whose DMA runs. */
static void it8sh_pace(void)
{
  u32 pace = sh->pace;
  if (sh->turn == IT8SH_FDC)
    sh->during_fdc++;
  else if (sh->turn & IT8SH_LONG)
    pace = sh->pace_sb;
  else
    return;
  if (it8sh_tsc() - sh->last_tsc >= pace)
    return;
  sh->paced++;
  while (it8sh_tsc() - sh->last_tsc < pace) {
  }
}

/* A new block: all zero but the constants.  us_mult: microseconds = counts * us_mult >> 32. */
static void it8sh_init(u32 us_mult)
{
  u8 IT8SH_FAR *p = (u8 IT8SH_FAR *)sh;
  unsigned i;
  for (i = 0; i < IT8SH_PARAS * 16u; ++i)
    p[i] = i < 8u ? (u8)IT8SH_NAME[i] : 0;
  sh->version = IT8SH_VERSION;
  sh->pace = (u32)(((uint64_t)IT8SH_PACE_US << 32) / us_mult);
  sh->pace_sb = (u32)(((uint64_t)IT8SH_PACE_SB_US << 32) / us_mult);
  sh->keep = (u32)(((uint64_t)IT8SH_KEEP_US << 32) / us_mult);
}
#endif

#endif
