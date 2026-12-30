/*
 * it8dos -sim: a simulated machine behind the port I/O of dos_io.c, so the
 * commands can be run in DOSBox or DOSBox-X with no card.  Nothing here
 * touches a real port.
 *
 *   root port 00:1C.3 -> PCI bridge 03:00.0 (1283:8893) -> IT8888 04:08.0
 *   the IT8888's DDMA windows for channels 1 and 2 (after the default init)
 *   and its six port windows (config 58h-6Ch): a card sees the low 10 bits
 *   of a port that a window and every bridge above it pass
 *   a GF1 at 240h/340h-347h: registers 41h-44h, DRAM (64 KiB, address bits
 *   0-15) and its DMA, which copies from real conventional memory at the
 *   armed address and reports terminal count after the time a real 110 KB/s
 *   transfer takes
 *   a floppy controller at 3F0h with a 360K disk whose bytes are made by
 *   disk_byte(), and its DMA into real conventional memory
 *   an NE2000 at 300h that behaves as one in an 8-bit slot
 *   a PicoGUS's own port at 1D0h, with the mode that is saved in it; the GF1 is
 *   there in GUS mode only.  Resets of the slot and of the PCI bus work: the
 *   bridge, then the IT8888 and the PicoGUS start again
 *
 * Modes (-sim:<mode>): ok (default), notc (the GF1 never reports TC),
 * nocard (nothing at the GUS ports), gone (the IT8888 stops answering config
 * reads after a transfer), slow (every 41h read takes 25 ms), asm (the bridge
 * is an ASMedia ASM1083: positive decode, ISA Enable on, and the GUS decode
 * windows must be slow decode or no card answers), and stall (as asm, and the
 * 300th sector read takes 50 ms at the controller: everything must stop), two
 * (a second ISA8888, no card on it, behind a bridge of its own: it8dos -c 2),
 * bus (the second one on the same bridge as the first), scsi (a SCSI card that is
 * awake at 340h next to the GF1, which nobody can read there until the card is off).
 */
#include "dos_it8888.h"
#include "../../../core/include/isa8888/it8888_cfg.h"
#include "../../../core/include/isa8888/pci_path.h"
#include <stdio.h>
#include <string.h>

int it8_sim;          /* 0 = real hardware */
static int mode;      /* SIM_* */
static int cards_reset(void);
#define SIM_OK 0
#define SIM_NOTC 1
#define SIM_NOCARD 2
#define SIM_GONE 3
#define SIM_SLOW 4
#define SIM_ASM 5
#define SIM_STALL 6
#define SIM_TWO 7         /* a second ISA8888 with no card on it, behind a root port and a bridge of its own */
#define SIM_BUS 8         /* ... on the same bridge as the first */
#define SIM_SCSI 9        /* an awake SCSI card on the GF1's ports 34xh */

u32 it8_clock_us(void); /* dos_svc.c */

typedef struct sdev {
  u8 bus, dev, fn;
  u32 c[32]; /* config 00h-7Fh */
} sdev;
static sdev devs[7];
static u32 cf8;
static int gone;

static u8 IT8_FAR *dram;      /* 64 KiB */
static unsigned dram_seg;
typedef struct dch { u32 addr; u16 count; u8 mode; int masked, armed; } dch;
static dch dc[4];
static int kicked;
static u8 gsel, r41, r44;
static u16 r42, r43;
static int running, tcflag;
static u32 t_start, t_len;

