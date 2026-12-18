/*
 * it8dos commands on the portable service (software/core/hw/service_hw.c):
 *
 *   path      the PCI path to the IT8888 and how it is set up (no writes)
 *   gussetup  once per boot: what Windows does before a GUS run (IT8888
 *             default init, the two bridge I/O windows, bus master on the
 *             bridges, the IT8888 decode windows for the GUS at 8240h/8340h)
 *   gusup     one GUS DRAM upload by DDMA through the service, the
 *             sequence of it8888ctl gus-ddma-tone-test and the DOSBox-X
 *             bridge, then a PIO read-back of every byte
 *   clock     checks the microsecond clock against the BIOS tick
 *
 * The DOS platform for the service: in/out, PCI config mechanism #1, the
 * PIT for a microsecond clock, and a conventional-memory DMA buffer that
 * does not cross a 64 KiB boundary.
 */
#include "dos_it8888.h"

/* The service and its platform contract, compiled into this file.  It needs
   core ddma.c and it8888_cfg.c, which dos_ddma.c and dos_pci.c compile in. */
#include "../../../core/hw/service_hw.c"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- the windows Windows uses for the GUS (start_isa8888.ps1, dev_gus_doom.ps1) ---- */
/* All in the alias block (it8_alias, 8000h by default): */
#define GUS_BASE        ((u16)(it8_alias + 0x240u))   /* 240h at 8240h */
#define GUS_IOWIN_BASE  ((u32)it8_alias)              /* both bridges forward 8000h-8FFFh */
#define GUS_IOWIN_LIMIT ((u32)it8_alias + 0xFFFul)
#define GUS_CFG5C       (0xE3000000ul | (u32)(u16)(it8_alias + 0x340u)) /* GF1 340h-347h at 8340h */
#define GUS_CFG60       (0xE4000000ul | (u32)(u16)(it8_alias + 0x240u)) /* 240h-24Fh at 8240h */
/* cfg40 after the default init: channels 0/1 at alias + 380h/390h (83918381) */
#define IT8_CFG40_INIT  (((u32)(u16)(it8_alias | 0x391u) << 16) | (u32)(u16)(it8_alias | 0x381u))
#define GUS_DMA_CH      1u
#define DDMA_RATE       120000ul  /* bytes/s: the first TC poll at this rate (bridge default) */
#define TC_TIMEOUT_MS   3000ul
#define DMA_BUF_SIZE    32768ul

#define GUS_REGSEL  0x103u
#define GUS_DATALO  0x104u
#define GUS_DATAHI  0x105u
#define GUS_DRAMIO  0x107u

#define BIOS_TICKS ((volatile u32 IT8_FAR *)MK_FP(0x40, 0x6C))

typedef struct dos_path {
  IT8_PCI_DEV it8888;
  IT8_PCI_DEV it8893;   /* the PCI bridge whose secondary bus holds the IT8888 */
  IT8_PCI_DEV root;     /* the bridge (root port) above that */
  int have_it8893, have_root;
} dos_path;

/* ---- PCI path ---- */

static int find_parent(u8 bus, IT8_PCI_DEV *out) {
  unsigned int b, d, f;
  for (b = 0; b < 256u; ++b) {
    for (d = 0; d < 32u; ++d) {
      for (f = 0; f < 8u; ++f) {
        u16 v = (u16)it8_pci_read((u8)b, (u8)d, (u8)f, 0x00, 2);
        u8 hdr;
        if (v == 0xFFFFu || v == 0x0000u) {
          if (f == 0)
            break;
          continue;
        }
        hdr = (u8)it8_pci_read((u8)b, (u8)d, (u8)f, 0x0E, 1);
        if ((hdr & 0x7Fu) == 1u &&
            (u8)it8_pci_read((u8)b, (u8)d, (u8)f, 0x19, 1) == bus) {
          out->bus = (u8)b;
          out->dev = (u8)d;
          out->fn = (u8)f;
          out->vendor = v;
          out->device = (u16)it8_pci_read((u8)b, (u8)d, (u8)f, 0x02, 2);
          out->revision = (u8)it8_pci_read((u8)b, (u8)d, (u8)f, 0x08, 1);
          return 1;
        }
        if (f == 0 && (hdr & 0x80u) == 0)
          break;
      }
    }
  }
  return 0;
}

