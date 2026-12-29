/*
 * it8dos commands on the portable service (software/core/hw/service_hw.c):
 *
 * The commands on several cards at once (setup, cards, test) are in
 * dos_cards.c and use this file's service and path.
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
#include "dos_svc.h"

/* The service and its platform contract, compiled into this file.  It needs
   core ddma.c and it8888_cfg.c, which dos_ddma.c and dos_pci.c compile in. */
#include "../../../core/hw/service_hw.c"
/* The PCI path (the bridge above, window decode, what each bridge needs,
   ASM1083 slow decode): core hw/pci_path.c, shared with it8888vdma and
   it8888ctl bridge-open. */
#include "../../../core/hw/pci_path.c"
/* GF1 register access, DRAM peek/poke and the DDMA upload sequence: core
   cards/isa8888_gf1.c, shared with it8888ctl. */
#include "../../../core/cards/isa8888_gf1.c"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- the windows Windows uses for the GUS (dev_gus_doom.ps1) ---- */
/* All in the alias block (it8_alias, 8000h by default): */
#define GUS_BASE        ((u16)(it8_alias + 0x240u))   /* 240h at 8240h */
#define GUS_IOWIN_BASE  ((u32)it8_alias)              /* both bridges forward 8000h-8FFFh */
#define GUS_IOWIN_LIMIT ((u32)it8_alias + 0xFFFul)
/* fast decode; behind an ASM1083 written as slow (path_cfg: isa8888_path_slow_decode) */
#define GUS_CFG5C       isa8888_cfg_pos_decode((u16)(it8_alias + 0x340u), 3, ISA8888_POS_IO_SPEED_FAST, 0) /* GF1 340h-347h at 8340h */
#define GUS_CFG60       isa8888_cfg_pos_decode((u16)(it8_alias + 0x240u), 4, ISA8888_POS_IO_SPEED_FAST, 0) /* 240h-24Fh at 8240h */
/* cfg40 after the default init: channels 0/1 at alias + 380h/390h (83918381) */
#define IT8_CFG40_INIT  (((u32)(u16)(it8_alias | 0x391u) << 16) | (u32)(u16)(it8_alias | 0x381u))
#define GUS_DMA_CH      1u
#define DDMA_RATE       120000ul  /* bytes/s: the first TC poll at this rate (bridge default) */
#define TC_TIMEOUT_MS   3000ul
#define DMA_BUF_SIZE    32768ul

#define BIOS_TICKS ((volatile u32 IT8_FAR *)MK_FP(0x40, 0x6C))

/* ---- PCI path ---- */

/* isa8888_cfg_read32_fn on CF8/CFC */
static int path_rd(void *unused, uint8_t b, uint8_t d, uint8_t f, uint8_t off, uint32_t *v) {
  (void)unused;
  *v = it8_pci_read(b, d, f, off, 4);
  return 1;
}

int it8_find_card(IT8_PCI_DEV *out) {
  unsigned n = 0;
  if (it8_pci_find_n(IT8888_VENDOR_ID_DEFAULT, IT8888_DEVICE_ID_DEFAULT, it8_card, out))
    return 1;
  while (it8_pci_find_n(IT8888_VENDOR_ID_DEFAULT, IT8888_DEVICE_ID_DEFAULT, n + 1u, NULL))
    ++n;
  if (n)
    printf("ISA8888 number %u was asked for, but this PC has %u (vendor/device 1283:8888)\n", it8_card, n);
  else
    puts("IT8888 not found by vendor/device 1283:8888");
  return 0;
}