static int asm_bridge(void) { return mode == SIM_ASM || mode == SIM_STALL; }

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
    else if (!strcmp(m, "stall")) mode = SIM_STALL;
    else if (!strcmp(m, "two")) mode = SIM_TWO;
    else if (!strcmp(m, "bus")) mode = SIM_BUS;
    else if (!strcmp(m, "scsi")) mode = SIM_SCSI;
    else if (strcmp(m, "ok")) {
      printf("unknown -sim mode '%s' (ok, notc, nocard, gone, slow, asm, stall, two, bus, scsi)\n", m);
      return 0;
    }
  }
  memset(devs, 0, sizeof devs);
  /* root port: function 0 of a multi-function device, the bridge we use at fn 3 */
  devs[0].bus = 0; devs[0].dev = 0x1C; devs[0].fn = 0;
  devs[0].c[0] = 0x9D108086ul; devs[0].c[3] = 0x00810000ul; devs[0].c[6] = 0x00010100ul;
  devs[1].bus = 0; devs[1].dev = 0x1C; devs[1].fn = 3;
  devs[1].c[0] = 0x9D138086ul; devs[1].c[1] = 0x00100000ul; devs[1].c[3] = 0x00010000ul;
  devs[1].c[6] = 0x00040300ul;
  devs[1].c[0x34 / 4] = 0x40ul;         /* PCIe capability: root port, ASPM L0s+L1 on */
  devs[1].c[0x40 / 4] = 0x00420010ul;
  devs[1].c[0x50 / 4] = 0x00000043ul;
  devs[2].bus = 3; devs[2].dev = 0; devs[2].fn = 0;
  devs[2].c[0] = 0x88931283ul; devs[2].c[1] = 0x00100000ul; devs[2].c[3] = 0x00010000ul;
  devs[2].c[6] = 0x00040403ul;
  if (asm_bridge()) {
    devs[2].c[0] = 0x10801B21ul;          /* ASM1083/1085, prog-if 00: positive decode */
    devs[2].c[0x3C / 4] = 0x00040000ul;   /* bridge control: ISA Enable on */
  }
  devs[3].bus = 4; devs[3].dev = 8; devs[3].fn = 0;
  devs[3].c[0] = 0x88881283ul; devs[3].c[1] = 0x02000000ul; devs[3].c[2] = 0x06010003ul;
  devs[3].c[0x54 / 4] = 0x8C003F3Ful;
  if (mode == SIM_TWO || mode == SIM_BUS) {
    devs[4] = devs[3];
    devs[4].dev = 9;
    if (mode == SIM_TWO) {
      devs[4].bus = 6; devs[4].dev = 8;
      devs[5] = devs[1]; devs[5].fn = 4; devs[5].c[0] = 0x9D148086ul; devs[5].c[6] = 0x00060500ul;
      devs[6] = devs[2]; devs[6].bus = 5; devs[6].c[0] = 0x10801B21ul; devs[6].c[0x3C / 4] = 0x00040000ul; devs[6].c[6] = 0x00060605ul;
    } else {
      devs[5].bus = devs[6].bus = 0xFF; devs[5].dev = devs[6].dev = 0xFF;
    }
  } else {
    devs[4].bus = devs[5].bus = devs[6].bus = 0xFF;
    devs[4].dev = devs[5].dev = devs[6].dev = 0xFF;
  }
  if (_dos_allocmem(0x1000u, &dram_seg) != 0) {
    puts("-sim: no 64 KiB for the simulated GUS DRAM");
    return 0;
  }
  dram = (u8 IT8_FAR *)MK_FP(dram_seg, 0);
  _fmemset(dram, 0, 0xFFFFu);
  dc[1].masked = dc[2].masked = 1;
  if (!cards_reset()) {
    puts("-sim: no memory for the simulated NE2000");
    return 0;
  }
  it8_sim = 1;
  printf("-sim: simulated machine, mode %s (no real port is touched)\n",
         mode == SIM_NOTC ? "notc" : mode == SIM_NOCARD ? "nocard" :
         mode == SIM_GONE ? "gone" : mode == SIM_SLOW ? "slow" : mode == SIM_ASM ? "asm" : mode == SIM_STALL ? "stall" : mode == SIM_TWO ? "two" : mode == SIM_BUS ? "bus" : "ok");
  return 1;
}

static sdev *lookup(void) {
  u8 b = (u8)(cf8 >> 16), d = (u8)((cf8 >> 11) & 31u), f = (u8)((cf8 >> 8) & 7u);
  int i;
  if (!(cf8 & 0x80000000ul))
    return NULL;
  for (i = 0; i < 7; ++i)
    if (devs[i].bus == b && devs[i].dev == d && devs[i].fn == f)
      return &devs[i];
  return NULL;
}

static sdev *it88(void) { return &devs[3]; }

/* a bridge passes I/O down: I/O on, the port in its window, and with ISA
   Enable on only the first 256 ports of each 1 KB */