static int find_path(dos_path *p) {
  memset(p, 0, sizeof(*p));
  if (!it8_pci_find(IT8888_VENDOR_ID_DEFAULT, IT8888_DEVICE_ID_DEFAULT, &p->it8888)) {
    puts("IT8888 not found by vendor/device 1283:8888");
    return 0;
  }
  if (p->it8888.bus != 0)
    p->have_it8893 = find_parent(p->it8888.bus, &p->it8893);
  if (p->have_it8893 && p->it8893.bus != 0)
    p->have_root = find_parent(p->it8893.bus, &p->root);
  return 1;
}

static u32 rd(const IT8_PCI_DEV *d, u8 off, u8 w) {
  return it8_pci_read(d->bus, d->dev, d->fn, off, w);
}

static void bridge_window(const IT8_PCI_DEV *d, u32 *base, u32 *limit) {
  u8 b = (u8)rd(d, 0x1C, 1), l = (u8)rd(d, 0x1D, 1);
  u32 bu = 0, lu = 0;
  if ((b & 0x0Fu) == 1u) { /* 32-bit I/O addressing */
    bu = rd(d, 0x30, 2);
    lu = rd(d, 0x32, 2);
  }
  *base = (bu << 16) | ((u32)(b & 0xF0u) << 8);
  *limit = (lu << 16) | ((u32)(l & 0xF0u) << 8) | 0xFFFul;
}

/* 1 = forwards 8000h-8FFFh with I/O and bus master on */
static int bridge_ok(const IT8_PCI_DEV *d, int print, const char *name) {
  u32 base, limit;
  u16 cmd = (u16)rd(d, 0x04, 2);
  int ok;
  bridge_window(d, &base, &limit);
  ok = base <= GUS_IOWIN_BASE && limit >= GUS_IOWIN_LIMIT && (cmd & 0x0005u) == 0x0005u;
  if (print)
    printf("%-6s %02X:%02X.%u %04X:%04X cmd=%04X I/O window %05lX-%05lX%s\n", name,
           d->bus, d->dev, d->fn, d->vendor, d->device, cmd, base, limit,
           ok ? "" : "   <- needs the alias block (it8dos -a), I/O and bus master on");
  return ok;
}

/* 1 = set up as gussetup leaves it */
static int path_ok(const dos_path *p, int print) {
  u32 c40 = rd(&p->it8888, 0x40, 4), c5c = rd(&p->it8888, 0x5C, 4),
      c60 = rd(&p->it8888, 0x60, 4);
  u16 cmd = (u16)rd(&p->it8888, 0x04, 2);
  int ok = 1;
  if (!p->have_it8893 || !p->have_root) {
    if (print)
      puts("bridges above the IT8888 not found (it is on bus 0, or the bus numbers are not set)");
    return 0;
  }
  ok &= bridge_ok(&p->root, print, "root");
  ok &= bridge_ok(&p->it8893, print, "bridge");
  if (print)
    printf("IT8888 %02X:%02X.%u rev %02X cmd=%04X cfg40=%08lX cfg5C=%08lX cfg60=%08lX\n",
           p->it8888.bus, p->it8888.dev, p->it8888.fn, p->it8888.revision, cmd, c40, c5c, c60);
  if ((cmd & 0x0007u) != 0x0007u || c40 != IT8_CFG40_INIT) {
    if (print)
      printf("  IT8888 default init not done (cfg40 should be %08lX, cmd bits 7)\n", IT8_CFG40_INIT);
    ok = 0;
  }
  if (c5c != GUS_CFG5C || c60 != GUS_CFG60) {
    if (print)
      printf("  GUS decode windows not set (want cfg5C=%08lX cfg60=%08lX)\n", GUS_CFG5C, GUS_CFG60);
    ok = 0;
  }
  return ok;
}

int it8_cmd_path(void) {
  dos_path p;
  if (!find_path(&p))
    return 2;
  puts(path_ok(&p, 1) ? "set up for the GUS: it8dos gusup can run" :
                        "not set up for the GUS: run it8dos gussetup (once per boot)");
  return 0;
}