int it8_path_find(dos_path *p) {
  isa8888_pci_node n[ISA8888_PATH_MAX];
  unsigned i;
  memset(p, 0, sizeof(*p));
  if (!it8_find_card(&p->it8888))
    return 0;
  if (!isa8888_path_walk(path_rd, NULL, 0, p->it8888.bus, n, ISA8888_PATH_MAX, &p->n_up))
    p->n_up = 0;
  for (i = 0; i < p->n_up; ++i) {
    p->up[i].bus = n[i].bus;
    p->up[i].dev = n[i].dev;
    p->up[i].fn = n[i].fn;
    p->up[i].vendor = n[i].vendor;
    p->up[i].device = n[i].device;
    p->up[i].revision = n[i].revision;
  }
  if (p->n_up)
    p->asm108x = isa8888_path_is_asm108x(p->up[p->n_up - 1].vendor, p->up[p->n_up - 1].device);
  return 1;
}

static u32 rd(const IT8_PCI_DEV *d, u8 off, u8 w) {
  return it8_pci_read(d->bus, d->dev, d->fn, off, w);
}

/* an IT8888 window value as this path needs it: slow decode behind an ASM1083
   (a fast window there freezes the PC at the next config cycle after card I/O) */
u32 it8_path_cfg(const dos_path *p, u8 off, u32 v) {
  return p->asm108x ? (u32)isa8888_path_slow_decode(off, 4, v, NULL) : v;
}

/* what the bridge needs so the alias block reaches the IT8888 (as it8888ctl bridge-open) */
static void bridge_plan(const IT8_PCI_DEV *d, isa8888_bridge_plan *pl) {
  isa8888_pci_node n;
  memset(&n, 0, sizeof(n));
  n.bus = d->bus; n.dev = d->dev; n.fn = d->fn;
  n.vendor = d->vendor; n.device = d->device;
  n.progif = (u8)rd(d, 0x09, 1);
  isa8888_path_bridge_plan(&n, rd(d, 0x04, 4), rd(d, 0x1C, 4), rd(d, 0x30, 4), rd(d, 0x3C, 4), (u8)rd(d, 0x40, 1),
                           GUS_IOWIN_BASE, GUS_IOWIN_LIMIT, pl);
}

/* 1 = forwards the alias block with I/O and bus master on, ISA Enable off */
int it8_bridge_ok(const IT8_PCI_DEV *d, int print, const char *name) {
  isa8888_bridge_plan pl;
  bridge_plan(d, &pl);
  if (print)
    printf("%-6s %02X:%02X.%u %04X:%04X cmd=%04X I/O window %05lX-%05lX%s%s\n", name,
           d->bus, d->dev, d->fn, d->vendor, d->device, pl.old_command, (u32)pl.win_base, (u32)pl.win_limit,
           pl.subtractive ? " (subtractive)" : "",
           pl.flags ? "   <- needs the alias block window, I/O and bus master on, ISA Enable off (it8dos gussetup)" : "");
  return pl.flags == 0;
}

/* every bridge above the IT8888 passes the alias block */
static int bridges_ok(const dos_path *p, int print) {
  unsigned i;
  int ok = 1;
  for (i = 0; i < p->n_up; ++i)
    ok &= it8_bridge_ok(&p->up[i], print, i == 0 ? "root" : "bridge");
  return ok;
}

static int bridges_known(const dos_path *p) {
  if (p->n_up || p->it8888.bus == 0)
    return 1;
  puts("bridges above the IT8888 not found (the bus numbers are not set)");
  return 0;
}

/* a decode register that covers the GUS's ports as this path needs it:
   gussetup's own window, or the wider one of `setup` */
static int gus_window(const dos_path *p, u8 off, u32 v, u16 base, u32 len) {
  return isa8888_cfg_pos_covers(v, base, len) && it8_path_cfg(p, off, v) == v;
}