static int bridge_passes(const sdev *d, u16 p) {
  u32 lo, hi;
  if (!(d->c[1] & 1u) || ((d->c[0x3C / 4] & 0x00040000ul) && (p & 0x300u)))
    return 0;
  return isa8888_path_io_window(d->c[0x1C / 4], d->c[0x30 / 4], &lo, &hi) && p >= lo && p <= hi;
}

/* The DDMA channel (1, 2) whose window holds this port, else 0. */
static u8 ddma_ch(u16 p) {
  u8 ch;
  for (ch = 1; ch < 3u; ++ch) {
    u16 base = isa8888_cfg_ddma_base(it88()->c[ch < 2u ? 0x40 / 4 : 0x44 / 4], ch);
    if (base && (p & 0xFFF0u) == base)
      return ch;
  }
  return 0;
}

/* The ISA port a card sees, or FFFFh. */
static u16 card_port(u16 p) {
  u8 r;
  if (mode == SIM_NOCARD || p < 0x1000u || !(it88()->c[1] & 1u) || !bridge_passes(&devs[1], p) || !bridge_passes(&devs[2], p))
    return 0xFFFFu;
  for (r = 0x58; r <= 0x6Cu; r = (u8)(r + 4u)) {
    u32 v = it88()->c[r / 4u];
    /* behind the ASM1083 only slow decode works, elsewhere the tool writes fast */
    if (isa8888_cfg_pos_covers(v, p, 1) && (v & ISA8888_POS_IO_SPEED_MASK) == (asm_bridge() ? 0x20000000ul : 0x60000000ul))
      return (u16)(p & 0x3FFu);
  }
  return 0xFFFFu;
}

/* ---- the PicoGUS's own port ---- */
static u8 pg_saved = 1, pg_set = 1, pg_runs = 1, pg_sel, pg_at;
static u8 pg_in(u16 p) {
  static const char *const fw[7] = { "", "picogus-gus v4.1.1", "picogus-adlib v4.1.1", "picogus-mpu401 v4.1.1", "picogus-psg v4.1.1",
                                     "picogus-sb v4.1.1", "picogus-usb v4.1.1" };
  if (p == 0x1D0u) return pg_sel;
  if (p != 0x1D2u) return 0;
  return pg_sel == 1 ? 4 : pg_sel == 2 ? (u8)fw[pg_runs][pg_at++] : pg_sel == 3 ? pg_set : 0;
}
static void pg_out(u16 p, u8 v) {
  if (p == 0x1D0u) { pg_sel = v; pg_at = 0; }
  else if (p == 0x1D2u && pg_sel == 3 && v && v < 7u) pg_set = v;
  else if (p == 0x1D2u && pg_sel == 0xE1) pg_saved = pg_set;
}

static void bus_reset(int which) {
  if (which == 1) {                  /* from the root port: the bridge at its power-on values */
    devs[2].c[1] &= 0xFFFF0000ul;
    devs[2].c[6] = devs[2].c[7] = 0;
    devs[2].c[0x3C / 4] = 0;
    return;
  }
  devs[3].c[1] = 0x02000000ul;       /* from the bridge: the IT8888 and the ISA bus */
  memset(&devs[3].c[0x40 / 4], 0, 0x40);
  devs[3].c[0x54 / 4] = 0x8C003F3Ful;
  pg_runs = pg_set = pg_saved;
}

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
  u32 m, *r, was;
  if (!d || off >= 0x80u || off == 0)
    return;
  r = &d->c[off / 4];
  m = width == 4 ? 0xFFFFFFFFul : ((width == 2 ? 0xFFFFul : 0xFFul) << (lane * 8u));
  if (off == 0x04) /* status bits are write-1-to-clear: keep them */
    m &= 0x0000FFFFul;
  was = *r;
  *r = (*r & ~m) | ((v << (lane * 8u)) & m);
  if (off == 0x3C && (was & ~*r & 0x00400000ul) && (d == &devs[1] || d == &devs[2]))
    bus_reset(d == &devs[1] ? 1 : 2);
}