static void enable_bus_master(const IT8_PCI_DEV *d) {
  u16 cmd = (u16)rd(d, 0x04, 2);
  if (cmd != 0xFFFFu && (cmd & 0x0004u) == 0)
    it8_pci_write(d->bus, d->dev, d->fn, 0x04, 2, (u32)(cmd | 0x0004u));
}

int it8_cmd_gussetup(void) {
  dos_path p;
  IT8_CONTEXT ctx;
  u32 base, limit;
  if (!find_path(&p))
    return 2;
  if (!p.have_it8893 || !p.have_root) {
    path_ok(&p, 1);
    return 2;
  }
  /* Once per boot: a second init with a bridge window froze the PC on
     Windows (2026-12-11).  The bridge window already in place means this
     boot was set up. */
  bridge_window(&p.it8893, &base, &limit);
  if (rd(&p.it8888, 0x40, 4) == IT8_CFG40_INIT && base <= GUS_IOWIN_BASE &&
      limit >= GUS_IOWIN_LIMIT) {
    path_ok(&p, 1);
    puts("This boot is set up already: nothing written.  (Never set up twice in one boot.)");
    return 0;
  }
  it8_zero_context(&ctx);
  ctx.pci = p.it8888;
  if (it8_apply_default_init(&ctx) != IT8_OK) {
    puts("IT8888 does not answer (command register reads FFFF): nothing more written");
    return 2;
  }
  if (it8_bridge_set_iowin(p.root.bus, p.root.dev, p.root.fn, GUS_IOWIN_BASE, GUS_IOWIN_LIMIT) != IT8_OK ||
      it8_bridge_set_iowin(p.it8893.bus, p.it8893.dev, p.it8893.fn, GUS_IOWIN_BASE, GUS_IOWIN_LIMIT) != IT8_OK) {
    puts("bridge window failed");
    return 2;
  }
  enable_bus_master(&p.root);
  enable_bus_master(&p.it8893);
  it8_pci_write(p.it8888.bus, p.it8888.dev, p.it8888.fn, 0x5C, 4, GUS_CFG5C);
  it8_pci_write(p.it8888.bus, p.it8888.dev, p.it8888.fn, 0x60, 4, GUS_CFG60);
  if (!path_ok(&p, 1)) {
    puts("set up written, but the path does not read back as expected");
    return 2;
  }
  puts("set up for the GUS: it8dos gusup can run");
  return 0;
}

/* ---- the DOS platform ---- */

typedef struct dos_plat {
  IT8_PCI_DEV d;
  u8 IT8_FAR *buf;
  u32 phys;
  unsigned seg;
} dos_plat;

static int p_r8(void *c, uint16_t port, uint8_t *v) { (void)c; *v = it8_in8(port); return 0; }
static int p_w8(void *c, uint16_t port, uint8_t v) { (void)c; it8_out8(port, v); return 0; }
static int p_r16(void *c, uint16_t port, uint16_t *v) { (void)c; *v = it8_in16(port); return 0; }
static int p_w16(void *c, uint16_t port, uint16_t v) { (void)c; it8_out16(port, v); return 0; }
static int p_w32(void *c, uint16_t port, uint32_t v) { (void)c; it8_out32(port, (u32)v); return 0; }
static int p_cfr(void *c, uint8_t off, uint8_t w, uint32_t *v) {
  dos_plat *p = (dos_plat *)c;
  *v = (uint32_t)it8_pci_read(p->d.bus, p->d.dev, p->d.fn, off, w);
  return 0;
}
static int p_cfw(void *c, uint8_t off, uint8_t w, uint32_t v) {
  dos_plat *p = (dos_plat *)c;
  it8_pci_write(p->d.bus, p->d.dev, p->d.fn, off, w, (u32)v);
  return 0;
}

/* The PIT in mode 2 (rate generator, same 18.2 Hz as the BIOS): counter 0
   counts 65536..1 once per tick, so tick*65536 + elapsed is a 1.193182 MHz
   clock.  The BIOS leaves it in mode 3, which counts by two. */
