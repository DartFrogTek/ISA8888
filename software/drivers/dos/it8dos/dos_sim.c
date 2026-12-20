/*
 * it8dos -sim: a simulated machine behind the port I/O of dos_io.c, so the
 * commands can be run in DOSBox or DOSBox-X with no card.  Nothing here
 * touches a real port.
 *
 *   root port 00:1C.3 -> PCI bridge 03:00.0 (1283:8893) -> IT8888 04:08.0
 *   the IT8888's DDMA window for channel 1 at 8390h (after the default init)
 *   a GF1 at 8340h-8347h once the decode windows are set: registers 41h-44h,
 *   DRAM (64 KiB, address bits 0-15) and its DMA, which copies from real
 *   conventional memory at the armed address and reports terminal count
 *   after the time a real 110 KB/s transfer takes
 *
 * Modes (-sim:<mode>): ok (default), notc (the GF1 never reports TC),
 * nocard (nothing at the GUS ports), gone (the IT8888 stops answering config
 * reads after a transfer), slow (every 41h read takes 25 ms), asm (the bridge
 * is an ASMedia ASM1083: positive decode, ISA Enable on, and the GUS decode
 * windows must be slow decode or the GF1 does not answer).
 */
#include "dos_it8888.h"
#include <stdio.h>
#include <string.h>

int it8_sim;          /* 0 = real hardware */
static int mode;      /* SIM_* */
#define SIM_OK 0
#define SIM_NOTC 1
#define SIM_NOCARD 2
#define SIM_GONE 3
#define SIM_SLOW 4
#define SIM_ASM 5

u32 it8_clock_us(void); /* dos_svc.c */

typedef struct sdev {
  u8 bus, dev, fn;
  u32 c[32]; /* config 00h-7Fh */
} sdev;
static sdev devs[4];
static u32 cf8;
static int gone;

static u8 IT8_FAR *dram;      /* 64 KiB */
static unsigned dram_seg;
static u32 daddr;
static u16 dcount;
static int dmasked = 1, armed, kicked;
static u8 gsel, r41, r44;
static u16 r42, r43;
static int running, tcflag;
static u32 t_start, t_len;

int it8_sim_start(const char *arg) {
  const char *m = strchr(arg, ':');
  mode = SIM_OK;
  if (m) {
    ++m;
    if (!strcmp(m, "notc")) mode = SIM_NOTC;
    else if (!strcmp(m, "nocard")) mode = SIM_NOCARD;
    else if (!strcmp(m, "gone")) mode = SIM_GONE;
    else if (!strcmp(m, "slow")) mode = SIM_SLOW;
    else if (!strcmp(m, "asm")) mode = SIM_ASM;
    else if (strcmp(m, "ok")) {
      printf("unknown -sim mode '%s' (ok, notc, nocard, gone, slow, asm)\n", m);
      return 0;
    }
  }
  memset(devs, 0, sizeof devs);
  /* root port: function 0 of a multi-function device, the bridge we use at fn 3 */
  devs[0].bus = 0; devs[0].dev = 0x1C; devs[0].fn = 0;
  devs[0].c[0] = 0x9D108086ul; devs[0].c[3] = 0x00810000ul; devs[0].c[6] = 0x00010100ul;
  devs[1].bus = 0; devs[1].dev = 0x1C; devs[1].fn = 3;
  devs[1].c[0] = 0x9D138086ul; devs[1].c[1] = 0x00100000ul; devs[1].c[3] = 0x00010000ul;
  devs[1].c[6] = 0x00030300ul;
  devs[2].bus = 3; devs[2].dev = 0; devs[2].fn = 0;
  devs[2].c[0] = 0x88931283ul; devs[2].c[1] = 0x00100000ul; devs[2].c[3] = 0x00010000ul;
  devs[2].c[6] = 0x00040403ul;
  if (mode == SIM_ASM) {
    devs[2].c[0] = 0x10801B21ul;          /* ASM1083/1085, prog-if 00: positive decode */
    devs[2].c[0x3C / 4] = 0x00040000ul;   /* bridge control: ISA Enable on */
  }
  devs[3].bus = 4; devs[3].dev = 8; devs[3].fn = 0;
  devs[3].c[0] = 0x88881283ul; devs[3].c[1] = 0x02000000ul; devs[3].c[2] = 0x06010003ul;
  devs[3].c[0x54 / 4] = 0x8C003F3Ful;
  if (_dos_allocmem(0x1000u, &dram_seg) != 0) {
    puts("-sim: no 64 KiB for the simulated GUS DRAM");
    return 0;
  }
  dram = (u8 IT8_FAR *)MK_FP(dram_seg, 0);
  _fmemset(dram, 0, 0xFFFFu);
  it8_sim = 1;
  printf("-sim: simulated machine, mode %s (no real port is touched)\n",
         mode == SIM_NOTC ? "notc" : mode == SIM_NOCARD ? "nocard" :
         mode == SIM_GONE ? "gone" : mode == SIM_SLOW ? "slow" : mode == SIM_ASM ? "asm" : "ok");
  return 1;
}