static void ddma_write(dch *d, u8 off, u8 v) {
  switch (off) {
  case 0x0: d->addr = (d->addr & ~0xFFul) | v; break;
  case 0x1: d->addr = (d->addr & ~0xFF00ul) | ((u32)v << 8); break;
  case 0x2: d->addr = (d->addr & ~0xFF0000ul) | ((u32)v << 16); break;
  case 0x4: d->count = (u16)((d->count & 0xFF00u) | v); break;
  case 0x5: d->count = (u16)((d->count & 0x00FFu) | ((u16)v << 8)); d->armed = 1; break;
  case 0xB: d->mode = v; break;
  case 0xD: /* master clear: the finish */
    if (kicked && mode == SIM_GONE)
      gone = 1;
    d->masked = 1;
    d->armed = 0;
    kicked = 0;
    break;
  case 0xF: d->masked = (v & 5u) != 0; break; /* the driver masks with 04h */
  }
}

static u8 IT8_FAR *host(const dch *d) { return (u8 IT8_FAR *)MK_FP((unsigned)(d->addr >> 4), (unsigned)(d->addr & 15u)); }

static void stall(u32 us) {
  u32 t0 = it8_clock_us();
  while (it8_clock_us() - t0 < us) {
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
    if (!dc[1].armed || dc[1].masked) {
      puts("-sim: GF1 DMA kick with the IT8888 channel not armed and unmasked");
      break;
    }
    {
      u32 n = (u32)dc[1].count + 1u, i, dst = (u32)r42 << 4;
      u8 IT8_FAR *src = host(&dc[1]);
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
  if (p == 0x246) /* no interrupt */
    return 0;
  if (p == 0x345 && gsel == 0x41) {
    u8 v = r41;
    if (mode == SIM_SLOW)
      stall(25000ul);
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
  if (p == 0x344 && gsel == 0x42)
    return (u8)r42;
  if (p == 0x345 && gsel == 0x42)
    return (u8)(r42 >> 8);
  if (p == 0x347)
    return dram[r43];
  return 0xFF;
}

/* ---- the floppy controller: MSR, DOR, CCR, and the commands the tools send ----
   fd8888's simulation puts its own disk behind sim_disk_io; without one the
   disk is a write-protected 360K disk of disk_byte(). */

void (*sim_disk_io)(int wr, u32 lba, u8 IT8_FAR *sec);
unsigned sim_disk_spt = 9;    /* 9 = 360K, 15 = 1.2 MB */
int sim_disk_state = 1;       /* 0 = no disk, 1 = writable, 2 = write protected */
unsigned sim_faults;          /* things a real card would not have forgiven */
const char *sim_fault_text = "";
static void sim_fault(const char *m) {
  sim_faults++;
  sim_fault_text = m;
#ifndef FD_SIM                /* fd8888 is resident: no DOS call from there */
  printf("-sim: %s\n", m);
#endif
}

static u8 fdor, fcmd[9], fres[7];
static unsigned fn, fneed, fnres, fpos, fpcn, fints, fst0;
static int fint, fstuck;
static u8 fccr;
static u32 fbusy_t, fbusy_len, fsectors;

static u8 disk_byte(u32 lba, unsigned i) { return (u8)(lba * 7u + i * 3u + (i >> 8) * 29u + (lba >> 5)); }

static void fdc_done(u8 a, u8 b, u8 c, u8 d, u8 e, u8 f, u8 g, u32 us) {
  fres[0] = a; fres[1] = b; fres[2] = c; fres[3] = d; fres[4] = e; fres[5] = f; fres[6] = g;
  fnres = 7;
  fbusy_t = it8_clock_us();
  fbusy_len = us;
}

/* a disk side's place under the head: does this header come by? */
static int fdc_at(u8 c, u8 r) {
  unsigned spt = sim_disk_spt;
  if (!(fdor & 0x10u) || r == 0 || r > spt || (fccr & 3u) != (spt == 15u ? 0u : 1u))
    return 0;
  return spt == 15u ? c == fpcn : c * 2u == fpcn;
}
static u32 fdc_lba(u8 c, u8 h, u8 r) { return ((u32)c * 2u + h) * sim_disk_spt + r - 1u; }

static void disk_get(u32 lba, u8 IT8_FAR *p) {
  unsigned i;
  if (sim_disk_io)
    sim_disk_io(0, lba, p);
  else
    for (i = 0; i < 512u; ++i)
      p[i] = disk_byte(lba, i);
}

/* READ DATA and WRITE DATA */
static void fdc_data(int wr) {
  u8 c = fcmd[2], h = fcmd[3], r = fcmd[4], eot = fcmd[6];
  u32 left = (u32)dc[2].count + 1u, k = 0;
  u8 IT8_FAR *mem = host(&dc[2]);
  if (!dc[2].armed || dc[2].masked || (dc[2].mode & 0x0Fu) != (wr ? 0x0Au : 0x06u)) {
    sim_fault(wr ? "WRITE DATA with channel 2 not armed for a read of memory" : "READ DATA with channel 2 not armed for a write to memory");
    fdc_done((u8)(0x40u | (h << 2)), 0x10, 0, c, h, r, 2, 1000);
    return;
  }
  if (wr && (sim_disk_state != 1 || !sim_disk_io)) {
    fdc_done((u8)(0x40u | (h << 2)), 0x02, 0, c, h, r, 2, 1000);
    return;
  }
  if (!fdc_at(c, r)) {
    fdc_done((u8)(0x40u | (h << 2)), 0x04, 0, c, h, r, 2, 100000ul);
    return;
  }
  for (; r <= eot && r <= sim_disk_spt && left >= 512u; ++r, left -= 512u, k += 512u) {
    if (wr)
      sim_disk_io(1, fdc_lba(c, h, r), mem + (unsigned)k);
    else
      disk_get(fdc_lba(c, h, r), mem + (unsigned)k);
    fsectors++;
  }
  if (r <= eot && left) {   /* a sector number past the disk's last one */
    fdc_done((u8)(0x40u | (h << 2)), 0x04, 0, c, h, r, 2, 300000ul);
    return;
  }
  fdc_done((u8)(h << 2), 0, 0, (u8)(c + 1u), h, 1, 2, (k / 512u) * (sim_disk_spt == 15u ? 11000ul : 18000ul));
}

static void fdc_format(void) {
  u8 h = (u8)((fcmd[1] >> 2) & 1u), n = fcmd[3], i;
  u8 IT8_FAR *ids = host(&dc[2]);
  static u8 sec[512];
  if (!dc[2].armed || dc[2].masked || (dc[2].mode & 0x0Fu) != 0x0Au || (u32)dc[2].count + 1u < n * 4u) {
    sim_fault("FORMAT with channel 2 not armed for a read of memory");
    fdc_done((u8)(0x40u | (h << 2)), 0x10, 0, 0, h, 1, 2, 1000);
    return;
  }
  if (sim_disk_state != 1 || !sim_disk_io) {
    fdc_done((u8)(0x40u | (h << 2)), 0x02, 0, 0, h, 1, 2, 1000);
    return;
  }
  if (n != sim_disk_spt || !fdc_at(ids[0], 1))
    sim_fault("FORMAT of a layout this simulated disk does not have");
  memset(sec, fcmd[5], sizeof sec);
  for (i = 0; i < n; ++i) {
    if (ids[i * 4u + 1u] != h || ids[i * 4u + 2u] != i + 1u || ids[i * 4u + 3u] != 2u)
      sim_fault("FORMAT with a wrong ID table");
    else
      sim_disk_io(1, fdc_lba(ids[0], h, (u8)(i + 1u)), (u8 IT8_FAR *)sec);
  }
  fdc_done((u8)(h << 2), 0, 0, ids[0], h, n, 2, 200000ul);
}

static void fdc_exec(void) {
  u8 op = fcmd[0], h = (u8)((fcmd[1] >> 2) & 1u);
  fn = 0;
  fnres = fpos = 0;
  if (sim_disk_state == 0 && (op == 0x4A || op == 0x46 || op == 0x45 || op == 0x4D)) {
    fstuck = 1;   /* waits for an index hole */
    return;
  }
  switch (op) {
  case 0x08: /* SENSE INTERRUPT */
    if (fints) { fres[0] = (u8)(0xC0u | (4u - fints)); fints--; fnres = 2; }
    else if (fint) { fres[0] = (u8)fst0; fint = 0; fnres = 2; }
    else { fres[0] = 0x80; fnres = 1; }
    fres[1] = (u8)fpcn;
    fbusy_len = 0;
    break;
  case 0x07: fpcn = 0; fst0 = 0x20; fint = 1; break;
  case 0x0F: fpcn = fcmd[2]; fst0 = 0x20u | (fcmd[1] & 4u); fint = 1; break;
  case 0x04:
    fres[0] = (u8)((sim_disk_state == 2 ? 0x40u : 0u) | 0x28u | (fpcn ? 0u : 0x10u) | (fcmd[1] & 4u));
    fnres = 1;
    fbusy_len = 0;
    break;
  case 0x4A: {
    u8 c = (u8)(sim_disk_spt == 15u ? fpcn : fpcn / 2u);
    if (fdc_at(c, 5)) fdc_done((u8)(h << 2), 0, 0, c, h, 5, 2, 20000ul);
    else fdc_done((u8)(0x40u | (h << 2)), 1, 0, 0, 0, 0, 0, 400000ul);
    break;
  }
  case 0x46: fdc_data(0); break;
  case 0x45: fdc_data(1); break;
  case 0x4D: fdc_format(); break;
  }
}

static u8 fdc_read(u16 p) {
  if (p == 0x3F4) {
    if (!(fdor & 4u))
      return 0;
    if (fstuck || (fnres && it8_clock_us() - fbusy_t < fbusy_len))
      return 0x10;
    if (mode == SIM_STALL && fsectors >= 300ul && fnres) {
      fsectors = 0;
      stall(50000ul);
    }
    return fnres ? 0xD0 : fn ? 0x90 : 0x80;
  }
  if (p == 0x3F5 && fnres) {
    u8 v = fres[fpos++];
    if (fpos >= fnres)
      fnres = 0;
    return v;
  }
  return 0;
}

static void fdc_write(u16 p, u8 v) {
  if (p == 0x3F2) {
    if (!(fdor & 4u) && (v & 4u)) {
      fints = 4;
      fn = fnres = 0;
    }
    if (!(v & 4u))
      fstuck = 0;
    fdor = v;
  } else if (p == 0x3F7) {
    fccr = v;
  } else if (p == 0x3F5 && !fnres && !fstuck && (fdor & 4u)) {
    if (fn == 0)
      fneed = v == 0x03 || v == 0x0F ? 3u : v == 0x07 || v == 0x4A || v == 0x04 ? 2u : v == 0x46 || v == 0x45 ? 9u : v == 0x4D ? 6u : 1u;
    fcmd[fn++] = v;
    if (fn == fneed)
      fdc_exec();
  }
}

/* ---- the NE2000 ---- */

static u8 IT8_FAR *nram;      /* 8 KB, seen twice in 4000h-7FFFh */
static unsigned nram_seg;
static u8 ncr, nisr, nmar5;
static unsigned nrsar, nrbcr;

static u8 ne_prom(unsigned i) {
  static const u8 mac[6] = { 0x02, 0x00, 0x00, 0x51, 0x4D, 0x01 }; /* a locally administered address */
  return i < 12u ? mac[i / 2u] : 0x42;
}

static u8 IT8_FAR *ne_at(void) { return nrsar >= 0x4000u && nrsar < 0x8000u ? nram + (nrsar & 0x1FFFu) : NULL; }
static void ne_step(void) { nrsar++; if (nrbcr && --nrbcr == 0) nisr |= 0x40; }

static u8 ne_read(u16 p) {
  unsigned r = p & 0x1Fu;
  u8 v = 0;
  if (r >= 0x10u && r < 0x18u) {
    v = nrsar < 32u ? ne_prom(nrsar) : ne_at() ? *ne_at() : 0xFF;
    ne_step();
  } else if (r >= 0x18u) {
    nisr |= 0x80;
  } else if (r == 0) {
    v = ncr;
  } else if (ncr & 0x40u) {
    v = r == 0x0Du ? nmar5 : 0;
  } else {
    v = r == 7u ? nisr : r == 0x0Au ? 0x50 : r == 0x0Bu ? 0x70 : 0;
  }
  return v;
}

static void ne_write(u16 p, u8 v) {
  unsigned r = p & 0x1Fu;
  if (r >= 0x10u && r < 0x18u) {
    if (ne_at())
      *ne_at() = v;
    ne_step();
  } else if (r == 0) {
    ncr = (u8)(v | (ncr & 2u));   /* the start bit stays on after a stop */
  } else if (ncr & 0x40u) {
    if (r == 0x0Du) nmar5 = v;
  } else {
    switch (r) {
    case 7: nisr &= (u8)~v; break;
    case 8: nrsar = (nrsar & 0xFF00u) | v; break;
    case 9: nrsar = (nrsar & 0xFFu) | ((unsigned)v << 8); break;
    case 10: nrbcr = (nrbcr & 0xFF00u) | v; break;
    case 11: nrbcr = (nrbcr & 0xFFu) | ((unsigned)v << 8); break;
    }
  }
}

static int cards_reset(void) {
  ncr = 0x21;
  if (_dos_allocmem(0x200u, &nram_seg) != 0)
    return 0;
  nram = (u8 IT8_FAR *)MK_FP(nram_seg, 0);
  return 1;
}

/* The SCSI card: 11 address bits, a key at 779h and 379h, then 80h | base or 0 = off. */
static int sc_on = 1, sc_at;
static void sc_key(u16 host, u8 v) {
  static const u8 key[4] = { 0xB9, 0xC5, 0xAE, 0xA6 };
  const u16 p = (u16)(host & 0x7FFu);
  if (card_port(host) == 0xFFFFu) return;
  if (p == 0x779u && v == 0x59) sc_at = 1;
  else if (p != 0x379u || !sc_at) sc_at = 0;
  else if (sc_at < 5) sc_at = v == key[sc_at - 1] ? sc_at + 1 : 0;
  else { sc_on = v >> 7; sc_at = 0; }
}

u8 sim_in8(u16 p) {
  if (p >= 0xCFCu && p <= 0xCFFu)
    return (u8)(cfg_read() >> ((p & 3u) * 8u));
  if (ddma_ch(p))
    return 0xFF;
  p = card_port(p);
  if (p >= 0x1D0u && p <= 0x1D2u)
    return pg_in(p);
  if (pg_runs != 1 && (p == 0x246 || (p >= 0x340u && p <= 0x347u)))
    return 0xFF;
  if (mode == SIM_SCSI && sc_on && p >= 0x340u && p <= 0x347u)
    return 0xFF;
  if (p == 0x246 || (p >= 0x340u && p <= 0x347u))
    return gf1_read(p);
  if (p >= 0x3F0u && p <= 0x3F7u)
    return fdc_read(p);
  if (p >= 0x300u && p <= 0x31Fu)
    return ne_read(p);
  return 0xFF;
}

u16 sim_in16(u16 p) {
  if (p >= 0xCFCu && p <= 0xCFFu)
    return (u16)(cfg_read() >> ((p & 2u) * 8u));
  {
    u8 lo = sim_in8(p);   /* low byte first: a data port moves on at each read */
    return (u16)(lo | ((u16)sim_in8((u16)(p + 1u)) << 8));
  }
}

u32 sim_in32(u16 p) {
  if (p == 0xCF8u)
    return cf8;
  if (p == 0xCFCu)
    return cfg_read();
  return 0xFFFFFFFFul;
}

void sim_out8(u16 p, u8 v) {
  if (p >= 0xCFCu && p <= 0xCFFu) {
    cfg_write((u8)(p & 3u), 1, v);
    return;
  }
  if (ddma_ch(p)) {
    ddma_write(&dc[ddma_ch(p)], (u8)(p & 15u), v);
    return;
  }
  if (mode == SIM_SCSI) sc_key(p, v);
  p = card_port(p);
  if (p >= 0x1D0u && p <= 0x1D2u) pg_out(p, v);
  else if (p == 0x343u) gsel = v;
  else if (p == 0x344u) gf1_write(0, v);
  else if (p == 0x345u) gf1_write(1, v);
  else if (p == 0x347u) dram[r43] = v;
  else if (p >= 0x3F0u && p <= 0x3F7u) fdc_write(p, v);
  else if (p >= 0x300u && p <= 0x31Fu) ne_write(p, v);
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