static void pit_mode2(void) {
  _disable();
  outp(0x43, 0x34);
  outp(0x40, 0);
  outp(0x40, 0);
  _enable();
}
static void pit_restore(void) {
  _disable();
  outp(0x43, 0x36);
  outp(0x40, 0);
  outp(0x40, 0);
  _enable();
}
static uint64_t last_units;
static uint32_t p_ticks(void *c) {
  u32 bios;
  u16 cnt, elapsed;
  u8 lo, hi, irr;
  uint64_t units;
  (void)c;
  _disable();
  outp(0x43, 0x00);         /* latch counter 0 */
  lo = (u8)inp(0x40);
  hi = (u8)inp(0x40);
  bios = *BIOS_TICKS;
  outp(0x20, 0x0A);         /* PIC: read IRR */
  irr = (u8)inp(0x20);
  _enable();
  cnt = (u16)(lo | ((u16)hi << 8));
  elapsed = (u16)(0u - cnt); /* 65536 - cnt; a count of 0 is 65536 */
  /* the counter reloaded but the tick interrupt has not run yet */
  if ((irr & 1u) && elapsed < 0x8000u)
    bios++;
  units = ((uint64_t)bios << 16) | elapsed;
  /* Where the IRQ 0 request shows up later than the counter reload (DOSBox
     raises it on its 1 ms event grid), a read can land one tick (65536
     counts, 55 ms) short of the one before.  Put the tick back so the clock
     never runs backwards; a read that far apart is not this case. */
  if (units < last_units && last_units - units <= 0x10000u)
    units += 0x10000u;
  last_units = units;
  return (uint32_t)((units * 3433u) >> 12); /* x 0.83810 us (1/1.193182 MHz = 0.83810) */
}
u32 it8_clock_us(void) { return (u32)p_ticks(0); }

static int p_dmaw(void *c, uint32_t off, const uint8_t *data, uint32_t n) {
  dos_plat *p = (dos_plat *)c;
  _fmemcpy(p->buf + (unsigned)off, data, (size_t)n);
  return 0;
}

/* DMA_BUF_SIZE bytes of conventional memory that do not cross 64 KiB. */
static int buf_alloc(dos_plat *p) {
  u32 start;
  if (_dos_allocmem(0x1000u, &p->seg) != 0) /* 64 KiB */
    return 0;
  p->phys = (u32)p->seg << 4;
  start = p->phys;
  if ((start & 0xFFFFul) > 0x10000ul - DMA_BUF_SIZE)
    start = (start + 0xFFFFul) & ~0xFFFFul;
  p->buf = (u8 IT8_FAR *)MK_FP((unsigned)(start >> 4), 0);
  p->phys = start;
  return 1;
}

static void plat_fill(isa8888_platform *pl, dos_plat *p) {
  memset(pl, 0, sizeof(*pl));
  pl->ctx = p;
  pl->io_read8 = p_r8;
  pl->io_write8 = p_w8;
  pl->io_read16 = p_r16;
  pl->io_write16 = p_w16;
  pl->io_write32 = p_w32;
  pl->cfg_read = p_cfr;
  pl->cfg_write = p_cfw;
  pl->ticks_us = p_ticks;
  pl->dma_size = p->buf ? DMA_BUF_SIZE : 0;
  pl->dma_phys = p->phys;
  pl->dma_write = p_dmaw;
}

int it8_cmd_clock(void) {
  u32 b0, t0, t1;
  int i;
  pit_mode2();
  b0 = *BIOS_TICKS;
  while (*BIOS_TICKS == b0) {
  }
  t0 = p_ticks(0);
  for (i = 0; i < 4; ++i) {
    u32 t, m = 0, prev = p_ticks(0);
    b0 = *BIOS_TICKS;
    while (*BIOS_TICKS == b0) {
      t = p_ticks(0);
      if (t < prev)
        m++;
      prev = t;
    }
    if (m)
      printf("clock went backwards %lu times\n", m);
  }
  t1 = p_ticks(0);
  pit_restore();
  printf("4 BIOS ticks = %lu us (expect about 219700)\n", t1 - t0);
  return (t1 - t0 > 200000ul && t1 - t0 < 240000ul) ? 0 : 1;
}

/* ---- GUS through the backend ---- */

static isa8888_svc S;
static isa8888_backend B;

static int gw(uint16_t off, uint8_t v) { return B.port_write(B.ctx, (uint16_t)(GUS_BASE + off), v); }
static int gr(uint16_t off, uint8_t *v) { return B.port_read(B.ctx, (uint16_t)(GUS_BASE + off), v); }