static sdev *lookup(void) {
  u8 b = (u8)(cf8 >> 16), d = (u8)((cf8 >> 11) & 31u), f = (u8)((cf8 >> 8) & 7u);
  int i;
  if (!(cf8 & 0x80000000ul))
    return NULL;
  for (i = 0; i < 4; ++i)
    if (devs[i].bus == b && devs[i].dev == d && devs[i].fn == f)
      return &devs[i];
  return NULL;
}

static sdev *it88(void) { return &devs[3]; }

/* the simulated card answers in any alias block: ports are taken as
   8000h + their low 12 bits, windows by their low 12 bits */
static u16 unalias(u16 p) { return p >= 0x1000u ? (u16)((p & 0x0FFFu) | 0x8000u) : p; }

static int gus_on(void) {
  /* behind the ASM1083 the windows must be slow decode (A3/A4), else fast (E3/E4) */
  u32 sp = mode == SIM_ASM ? 0xA0000000ul : 0xE0000000ul;
  if (mode == SIM_ASM && (devs[2].c[0x3C / 4] & 0x00040000ul))
    return 0;   /* ISA Enable on: A[9:8] != 0 never passes the bridge */
  return mode != SIM_NOCARD && (it88()->c[0x5C / 4] & 0xFFFF0FFFul) == (sp | 0x03000340ul) &&
         (it88()->c[0x60 / 4] & 0xFFFF0FFFul) == (sp | 0x04000240ul);
}

static int window_on(void) { return ((it88()->c[0x40 / 4] >> 16) & 0x0FFFu) == 0x391u; }

static u32 cfg_read(void) {
  sdev *d = lookup();
  u8 off = (u8)(cf8 & 0xFCu);
  if (!d || off >= 0x80u)
    return 0xFFFFFFFFul;
  if (d == it88() && gone)
    return 0xFFFFFFFFul;
  return d->c[off / 4];
}

static void cfg_write(u8 lane, u8 width, u32 v) {
  sdev *d = lookup();
  u8 off = (u8)(cf8 & 0xFCu);
  u32 m, *r;
  if (!d || off >= 0x80u || off == 0)
    return;
  r = &d->c[off / 4];
  m = width == 4 ? 0xFFFFFFFFul : ((width == 2 ? 0xFFFFul : 0xFFul) << (lane * 8u));
  if (off == 0x04) /* status bits are write-1-to-clear: keep them */
    m &= 0x0000FFFFul;
  *r = (*r & ~m) | ((v << (lane * 8u)) & m);
}

static void ddma_write(u8 off, u8 v) {
  switch (off) {
  case 0x0: daddr = (daddr & ~0xFFul) | v; break;
  case 0x1: daddr = (daddr & ~0xFF00ul) | ((u32)v << 8); break;
  case 0x2: daddr = (daddr & ~0xFF0000ul) | ((u32)v << 16); break;
  case 0x4: dcount = (u16)((dcount & 0xFF00u) | v); break;
  case 0x5: dcount = (u16)((dcount & 0x00FFu) | ((u16)v << 8)); armed = 1; break;
  case 0xD: /* master clear: the finish */
    if (kicked && mode == SIM_GONE)
      gone = 1;
    dmasked = 1;
    armed = 0;
    kicked = 0;
    break;
  case 0xF: dmasked = v & 1u; break;
  }
}