/* 1 = set up as gussetup or setup leaves it */
static int path_ok(const dos_path *p, int print) {
  u32 c40 = rd(&p->it8888, 0x40, 4), c5c = rd(&p->it8888, 0x5C, 4),
      c60 = rd(&p->it8888, 0x60, 4);
  u16 cmd = (u16)rd(&p->it8888, 0x04, 2);
  int ok = 1;
  if (!bridges_known(p))
    return 0;
  ok &= bridges_ok(p, print);
  if (print)
    printf("IT8888 %02X:%02X.%u rev %02X cmd=%04X cfg40=%08lX cfg5C=%08lX cfg60=%08lX\n",
           p->it8888.bus, p->it8888.dev, p->it8888.fn, p->it8888.revision, cmd, c40, c5c, c60);
  if ((cmd & 0x0007u) != 0x0007u || c40 != IT8_CFG40_INIT) {
    if (print)
      printf("  IT8888 default init not done (cfg40 should be %08lX, cmd bits 7)\n", IT8_CFG40_INIT);
    ok = 0;
  }
  if (!gus_window(p, 0x5C, c5c, (u16)(it8_alias + 0x340u), 8) || !gus_window(p, 0x60, c60, GUS_BASE, 16)) {
    if (print)
      printf("  GUS decode windows not set (want cfg5C=%08lX cfg60=%08lX or larger)\n",
             it8_path_cfg(p, 0x5C, GUS_CFG5C), it8_path_cfg(p, 0x60, GUS_CFG60));
    ok = 0;
  }
  return ok;
}

int it8_cmd_path(void) {
  dos_path p;
  if (!it8_path_find(&p))
    return 2;
  puts(path_ok(&p, 1) ? "set up for the GUS: it8dos gusup can run" :
                        "not set up for the GUS: run it8dos gussetup (once per boot)");
  return 0;
}

/* Another ISA8888 that is set up behind this bridge keeps its port block: the
   window then holds both. */
static void keep_others(const IT8_PCI_DEV *d, u32 *base, u32 *limit) {
  u32 busses = rd(d, 0x18, 4), b;
  IT8_PCI_DEV o;
  unsigned n;
  for (n = 1; it8_pci_find_n(IT8888_VENDOR_ID_DEFAULT, IT8888_DEVICE_ID_DEFAULT, n, &o); ++n) {
    if (o.bus < (u8)(busses >> 8) || o.bus > (u8)(busses >> 16))
      continue;
    b = isa8888_cfg_ddma_base(rd(&o, 0x40, 4), 1) & 0xF000u;
    if (b && b < *base)
      *base = b;
    if (b && b + 0xFFFul > *limit)
      *limit = b + 0xFFFul;
  }
}

/* the writes bridge_plan asks for: window, command (I/O + bus master), bridge control */
int it8_bridge_apply(const IT8_PCI_DEV *d) {
  isa8888_bridge_plan pl;
  u32 base = GUS_IOWIN_BASE, limit = GUS_IOWIN_LIMIT;
  bridge_plan(d, &pl);
  if (pl.flags & ISA8888_PLAN_OPEN_WINDOW)
    keep_others(d, &base, &limit);
  if ((pl.flags & ISA8888_PLAN_OPEN_WINDOW) && it8_bridge_set_iowin(d->bus, d->dev, d->fn, base, limit) != IT8_OK)
    return 0;
  if (pl.flags & ISA8888_PLAN_OPEN_WINDOW)
    bridge_plan(d, &pl);   /* the window write turned I/O on: read the command again */
  if (pl.flags & ISA8888_PLAN_COMMAND)
    it8_pci_write(d->bus, d->dev, d->fn, 0x04, 2, (u32)pl.command);
  if (pl.flags & ISA8888_PLAN_BRIDGE_CONTROL)
    it8_pci_write(d->bus, d->dev, d->fn, 0x3E, 2, (u32)pl.bridge_control);
  return 1;
}