/* reg 43h = addr[15:0], reg 44h high byte = addr[23:16] (gus_dram_set_addr) */
static int dram_addr(u32 a) {
  return gw(GUS_REGSEL, 0x43) || gw(GUS_DATALO, (u8)a) || gw(GUS_DATAHI, (u8)(a >> 8)) ||
         gw(GUS_REGSEL, 0x44) || gw(GUS_DATALO, 0) || gw(GUS_DATAHI, (u8)(a >> 16));
}
static int dram_w(u32 a, u8 v) { return dram_addr(a) || gw(GUS_DRAMIO, v); }
static int dram_r(u32 a, u8 *v) { return dram_addr(a) || gr(GUS_DRAMIO, v); }

static u8 pattern(u32 i) { return (u8)((i * 7u + (i >> 8) * 13u + 0x35u) & 0xFFu); }

int it8_cmd_gusup(int argc, char **argv) {
  dos_path path;
  dos_plat dp;
  isa8888_platform pl;
  isa8888_svc_opts o;
  u32 bytes = (argc > 2) ? strtoul(argv[2], NULL, 0) : 8192ul;
  u32 dram = (argc > 3) ? strtoul(argv[3], NULL, 0) : 0x100ul;
  u32 i, bad = 0, expect_ms, first_ms, polls = 0;
  uint64_t t_kick = 0, t_tc = 0, t_fin = 0, now;
  int rc, tc = 0, slow = 0, gone = 0;
  u8 v, v2;
  uint32_t retries = 0, cfg54 = 0, cmdstat = 0;
  static u8 chunk[512];

  if (bytes == 0 || bytes > DMA_BUF_SIZE || (dram & 0xFu) || dram + bytes > 0x100000ul) {
    printf("gusup [bytes 1..%lu] [dram_addr, 16-byte aligned]\n", DMA_BUF_SIZE);
    return 1;
  }
  if (!find_path(&path))
    return 2;
  if (!path_ok(&path, 1)) {
    puts("not set up for the GUS: run it8dos gussetup first (once per boot). Nothing armed.");
    return 3;
  }
  memset(&dp, 0, sizeof dp);
  dp.d = path.it8888;
  if (!buf_alloc(&dp)) {
    puts("no 64 KiB of conventional memory for the DMA buffer");
    return 2;
  }
  plat_fill(&pl, &dp);
  memset(&o, 0, sizeof o); /* no init (gussetup did it), no guard port (GUS) */
  pit_mode2();
  rc = isa8888_svc_open(&S, &pl, &o);
  if (rc != ISA8888_SVC_OK) {
    printf("service open failed (%d)\n", rc);
    goto out;
  }
  isa8888_svc_backend(&S, &B);
  printf("gusup: %lu bytes to GUS DRAM %05lX on ch%u (window %04X), buffer %05lX\n", bytes,
         dram, GUS_DMA_CH, S.ddma_base[GUS_DMA_CH], dp.phys);

  /* The card must answer before anything is armed: with no card on the bus
     DREQ1 floats, and unmasking it froze the PC (rule 3). */
  if (dram_w(dram, 0x55) || dram_r(dram, &v) || dram_w(dram, 0xAA) || dram_r(dram, &v2) ||
      v != 0x55 || v2 != 0xAA) {
    printf("GUS DRAM test at %05lX read %02X/%02X, want 55/AA: no GUS at %04X. Nothing armed.\n",
           dram, v, v2, GUS_BASE);
    rc = 4;
    goto out;
  }

  /* pattern in the buffer, its complement in DRAM */
  for (i = 0; i < bytes; i += sizeof chunk) {
    u32 k, n = bytes - i > sizeof chunk ? sizeof chunk : bytes - i;
    for (k = 0; k < n; ++k)
      chunk[k] = pattern(i + k);
    if (B.dma_write(B.ctx, i, chunk, n)) {
      puts("DMA buffer write failed");
      rc = 2;
      goto out;
    }
  }
  for (i = 0; i < bytes; ++i)
    if (dram_w(dram + i, (u8)~pattern(i))) {
      puts("GUS write failed");
      rc = 2;
      goto out;
    }

  /* arm + start, kick (42h = dram >> 4, 41h = 01h), stay off the bus for
     the expected time, poll 41h bit 6, finish at once (gus_run_transfer) */
  expect_ms = (bytes * 1000ul) / DDMA_RATE;
  first_ms = expect_ms ? expect_ms : 1;
  now = B.now_us(B.ctx);
  if (B.ddma_arm_start(B.ctx, GUS_DMA_CH, bytes,
                       now + ((uint64_t)expect_ms + 1u + TC_TIMEOUT_MS + 1000u) * 1000u)) {
    puts("DDMA arm failed: nothing kicked");
    rc = 5;
    goto out;
  }
  if (gw(GUS_REGSEL, 0x42) || gw(GUS_DATALO, (u8)(dram >> 4)) ||
      gw(GUS_DATAHI, (u8)(dram >> 12)) || gw(GUS_REGSEL, 0x41) || gw(GUS_DATAHI, 0x01)) {
    B.ddma_finish(B.ctx, &gone);
    puts("GF1 kick failed; finished the channel");
    rc = 5;
    goto out;
  }
  t_kick = B.now_us(B.ctx);
  B.sleep_ms(B.ctx, first_ms);
  for (;;) {
    uint64_t t_rd = B.now_us(B.ctx);
    u8 c = 0;
    int e = gr(GUS_DATAHI, &c);
    polls++;
    if (e || B.now_us(B.ctx) - t_rd >= 20000u) {
      slow = 1;
      break;
    }
    if (c & 0x40) {
      tc = 1;
      t_tc = B.now_us(B.ctx);
      break;
    }
    if (B.now_us(B.ctx) - t_kick >= (uint64_t)TC_TIMEOUT_MS * 1000u)
      break;
    isa8888_svc_poll(&S);
    if (!S.armed)
      break; /* the watchdog finished it */
    B.sleep_ms(B.ctx, 1);
  }
  if (S.armed)
    B.ddma_finish(B.ctx, &gone);
  else
    gone = S.fin_cmdstat == ISA8888_CFG_NO_ANSWER;
  t_fin = B.now_us(B.ctx);
  B.finish_info(B.ctx, &retries, &cfg54, &cmdstat);
  printf("%s %lu us after the kick (%lu polls, first at %lu ms), finished %lu us later\n",
         tc ? "TC" : "no TC", (u32)((tc ? t_tc : t_fin) - t_kick), polls, first_ms,
         tc ? (u32)(t_fin - t_tc) : 0ul);
  printf("finish: cfg04=%08lX retries=%lu cfg54=%08lX%s\n", (u32)cmdstat, (u32)retries,
         (u32)cfg54, gone ? "  IT8888 NOT ANSWERING" : "");
  if (gone) {
    puts("The IT8888 does not answer after the finish: no more card access. Power off before the next run.");
    rc = 6;
    goto out;
  }
  if (!tc) {
    gw(GUS_DATAHI, 0x00); /* 41h still selected: stop the GF1 DMA, drop DREQ */
    printf("no terminal count%s: the upload did not finish\n", slow ? " (a 41h poll was slow)" : "");
    rc = 7;
    goto out;
  }

  for (i = 0; i < bytes; ++i) {
    if (dram_r(dram + i, &v)) {
      puts("GUS read failed");
      rc = 2;
      goto out;
    }
    if (v != pattern(i)) {
      if (bad < 8)
        printf("  mismatch at +%lu: DRAM %02X, buffer %02X\n", i, v, pattern(i));
      bad++;
    }
  }
  printf("verify %lu bytes: %lu mismatches -> %s\n", bytes, bad, bad ? "FAIL" : "OK");
  rc = bad ? 8 : 0;

out:
  if (B.ctx) {
    isa8888_svc_close(&S);
    printf("service: %lu accesses, slowest %lu us (%s %04X), %lu at 20 ms or more, watchdog %lu\n",
           (u32)S.st.accesses, (u32)S.st.max_us,
           S.st.max_kind <= ISA8888_SVC_ACC_PORT_WRITE ? "port" : "cfg", S.st.max_where,
           (u32)S.st.slow, (u32)S.st.watchdog);
  }
  pit_restore();
  _dos_freemem(dp.seg);
  return rc;
}