static void gf1_write(int hi, u8 v) {
  switch (gsel) {
  case 0x42: r42 = hi ? (u16)((r42 & 0xFFu) | ((u16)v << 8)) : (u16)((r42 & 0xFF00u) | v); break;
  case 0x43: r43 = hi ? (u16)((r43 & 0xFFu) | ((u16)v << 8)) : (u16)((r43 & 0xFF00u) | v); break;
  case 0x44: if (hi) r44 = v; break;
  case 0x41:
    if (!hi)
      break;
    r41 = v;
    if (!(v & 1u))
      break;
    if (!armed || dmasked) {
      puts("-sim: GF1 DMA kick with the IT8888 channel not armed and unmasked");
      break;
    }
    {
      u32 n = (u32)dcount + 1u, i, dst = (u32)r42 << 4;
      u8 IT8_FAR *src = (u8 IT8_FAR *)MK_FP((unsigned)(daddr >> 4), (unsigned)(daddr & 15u));
      for (i = 0; i < n; ++i)
        dram[(unsigned)((dst + i) & 0xFFFFu)] = src[(unsigned)i];
      t_start = it8_clock_us();
      t_len = (n * 1000ul) / 110ul; /* us at 110 KB/s */
      running = 1;
      kicked = 1;
    }
    break;
  }
}

static u8 gf1_read(u16 p) {
  if (p == 0x8345 && gsel == 0x41) {
    u8 v = r41;
    if (mode == SIM_SLOW) {
      u32 t0 = it8_clock_us();
      while (it8_clock_us() - t0 < 25000ul) {
      }
    }
    if (running && mode != SIM_NOTC && it8_clock_us() - t_start >= t_len) {
      running = 0;
      tcflag = 1;
    }
    if (tcflag) { /* reading 41h clears the TC flag */
      v |= 0x40u;
      tcflag = 0;
    }
    return v;
  }
  if (p == 0x8344 && gsel == 0x42)
    return (u8)r42;
  if (p == 0x8345 && gsel == 0x42)
    return (u8)(r42 >> 8);
  if (p == 0x8347)
    return dram[r43];
  return 0xFF;
}

u8 sim_in8(u16 p) {
  p = unalias(p);
  if (p >= 0xCFCu && p <= 0xCFFu)
    return (u8)(cfg_read() >> ((p & 3u) * 8u));
  if (p >= 0x8340u && p <= 0x8347u && gus_on())
    return gf1_read(p);
  return 0xFF;
}

u16 sim_in16(u16 p) {
  if (p >= 0xCFCu && p <= 0xCFFu)
    return (u16)(cfg_read() >> ((p & 2u) * 8u));
  return (u16)(sim_in8(p) | ((u16)sim_in8((u16)(p + 1u)) << 8));
}

u32 sim_in32(u16 p) {
  if (p == 0xCF8u)
    return cf8;
  if (p == 0xCFCu)
    return cfg_read();
  return 0xFFFFFFFFul;
}

void sim_out8(u16 p, u8 v) {
  p = unalias(p);
  if (p >= 0xCFCu && p <= 0xCFFu) {
    cfg_write((u8)(p & 3u), 1, v);
    return;
  }
  if (p >= 0x8390u && p <= 0x839Fu && window_on()) {
    ddma_write((u8)(p - 0x8390u), v);
    return;
  }
  if (!gus_on())
    return;
  if (p == 0x8343u) gsel = v;
  else if (p == 0x8344u) gf1_write(0, v);
  else if (p == 0x8345u) gf1_write(1, v);
  else if (p == 0x8347u) dram[r43] = v;
  (void)r44;
}

void sim_out16(u16 p, u16 v) {
  if (p >= 0xCFCu && p <= 0xCFFu) {
    cfg_write((u8)(p & 2u), 2, v);
    return;
  }
  sim_out8(p, (u8)v);
  sim_out8((u16)(p + 1u), (u8)(v >> 8));
}

void sim_out32(u16 p, u32 v) {
  if (p == 0xCF8u)
    cf8 = v;
  else if (p == 0xCFCu)
    cfg_write(0, 4, v);
}