int it8_cmd_gussetup(void) {
  dos_path p;
  IT8_CONTEXT ctx;
  unsigned i;
  if (!it8_path_find(&p))
    return 2;
  if (!bridges_known(&p))
    return 2;
  /* Once per boot: a second init with a bridge window froze the PC on
     Windows (2026-12-11).  The IT8888 at its init values and both bridges
     already passing the alias block mean this boot was set up. */
  if (rd(&p.it8888, 0x40, 4) == IT8_CFG40_INIT && bridges_ok(&p, 0)) {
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
  for (i = 0; i < p.n_up; ++i)
    if (!it8_bridge_apply(&p.up[i])) {
      puts("bridge window failed");
      return 2;
    }
  if (p.asm108x)
    puts("ASM1083/1085 above the IT8888: GUS decode windows written as slow decode");
  it8_pci_write(p.it8888.bus, p.it8888.dev, p.it8888.fn, 0x5C, 4, it8_path_cfg(&p, 0x5C, GUS_CFG5C));
  it8_pci_write(p.it8888.bus, p.it8888.dev, p.it8888.fn, 0x60, 4, it8_path_cfg(&p, 0x60, GUS_CFG60));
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

static int p_dmar(void *c, uint32_t off, uint8_t *data, uint32_t n) {
  dos_plat *p = (dos_plat *)c;
  _fmemcpy(data, p->buf + (unsigned)off, (size_t)n);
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
  pl->dma_read = p_dmar;
}

int it8_clock_check(u32 *us) {
  u32 b0, t0, t1;
  int i, back = 0;
  pit_mode2();
  b0 = *BIOS_TICKS;
  while (*BIOS_TICKS == b0) {
  }
  t0 = p_ticks(0);
  for (i = 0; i < 4; ++i) {
    u32 t, prev = p_ticks(0);
    b0 = *BIOS_TICKS;
    while (*BIOS_TICKS == b0) {
      t = p_ticks(0);
      if (t < prev)
        back = 1;
      prev = t;
    }
  }
  t1 = p_ticks(0);
  pit_restore();
  if (back)
    puts("clock went backwards");
  *us = t1 - t0;
  return !back && t1 - t0 > 200000ul && t1 - t0 < 240000ul ? 0 : 1;
}

int it8_cmd_clock(void) {
  u32 us;
  int rc = it8_clock_check(&us);
  printf("4 BIOS ticks = %lu us (expect about 219700)\n", us);
  return rc;
}

/* ---- GUS through the backend ---- */

static isa8888_svc S;
static isa8888_backend B;

/* ---- the service for the other commands ---- */

static dos_plat dp;
static int pit_on;

int it8_buf_alloc(void) { return dp.seg || buf_alloc(&dp); }

int it8_svc_begin(const dos_path *p, const isa8888_svc_opts *o, isa8888_svc **s, isa8888_backend **b) {
  isa8888_platform pl;
  int rc;
  dp.d = p->it8888;
  plat_fill(&pl, &dp);
  pit_mode2();
  pit_on = 1;
  memset(&B, 0, sizeof B);
  rc = isa8888_svc_open(&S, &pl, o);
  if (rc != ISA8888_SVC_OK)
    return rc;
  isa8888_svc_backend(&S, &B);
  *s = &S;
  *b = &B;
  return 0;
}

void it8_svc_end(void) {
  if (B.ctx)
    isa8888_svc_close(&S);
  memset(&B, 0, sizeof B);
  if (pit_on)
    pit_restore();
  pit_on = 0;
  if (dp.seg)
    _dos_freemem(dp.seg);
  memset(&dp, 0, sizeof dp);
}

/* GF1 access and the upload sequence: core cards/isa8888_gf1.c */
static int dram_w(u32 a, u8 v) { return isa8888_gf1_poke(&B, GUS_BASE, a, v); }
static int dram_r(u32 a, u8 *v) { return isa8888_gf1_peek(&B, GUS_BASE, a, v); }

/* between 41h reads: run the watchdog; 1/2 = it finished the channel */
static int up_poll(void *unused) {
  (void)unused;
  isa8888_svc_poll(&S);
  if (S.armed)
    return 0;
  return S.fin_cmdstat == ISA8888_CFG_NO_ANSWER ? 2 : 1;
}

static u8 pattern(u32 i) { return (u8)((i * 7u + (i >> 8) * 13u + 0x35u) & 0xFFu); }

int it8_cmd_gusup(int argc, char **argv) {
  dos_path path;
  isa8888_svc_opts o;
  isa8888_svc *sp;
  isa8888_backend *bp;
  u32 bytes = (argc > 2) ? strtoul(argv[2], NULL, 0) : 8192ul;
  u32 dram = (argc > 3) ? strtoul(argv[3], NULL, 0) : 0x100ul;
  u32 i, bad = 0;
  isa8888_gf1_upload up;
  int rc;
  u8 v, v2;
  uint32_t retries = 0, cfg54 = 0, cmdstat = 0;
  static u8 chunk[512];

  if (bytes == 0 || bytes > DMA_BUF_SIZE || (dram & 0xFu) || dram + bytes > 0x100000ul) {
    printf("gusup [bytes 1..%lu] [dram_addr, 16-byte aligned]\n", DMA_BUF_SIZE);
    return 1;
  }
  if (!it8_path_find(&path))
    return 2;
  if (!path_ok(&path, 1)) {
    puts("not set up for the GUS: run it8dos gussetup first (once per boot). Nothing armed.");
    return 3;
  }
  if (!it8_buf_alloc()) {
    puts("no 64 KiB of conventional memory for the DMA buffer");
    return 2;
  }
  memset(&o, 0, sizeof o); /* no init (gussetup did it), no guard port (GUS) */
  rc = it8_svc_begin(&path, &o, &sp, &bp);
  if (rc != ISA8888_SVC_OK) {
    printf("service open failed (%d)\n", rc);
    goto out;
  }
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
  /* a card read after the last card write, before any config access (rule 6) */
  (void)B.port_read(B.ctx, (u16)(GUS_BASE + ISA8888_GF1_IRQSTAT), &v);
  B.sleep_ms(B.ctx, 2);

  /* arm + start, kick (42h = dram >> 4, 41h = 01h), stay off the bus for
   the expected time, poll 41h bit 6, finish at once (gus_run_transfer) */
  rc = isa8888_gf1_ddma_upload(&B, GUS_BASE, GUS_DMA_CH, dram, bytes, 0x01, DDMA_RATE,
                               TC_TIMEOUT_MS, up_poll, NULL, &up);
  if (rc == 1) {
    puts("DDMA arm failed: nothing kicked");
    rc = 5;
    goto out;
  }
  if (rc == 2) {
    puts("GF1 kick failed; finished the channel");
    rc = 5;
    goto out;
  }
  B.finish_info(B.ctx, &retries, &cfg54, &cmdstat);
  printf("%s %lu us after the kick (%lu polls, first at %lu ms), finished %lu us later\n",
         up.tc ? "TC" : "no TC", (u32)((up.tc ? up.tc_us : up.finish_us) - up.kick_us),
         (u32)up.polls, (u32)up.first_ms, up.tc ? (u32)(up.finish_us - up.tc_us) : 0ul);
  printf("finish: cfg04=%08lX retries=%lu cfg54=%08lX%s\n", (u32)cmdstat, (u32)retries,
         (u32)cfg54, up.gone ? "  IT8888 NOT ANSWERING" : "");
  if (up.gone) {
    puts("The IT8888 does not answer after the finish: no more card access. Power off before the next run.");
    rc = 6;
    goto out;
  }
  if (!up.tc) {
    printf("no terminal count%s: the upload did not finish\n", up.slow ? " (a 41h poll was slow)" : "");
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
    it8_svc_end();
    printf("service: %lu accesses, slowest %lu us (%s %04X), %lu at 20 ms or more, watchdog %lu\n",
           (u32)S.st.accesses, (u32)S.st.max_us,
           S.st.max_kind <= ISA8888_SVC_ACC_PORT_WRITE ? "port" : "cfg", S.st.max_where,
           (u32)S.st.slow, (u32)S.st.watchdog);
  }
  it8_svc_end();
  return rc;
}
