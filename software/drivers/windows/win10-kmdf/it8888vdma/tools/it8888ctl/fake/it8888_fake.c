/* Simulated IT8888 + PicoGUS SB for it8888ctl_fake (see it8888_fake.h). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stddef.h>
#include <windows.h>
#include "../public.h"
#include "isa8888_backend_sim.h"
#include "isa8888_crt.h"
#include "it8888_fake.h"
#include "../../../../../../../core/tests/pnp_card.h"
#include "../../../../../../../core/tests/scsi_card.h"
#include "../../../../../../../core/tests/ide_card.h"
#include "../../../../../../../core/tests/multi_card.h"
#include "../../../../../../../core/tests/pgus_card.h"
#undef DeviceIoControl

static isa8888_backend g_be;
static int g_open;
static double g_slow_ms = -1.0;
static LARGE_INTEGER g_qpf, g_t0;

static double fk_ms(void) {
  LARGE_INTEGER t;
  QueryPerformanceCounter(&t);
  return (double)(t.QuadPart - g_t0.QuadPart) * 1000.0 / (double)g_qpf.QuadPart;
}

static void fk_slow(void) {
  if (g_slow_ms >= 0.0 && fk_ms() >= g_slow_ms) {
    g_slow_ms = -1.0;
    Sleep(45);
  }
}

/* Windows pausing the program: the driver's own timing does not see it */
static double g_pause_ms = -1.0;
static void fk_pause(void) {
  if (g_pause_ms >= 0.0 && fk_ms() >= g_pause_ms) {
    g_pause_ms = -1.0;
    Sleep(45);
  }
}

HANDLE fake_open(void) {
  isa8888_sim_opts o;
  const char *e = isa8888_getenv("IT8888_FAKE_SLOW_MS");
  if (!g_open) {
    memset(&o, 0, sizeof(o));
    o.ppm = -932;
    o.ack_wait = isa8888_getenv("IT8888_FAKE_ACKWAIT") && *isa8888_getenv("IT8888_FAKE_ACKWAIT") == '1';
    if (isa8888_sim_open(&g_be, &o) != 0)
      return INVALID_HANDLE_VALUE;
    QueryPerformanceFrequency(&g_qpf);
    QueryPerformanceCounter(&g_t0);
    if (e && *e)
      g_slow_ms = atof(e);
    e = isa8888_getenv("IT8888_FAKE_PAUSE_MS");
    if (e && *e)
      g_pause_ms = atof(e);
    g_open = 1;
    fprintf(stderr, "it8888ctl_fake: SIMULATED IT8888 + PicoGUS SB (no driver, no hardware)%s%s\n",
            g_slow_ms >= 0.0 ? "; one slow card access injected" : "",
            o.ack_wait ? "; the card holds each block until its IRQ is acknowledged" : "");
  }
  return (HANDLE)(intptr_t)0x8888;
}

/* ---- Part E mirror (FIX_PLACEMENT_AUDIT.md): the driver's rule 6 watch and
   slow stop, so dry runs see the same counters, refusals and errors.  Per
   process (the real driver keeps them until it restarts).  Hooks for dry runs:
   ISA8888_FAKE_RULE6_MODE=0|1|2 (off, count, refuse), ISA8888_FAKE_SLOW_MODE=0|1
   (record, latch); IT8888_FAKE_SLOW_MS / IT8888_FAKE_WEDGED make the slow
   accesses. ---- */
static IT8888_SAFETY g_sf;
static int g_sf_init, g_latched, g_r6_pend, g_armed;
static uint16_t g_r6_wport;
static uint32_t g_channels = 0x0Eu;   /* 1, 2 (the simulated FDC, it8888ctl_core.c) and 3; IT8888_FAKE_CHANNELS=0x.. */
static double g_r6_gap_until;

static void sf_init(void) {
  if (g_sf_init) return;
  g_sf_init = 1;
  memset(&g_sf, 0, sizeof(g_sf));
  g_sf.Version = IT8888_SAFETY_VERSION;
  g_sf.Rule6Mode = IT8888_RULE6_COUNT;
  g_sf.Rule6GapUs = IT8888_RULE6_GAP_US_DEFAULT;
  g_sf.SlowMode = IT8888_SLOW_RECORD;
  g_sf.SlowUs = IT8888_SLOW_US_DEFAULT;
  if (isa8888_getenv("IT8888_FAKE_CHANNELS")) g_channels = (uint32_t)strtoul(isa8888_getenv("IT8888_FAKE_CHANNELS"), NULL, 0);
  if (isa8888_getenv("ISA8888_FAKE_RULE6_MODE")) g_sf.Rule6Mode = (uint32_t)atoi(isa8888_getenv("ISA8888_FAKE_RULE6_MODE"));
  if (isa8888_getenv("ISA8888_FAKE_SLOW_MODE")) g_sf.SlowMode = (uint32_t)atoi(isa8888_getenv("ISA8888_FAKE_SLOW_MODE"));
}
static int fk_host_only(DWORD code) {
  switch (code) {
  case IOCTL_IT8888_GET_FEATURES: case IOCTL_IT8888_GET_STATE: case IOCTL_IT8888_GET_SAFETY:
  case IOCTL_IT8888_SET_CHANNELS:
  case IOCTL_IT8888_SET_SAFETY: case IOCTL_IT8888_IRQ_STATUS: case IOCTL_IT8888_IRQ_ACK:
  case IOCTL_IT8888_WAIT_IRQ: case IOCTL_IT8888_TRACE_GET: case IOCTL_IT8888_TRACE_CLEAR:
  case IOCTL_IT8888_DMA_ALLOC: case IOCTL_IT8888_DMA_FREE: case IOCTL_IT8888_DMA_INFO:
  case IOCTL_IT8888_DMA_FILL: case IOCTL_IT8888_DMA_WRITE: case IOCTL_IT8888_DMA_DUMP:
  case IOCTL_IT8888_DMA_CHECK: case IOCTL_IT8888_8237_RESET: case IOCTL_IT8888_8237_OUT:
  case IOCTL_IT8888_8237_IN: case IOCTL_IT8888_8237_SNAPSHOT: case IOCTL_IT8888_8237_PREPARE:
    return 1;
  default:
    return 0;
  }
}
/* one timed access, as It8888AccEnd */
static void fk_acc(double t0, uint8_t kind, uint16_t where) {
  double d = (fk_ms() - t0) * 1000.0;
  uint32_t us = d < 0 ? 0u : (uint32_t)d;
  g_sf.Accesses++;
  if (us > g_sf.MaxUs) { g_sf.MaxUs = us; g_sf.MaxWhere = where; g_sf.MaxKind = kind; }
  if (us >= g_sf.SlowUs) {
    g_sf.SlowCount++; g_sf.SlowLastUs = us; g_sf.SlowLastWhere = where; g_sf.SlowLastKind = kind;
    if (g_sf.SlowMode == IT8888_SLOW_LATCH && !g_latched) { g_latched = 1; g_sf.LatchCount++; }
  }
}
static void fk_r6_note(uint16_t port, int write) {
  if (port >= 0x8380 && port <= 0x83FF) return;
  if (write) { g_r6_pend = 1; g_r6_wport = port; }
  else if (g_r6_pend) { g_r6_pend = 0; g_r6_gap_until = fk_ms() + g_sf.Rule6GapUs / 1000.0; }
}
/* as It8888Rule6Check: 0 = refuse */
static int fk_r6_check(DWORD code) {
  int no_read, short_gap;
  if (g_sf.Rule6Mode == IT8888_RULE6_OFF) return 1;
  if (code == IOCTL_IT8888_DDMA_FINISH || (code == IOCTL_IT8888_CFG_READ && g_armed)) {
    if (g_r6_pend) g_sf.Rule6FinishPending++;
    return 1;
  }
  if (code == IOCTL_IT8888_PORT_READ || code == IOCTL_IT8888_PORT_WRITE || code == IOCTL_IT8888_PORT_BATCH ||
      fk_host_only(code))
    return 1;
  g_sf.Rule6Checks++;
  no_read = g_r6_pend;
  short_gap = !no_read && g_r6_gap_until > 0.0 && fk_ms() < g_r6_gap_until;
  if (!no_read && !short_gap) return 1;
  if (no_read) g_sf.Rule6NoRead++; else g_sf.Rule6ShortGap++;
  g_sf.Rule6LastPort = g_r6_wport;
  g_sf.Rule6LastFunction = (uint16_t)((code >> 2) & 0xFFFu);
  fprintf(stderr, "it8888ctl_fake: driver rule 6: IOCTL function %03X %s after the card write to %04X%s\n",
          (unsigned)((code >> 2) & 0xFFFu), no_read ? "with no card read" : "less than the gap after the card read",
          (unsigned)g_r6_wport, g_sf.Rule6Mode == IT8888_RULE6_REFUSE ? ": REFUSED (1237)" : ": counted");
  if (g_sf.Rule6Mode == IT8888_RULE6_REFUSE) { g_sf.Rule6Refused++; return 0; }
  g_r6_pend = 0; g_r6_gap_until = 0.0;
  return 1;
}
/* the driver's settle read before a DDMA-window burst (the gate): 0 = stop */
static int fk_gate(void) {
  double t0 = fk_ms();
  if (isa8888_getenv("IT8888_FAKE_WEDGED") && *isa8888_getenv("IT8888_FAKE_WEDGED") == '1') Sleep(45);
  fk_acc(t0, IT8888_ACC_CFG_READ, 0);
  if ((fk_ms() - t0) * 1000.0 >= g_sf.SlowUs) {
    g_sf.GateStops++;
    if (g_sf.SlowMode == IT8888_SLOW_LATCH) {
      fprintf(stderr, "it8888ctl_fake: driver gate: the settle read was slow: stopped before the DDMA window (121)\n");
      return 0;
    }
  }
  return 1;
}

/* IT8888_FAKE_CFG=<file>: config registers that start at their power-on values
   and keep what is written, over processes too (the file); for `setup`. */
static uint32_t *fk_regs(void) {
  static uint32_t r[64];
  static int have;
  const char *fn = isa8888_getenv("IT8888_FAKE_CFG");
  if (!fn || !*fn) return NULL;
  if (!have) {
    FILE *f = isa8888_fopen(fn, "rb");
    have = 1;
    if (!f || fread(r, sizeof(r), 1, f) != 1) { memset(r, 0, sizeof(r)); r[0] = 0x88881283u; r[1] = 0x02000000u; r[0x58 >> 2] = 0xE4000220u; }
    if (f) fclose(f);
  }
  return r;
}
static void fk_cfg_write(uint16_t off, uint32_t v) {
  uint32_t *r = fk_regs();
  FILE *f;
  if (!r || off > 0xFC || (off & 3)) return;
  if (off >= 0x58 && off <= 0x6C) v &= 0xF700FFFFu;   /* read-only bits: a window has 128 ports at most */
  r[off >> 2] = v;
  f = isa8888_fopen(isa8888_getenv("IT8888_FAKE_CFG"), "wb");
  if (f) { fwrite(r, 256, 1, f); fclose(f); }
}
/* power lost (sleep): the file <IT8888_FAKE_CFG>.lost exists; a recovery deletes it */
static int fk_lost(int clear) {
  char fn[512];
  FILE *f;
  if (!isa8888_getenv("IT8888_FAKE_CFG")) return 0;
  snprintf(fn, sizeof(fn), "%s.lost", isa8888_getenv("IT8888_FAKE_CFG"));
  if (clear) return remove(fn);
  f = isa8888_fopen(fn, "rb");
  if (f) fclose(f);
  return f != NULL;
}
/* the driver keeps its channels while it runs: with IT8888_FAKE_CFG in <that file>.channels,
   so the next it8888ctl of the same "boot" finds them */
static uint32_t fk_channels(const uint32_t *set) {
  char fn[512];
  FILE *f;
  if (set) g_channels = *set;
  if (!isa8888_getenv("IT8888_FAKE_CFG")) return g_channels;
  snprintf(fn, sizeof(fn), "%s.channels", isa8888_getenv("IT8888_FAKE_CFG"));
  f = isa8888_fopen(fn, set ? "wb" : "rb");
  if (f) {
    if (set) fwrite(&g_channels, sizeof(g_channels), 1, f);
    else if (fread(&g_channels, sizeof(g_channels), 1, f) != 1) g_channels = 0x0Eu;
    fclose(f);
  }
  return g_channels;
}
/* IT8888_FAKE_PGUS=<file>: a PicoGUS control port (1D0h-1D2h) and what of the card shows
   which firmware runs.  The file: "<running mode> <live mode> <saved mode>", 1 = GUS, 5 = SB.
   Another firmware starts at power-on (the test writes the file) and at the ISA reset of a
   recovery (not with IT8888_FAKE_PGUS_STAYS). */
static int g_pg[3], g_pg_reg = -1, g_pg_knock, g_pg_n;
static int fk_pgus(int save) {
  const char *fn = isa8888_getenv("IT8888_FAKE_PGUS");
  static int have;
  FILE *f;
  if (!fn || !*fn) return 0;
  if (!save && have) return 1;
  if ((f = isa8888_fopen(fn, save ? "w" : "r")) == NULL) return 0;
  if (save) fprintf(f, "%d %d %d\n", g_pg[0], g_pg[1], g_pg[2]);
  else if (isa8888_fscanf(f, "%d %d %d", &g_pg[0], &g_pg[1], &g_pg[2]) != 3) { fclose(f); return 0; }
  fclose(f);
  have = 1;
  return 1;
}
/* is `port` inside a window the setup opened?  Only then does the card see it */
static int fk_open(uint16_t port) {
  uint32_t *r = fk_regs(), v;
  int i;
  if (!r) return 1;
  for (i = 0x58 >> 2; i <= 0x6C >> 2; ++i) {
    v = r[i];
    if ((v & 0x80000000u) && port >= (v & 0xFFFFu) && port < (v & 0xFFFFu) + (1u << ((v >> 24) & 7u))) return 1;
  }
  return 0;
}
static const char *const g_pg_name[8] = {"picogus", "picogus-gus", "picogus-adlib-dbopl3", "picogus-mpu401", "picogus-psg", "picogus-sb-dbopl3", "picogus-usb", "picogus-ne2k"};
/* its other parts (pgus_card.h).  IT8888_FAKE_PGUS_USB=<letters>: j a gamepad (J: it moves), m a mouse, d a stick with a
   disc image; faults: x no MIDI answers, b the disc reads differently every time. */
static pgus_card g_pc;
static uint8_t g_pc_lo;
static int fk_pc(uint16_t port, uint8_t *v, int write) {
  static const uint8_t has[8] = {0, 0x03, 0x33, 0x03, 0x2F, 0x53, 0x63, 0};
  const char *e = isa8888_getenv("IT8888_FAKE_PGUS_USB");
  uint64_t us = (uint64_t)(fk_ms() * 1000.0);
  if (!fk_pgus(0) || !fk_open(port)) return 0;
  if (!g_pc.has) {
    g_pc.mpu = 0x330; g_pc.tandy = 0x2C0; g_pc.cms = 0x220; g_pc.opl = 0x388; g_pc.cd = 0x250;
    if (e) { g_pc.pad = (uint8_t)(strchr(e, 'J') ? 2 : strchr(e, 'j') != NULL); g_pc.stick = strchr(e, 'm') != NULL; g_pc.disc = strchr(e, 'd') != NULL; g_pc.mpu_dead = strchr(e, 'x') != NULL; g_pc.cd_bad = strchr(e, 'b') != NULL; }
  }
  g_pc.has = has[g_pg[0] & 7];
  if (write == 2) return 0;                /* only the start values */
  return write ? pc_wr(&g_pc, port & 0x3FFu, *v, us) : pc_rd(&g_pc, port & 0x3FFu, v, us);
}
static uint16_t *fk_pc_set(void) {
  switch (g_pg_reg) {
  case 0x05: return &g_pc.opl;
  case 0x07: return &g_pc.mpu;
  case 0x08: return &g_pc.tandy;
  case 0x09: return &g_pc.cms;
  case 0x40: return &g_pc.mouse;
  case 0x60: return &g_pc.cd;
  default: return NULL;
  }
}
static int fk_pgus_read(uint16_t port, uint8_t *v) {
  static char fw[48];
  uint16_t p = port & 0x3FFu;
  if (!fk_pgus(0)) return 0;
  if (!fk_open(port)) { *v = 0xFF; return 1; }
  if (g_pg[0] != 5 && p >= 0x220 && p <= 0x22F && isa8888_getenv("IT8888_FAKE_SB16") && *isa8888_getenv("IT8888_FAKE_SB16")) return 0;   /* a CT2230 next to it */
  if (g_pg[0] != 5 && p >= 0x220 && p <= 0x22F) { *v = 0xFF; return 1; }   /* no DSP in the GUS firmware */
  if (g_pg[0] == 1 && p == 0x246) { *v = 0; return 1; }
  if (p != 0x1D1 && p != 0x1D2) return 0;
  *v = 0xFF;
  snprintf(fw, sizeof(fw), "%s v4.1.1", g_pg_name[g_pg[0] & 7]);
  { uint8_t z; (void)fk_pc(0x8330, &z, 2); }
  if (fk_pc_set()) { *v = (uint8_t)(p == 0x1D1 ? *fk_pc_set() : *fk_pc_set() >> 8); return 1; }
  if (p == 0x1D1) { if (g_pg_reg == 6) *v = 0x20; return 1; }
  switch (g_pg_reg) {
  case 0x01: *v = 4; break;
  case 0x02: *v = (uint8_t)(g_pg_n <= (int)strlen(fw) ? fw[g_pg_n++] : 0); break;
  case 0x03: *v = (uint8_t)g_pg[1]; break;
  case 0x06: *v = 2; break;
  case 0x0F: *v = g_pc.joy; break;
  case 0x64: *v = g_pc.disc; break;
  case 0x65: { static const char nm[] = "TEST.ISO"; *v = (uint8_t)(g_pg_n <= 8 ? nm[g_pg_n++] : 0); break; }
  case 0x31: *v = 6; break;
  case 0x32: *v = 5; break;
  case 0x33: *v = 1; break;
  default: break;
  }
  return 1;
}
static int fk_pgus_write(uint16_t port, uint8_t v) {
  uint16_t p = port & 0x3FFu;
  if ((p != 0x1D0 && p != 0x1D1 && p != 0x1D2) || !fk_pgus(0)) return 0;
  if (!fk_open(port)) return 1;
  if (p == 0x1D0) {
    if (v == 0xCC) g_pg_knock = 1;
    else if (g_pg_knock) { g_pg_knock = 0; g_pg_reg = v; g_pg_n = 0; }
    return 1;
  }
  if (p == 0x1D1) { g_pc_lo = v; return 1; }
  if (fk_pc_set()) *fk_pc_set() = (uint16_t)(g_pc_lo | v << 8);
  if (g_pg_reg == 0x0F) g_pc.joy = v;
  if (g_pg_reg == 0x03) { g_pg[1] = v; (void)fk_pgus(1); }
  if (g_pg_reg == 0xE1 && v == 0xFF) { g_pg[2] = g_pg[1]; (void)fk_pgus(1); }
  return 1;
}
/* IT8888_FAKE_SB16=<file>: the Sound Blaster is a CT2230, DSP 4.13, whose IRQ and DMA
   registers (mixer 80h, 81h; "<80h> <81h>" in hex) keep what is written.
   IT8888_FAKE_SB16_RO=1: they do not. */
static int g_sb_ver;
static int fk_sb16_regs(unsigned *r, int save) {
  const char *fn = isa8888_getenv("IT8888_FAKE_SB16");
  FILE *f;
  int ok;
  if (!fn || !*fn || (f = isa8888_fopen(fn, save ? "w" : "r")) == NULL) return 0;
  ok = save ? fprintf(f, "%X %X\n", r[0], r[1]) > 0 : isa8888_fscanf(f, "%x %x", &r[0], &r[1]) == 2;
  fclose(f);
  return ok;
}
static int fk_sb16_read(uint16_t port, uint8_t *v) {
  unsigned r[2];
  uint16_t p = port & 0x3FFu;
  uint8_t i = 0;
  if ((p != 0x225 && p != 0x22A) || !fk_sb16_regs(r, 0) || !fk_open(port)) return 0;
  if (p == 0x22A) {
    g_be.port_read(g_be.ctx, port, v);
    if (g_sb_ver) *v = g_sb_ver-- == 2 ? 4 : 13;
    return 1;
  }
  g_be.port_read(g_be.ctx, (uint16_t)(port - 1u), &i);
  if (i != 0x80 && i != 0x81) return 0;
  *v = (uint8_t)(i == 0x80 ? r[0] | 0xF0u : r[1]);
  return 1;
}
static int fk_sb16_write(uint16_t port, uint8_t v) {
  unsigned r[2];
  uint16_t p = port & 0x3FFu;
  uint8_t i = 0;
  if ((p != 0x225 && p != 0x22C) || !fk_sb16_regs(r, 0) || !fk_open(port)) return 0;
  if (p == 0x22C) { g_sb_ver = v == 0xE1 ? 2 : 0; return 0; }
  g_be.port_read(g_be.ctx, (uint16_t)(port - 1u), &i);
  if (i != 0x80 && i != 0x81) return 0;
  r[i & 1] = v;
  if (!isa8888_getenv("IT8888_FAKE_SB16_RO")) (void)fk_sb16_regs(r, 1);
  return 1;
}
/* IT8888_FAKE_DMA16=words|bytes|dead|noisy|holds: channel 5 and the card's 16-bit DMA, with
   IT8888_FAKE_SB16.  words: the registers count words and the address is shifted, as on an AT;
   bytes: neither; dead: no transfer happens; noisy: DRQ5 is on while the card is idle;
   holds: the registers do not take what is written. */
static struct { int cmd, need, left, on, irq; uint8_t arg[3]; uint32_t addr, count, start; int dir, armed, masked; double done; uint8_t mem[65536]; } fk_d;
static const char *fk_d16(void) { const char *e = isa8888_getenv("IT8888_FAKE_DMA16"); return e && *e ? e : NULL; }
static void fk_d16_run(void) {
  uint32_t k, n;
  if (!fk_d.on || fk_ms() < fk_d.done) return;
  fk_d.on = 0;
  if (!strcmp(fk_d16(), "dead") || fk_d.masked) return;
  n = (fk_d.arg[1] | (uint32_t)fk_d.arg[2] << 8) + 1u;
  for (k = 0; k < n; ++k) {
    uint32_t p = !strcmp(fk_d16(), "bytes") ? fk_d.addr : (fk_d.addr & 0xFE0000u) + 2u * (fk_d.addr & 0xFFFFu);
    uint32_t o = p - 0x00A00000u;
    if (o + 1u < sizeof(fk_d.mem) && fk_d.dir) { fk_d.mem[o] = (uint8_t)(k * 3u); fk_d.mem[o + 1] = 0; }
    if (!k) fprintf(stderr, "it8888ctl_fake: channel 5: first word at buffer +%05X = %02X%02X\n", o, o + 1u < sizeof(fk_d.mem) ? fk_d.mem[o + 1] : 0xEE, o < sizeof(fk_d.mem) ? fk_d.mem[o] : 0xEE);
    fk_d.addr = (fk_d.addr & 0xFF0000u) | ((fk_d.addr + (!strcmp(fk_d16(), "bytes") ? 2u : 1u)) & 0xFFFFu);
    fk_d.count = (fk_d.count - (!strcmp(fk_d16(), "bytes") ? 2u : 1u)) & 0xFFFFu;
  }
  fk_d.irq = 1;
}
static int fk_d16_read(uint16_t port, uint8_t *v) {
  uint8_t i = 0;
  if (!fk_d16()) return 0;
  fk_d16_run();
  if (port == 0x822F) { fk_d.irq = 0; *v = 0xFF; return 1; }
  if (port != 0x8225) return 0;
  g_be.port_read(g_be.ctx, 0x8224, &i);
  if (i != 0x82) return 0;
  *v = fk_d.irq ? 2 : 0;
  return 1;
}
static int fk_d16_write(uint16_t port, uint8_t v) {
  if (!fk_d16()) return 0;
  if (port == 0x8226 && (v & 1)) { fk_d.on = fk_d.irq = fk_d.left = 0; return 0; }
  if (port != 0x822C) return 0;
  if (fk_d.left) {
    fk_d.arg[3 - fk_d.left] = v;
    if (--fk_d.left == 0) { fk_d.on = 1; fk_d.done = fk_ms() + 1000.0 * ((fk_d.arg[1] | fk_d.arg[2] << 8) + 1) / 11025.0; }
    return 1;
  }
  if (v == 0xB0 || v == 0xB8) { fk_d.left = 3; return 1; }
  return 0;
}
/* IT8888_FAKE_PNP=<file>: the Sound Blaster is a Plug and Play card (core tests/pnp_card.h) and
   answers only where it was switched on.  A file that is missing = the card after power-on. */
static int fk_pnp(pnp_bus *b, int save) {
  const char *fn = isa8888_getenv("IT8888_FAKE_PNP");
  FILE *f;
  int ok = 0;
  if (!fn || !*fn) return 0;
  if (save) {
    if ((f = isa8888_fopen(fn, "wb")) != NULL) { fwrite(b, sizeof(*b), 1, f); fclose(f); }
    return 1;
  }
  if ((f = isa8888_fopen(fn, "rb")) != NULL) { ok = fread(b, sizeof(*b), 1, f) == 1; fclose(f); }
  if (!ok) {
    memset(b, 0, sizeof(*b)); b->n = 1; pnp_vibra16(&b->c[0], 1);
    if (isa8888_getenv("IT8888_FAKE_IDE")) {        /* and an IDE part, as on a CT2940 */
      b->c[0].len -= 2;
      pnp_part(&b->c[0], "CTL2011", "PNP0600");
      pnp_irq(&b->c[0], 1u << 10 | 1u << 11 | 1u << 12 | 1u << 15); pnp_io(&b->c[0], 0x168, 0x1E8, 8, 8); pnp_io(&b->c[0], 0x36E, 0x3EE, 8, 2);
      pnp_end(&b->c[0]);
    }
    pnp_power_on(b);
  }
  return 1;
}
static pnp_bus g_pnp;
static int g_pnp_have;
/* 1 = the port is the card's and is done here */
static int fk_pnp_port(uint16_t port, uint8_t *v, int write) {
  uint16_t p = port & 0x3FFu;
  if (!g_pnp_have) g_pnp_have = fk_pnp(&g_pnp, 0) ? 1 : -1;
  if (g_pnp_have < 0) return 0;
  if (!fk_open(port)) { if (!write) *v = 0xFF; return 1; }
  if (write && ((port & 0xFFFu) == 0x279 || (port & 0xFFFu) == 0xA79)) {
    if ((port & 0xFFFu) == 0x279) pnp_address(&g_pnp, *v);
    else { pnp_data(&g_pnp, *v); (void)fk_pnp(&g_pnp, 1); }
    return 1;
  }
  if (!write && pnp_read(&g_pnp, p, v)) return 1;
  if (p < 0x220 || p > 0x22F || pnp_at(&g_pnp, 0, 0, 0, 16, port) >= 0) return 0;
  if (!write) *v = 0xFF;
  return 1;
}
/* IT8888_FAKE_IDE=<master><slave>: drives as ide_card.h numbers them ("10", "31"), on the Plug and Play
   card if there is one (IT8888_FAKE_PNP), else at 1F0h.  IT8888_FAKE_IDE_8BIT=1: an 8-bit slot. */
static int fk_ide(uint16_t port, uint32_t *v, int width, int write) {
  static ide_card c;
  static int on;
  const char *e = isa8888_getenv("IT8888_FAKE_IDE");
  int reg = -1;
  if (!e || strlen(e) != 2 || !fk_open(port)) return 0;
  if (!on) { on = 1; c.kind[0] = e[0] - '0'; c.kind[1] = e[1] - '0'; c.lines8 = isa8888_getenv("IT8888_FAKE_IDE_8BIT") != NULL; c.spin = 3; c.status = 0x50; }
  if (isa8888_getenv("IT8888_FAKE_PNP")) {
    if (g_pnp_have <= 0) return 0;
    if ((reg = pnp_at(&g_pnp, 0, 2, 0, 8, port)) < 0 && pnp_at(&g_pnp, 0, 2, 1, 1, port) == 0) reg = 8;
  } else if ((port & 0x3FFu) >= 0x1F0 && (port & 0x3FFu) <= 0x1F7) reg = (port & 0x3FF) - 0x1F0;
  else if ((port & 0x3FFu) == 0x3F6) reg = 8;
  if (reg < 0) return 0;
  if (width == 2 && reg == 0) { if (write) ide_wr16(&c, (uint16_t)*v); else *v = ide_rd16(&c); }
  else if (write) ide_wr(&c, reg, (uint8_t)*v);
  else *v = ide_rd(&c, reg);
  return 1;
}
/* IT8888_FAKE_PICOGFX=1: a PicoGFX's ID and version at 2A0h, next to the other cards */
static int fk_pgfx(uint16_t port, uint8_t *v) {
  const char *e = isa8888_getenv("IT8888_FAKE_PICOGFX");
  if (!e || *e != '1' || !fk_open(port) || (port & 0x3F0u) != 0x2A0u) return 0;
  *v = (port & 15u) == 0 ? 0xD2 : (port & 15u) == 5 ? 1 : 0xFF;
  return 1;
}
/* IT8888_FAKE_MULTI=<letters>: a multi-I/O card with 16550A ports at 3F8h and 2F8h, a parallel port at 378h and a
   game port; with j a joystick, f a serial clock 8 times too fast, l serial bytes that get lost, d a dead data line. */
static int fk_multi(uint16_t port, uint8_t *v, int write) {
  static multi_card c;
  static int on;
  const char *e = isa8888_getenv("IT8888_FAKE_MULTI");
  uint64_t us = (uint64_t)(fk_ms() * 1000.0);
  if (!e || !fk_open(port)) return 0;
  if (!on) {
    on = 1;
    c.u[0].base = 0x3F8; c.u[1].base = 0x2F8; c.u[0].kind = c.u[1].kind = 3; c.lpt = 0x378; c.game = 1;
    c.stick = strchr(e, 'j') ? 3 : 0; c.fast = strchr(e, 'f') ? 8 : 0; c.no_loop = strchr(e, 'l') != NULL; c.bidir = 1;
    if (strchr(e, 'd')) c.cut = 0x40;
  }
  return write ? mc_wr(&c, port & 0x3FFu, *v, us) : mc_rd(&c, port & 0x3FFu, v, us);
}
/* IT8888_FAKE_SCSI=<ISA port in hex>: a UDS-IS11 (core tests/scsi_card.h).  IT8888_FAKE_SCSI_SLEEPS=1:
   it wants its key at 779h first, and goes to the port the key names; IT8888_FAKE_SCSI_STUCK=1: it stays at its own.
   IT8888_FAKE_SCSI_NEXT=<letters>: 220h-23Fh and 320h-35Fh are empty but for g = a GUS that shows at 246h only, b = the Sound Blaster, m = MIDI at 330h.  IT8888_FAKE_SCSI_DRIVES=<bits>:
   the IDs with a drive, in hex; IT8888_FAKE_SCSI_SPIKES=<n>: BSY on at one look in n; IT8888_FAKE_SCSI_HELD, _JOINED and _CUT: lines, in hex.
   IT8888_FAKE_SCSI_DISK=blank: 100 MB that can be written; "used": not blank; "loses": forgets what is written.
   IT8888_FAKE_SCSI_BUF=none: its fast mode never works; <n>: one byte in n is wrong there.
   IT8888_FAKE_SCSI_WIDE=1: a DTC436: its buffer is 16 bits wide, and a fault takes it off the bus until its next key.
   IT8888_FAKE_SCSI_NOEND=1: the chip never says "end of DMA". */
static int fk_scsi_w(uint16_t port, uint32_t *v, int width, int write) {
  static scsi_card c;
  static int on;
  const char *e = isa8888_getenv("IT8888_FAKE_SCSI"), *x;
  unsigned base = e && *e ? (unsigned)strtoul(e, NULL, 16) : 0u, k = (port & 0x3FFu) - base;
  if (!base || !fk_open(port)) return 0;
  if (!on) {
    on = 1;
    c.asleep = isa8888_getenv("IT8888_FAKE_SCSI_SLEEPS") != NULL;
    c.blocks = 204800;
    if ((x = isa8888_getenv("IT8888_FAKE_SCSI_DISK")) != NULL) {
      c.disk = (uint8_t *)calloc(c.blocks, 512);
      if (c.disk && !strcmp(x, "used")) c.disk[5] = 1;
      c.lose = !strcmp(x, "loses");
    }
    if ((x = isa8888_getenv("IT8888_FAKE_SCSI_DRIVES")) != NULL) c.drives = (uint8_t)strtoul(x, NULL, 16);
    if (isa8888_getenv("IT8888_FAKE_SCSI_WIDE")) c.wide = c.early_irq = c.drops = 1;
    if (isa8888_getenv("IT8888_FAKE_SCSI_TORN")) c.torn = 1;
    if ((x = isa8888_getenv("IT8888_FAKE_SCSI_REFUSE")) != NULL) c.refuse = atoi(x);
    if (isa8888_getenv("IT8888_FAKE_SCSI_NOEND")) c.no_end = 1;
    if ((x = isa8888_getenv("IT8888_FAKE_SCSI_BUF")) != NULL) { c.no_buf = !strcmp(x, "none"); c.buf_bad = atoi(x); }
    if ((x = isa8888_getenv("IT8888_FAKE_SCSI_HELD")) != NULL) c.held = (uint32_t)strtoul(x, NULL, 16);
    if ((x = isa8888_getenv("IT8888_FAKE_SCSI_SPIKES")) != NULL) c.spikes = atoi(x);
    if ((x = isa8888_getenv("IT8888_FAKE_SCSI_CUT")) != NULL) c.cut = (uint32_t)strtoul(x, NULL, 16);
    if ((x = isa8888_getenv("IT8888_FAKE_SCSI_JOINED")) != NULL) c.joined = (uint32_t)strtoul(x, NULL, 16);
  }
  if (write) sc_key(&c, port & 0x7FFu, (uint8_t)*v);
  if (c.base && !isa8888_getenv("IT8888_FAKE_SCSI_STUCK")) k = (port & 0x7FFu) - c.base;   /* it has 11 address lines */
  if (k > 31 || c.asleep) {
    /* the other cards at the ports it can have */
    const unsigned a = port & 0x3FFu;
    x = isa8888_getenv("IT8888_FAKE_SCSI_NEXT");
    if (!x || write) return 0;
    if (a >> 1 == 0x330 >> 1 && strchr(x, 'm')) return 0;   /* the PicoGUS below has it */
    if (a == 0x246 && strchr(x, 'g')) { *v = 0; return 1; }
    if ((a >= 0x280 && a < 0x2A0) || (a >= 0x320 && a < 0x360) || (a >= 0x220 && a < 0x240 && !strchr(x, 'b'))) { *v = 0xFFFF; return 1; }
    return 0;
  }
  k &= 15;                                    /* the upper 16 ports are the same registers (seen at 330h, 2026-12-30) */
  if (!write) *v = width == 2 ? sc_read16(&c, (int)k) : sc_read(&c, (int)k);
  else if (width == 2) sc_write16(&c, (int)k, (uint16_t)*v);
  else sc_write(&c, (int)k, (uint8_t)*v);
  return 1;
}
/* IT8888_FAKE_MODEM=<ISA port in hex>: a serial port with a modem that answers AT commands.
   In voice mode it plays (AT+VTX, a 512-byte buffer that empties at 8000 bytes a second in every format) and
   records (AT+VRX, a 500 Hz tone; in 8 bits only 127 and -128, as the
   Jaton's CL-MD56xx does).  IT8888_FAKE_MODEM_NOVOICE=1: data modem only. */
static struct { int mode, voice, dle, over; double t0, level; unsigned long got, sent; } fk_v;   /* mode 1 = plays, 2 = records */
static int fk_wide;
static double fk_sec(void) { LARGE_INTEGER c, f; QueryPerformanceCounter(&c); QueryPerformanceFrequency(&f); return (double)c.QuadPart / (double)f.QuadPart; }
static void fk_play_run(void) {
  double now = fk_sec();
  fk_v.level -= (now - fk_v.t0) * 8000.0;
  if (fk_v.level < 0) fk_v.level = 0;
  fk_v.t0 = now;
}
/* ports no simulated card is left for: IDE at 1E8h, MIDI at 330h */
static int fk_empty(uint16_t port) {
  const unsigned a = port & 0x3FFu;
  return (a >= 0x1E8 && a < 0x1F0) || a == 0x3EE || a == 0x330 || a == 0x331;
}
static int fk_modem(uint16_t port, uint8_t *v, int write) {
  static uint8_t r[8], dll[2];
  static char out[200], cmd[32];
  static size_t at, n;
  const char *e = isa8888_getenv("IT8888_FAKE_MODEM");
  unsigned base = e && *e ? (unsigned)strtoul(e, NULL, 16) : 0u, k = (port & 0x3FFu) - base;
  if (!base || k > 7 || !fk_open(port)) return 0;
  if (write) {
    if (k < 2 && (r[3] & 0x80)) dll[k] = *v;
    else if (k == 0 && (r[4] & 0x10)) { out[0] = (char)*v; at = 0; n = 1; }
    else if (k == 0 && fk_v.mode == 1) {
      fk_play_run();
      if (fk_v.dle) {
        fk_v.dle = 0;
        if (*v == 3) { fprintf(stderr, "fake modem: played %lu bytes\n", fk_v.got); fk_v.mode = 0; at = 0; n = (size_t)snprintf(out, sizeof(out), "\r\nVCON\r\n"); return 1; }
        if (*v != 0x10) return 1;
      } else if (*v == 0x10) { fk_v.dle = 1; return 1; }
      ++fk_v.got; fk_v.level += 1;
      if (fk_v.level > 512) fprintf(stderr, "fake modem: BUFFER OVERFLOW\n");
    } else if (k == 0 && fk_v.mode == 2) {
      if (fk_v.dle && *v == 0x1B) { fk_v.mode = 0; at = 0; n = (size_t)snprintf(out, sizeof(out), "\x10\x03\r\nVCON\r\n"); }
      fk_v.dle = *v == 0x10;
    } else if (k == 0) {
      size_t l = strlen(cmd);
      if (*v == '\r') {
        const char *end = "OK";
        const char *no = isa8888_getenv("IT8888_FAKE_MODEM_NOVOICE");
        if (!strcmp(cmd, "AT+FCLASS=8")) { if (no) end = "ERROR"; else fk_v.voice = 1; }
        else if (!strcmp(cmd, "AT+FCLASS=0")) fk_v.voice = 0;
        else if (!strncmp(cmd, "AT+V", 4) && !fk_v.voice) end = "ERROR";
        else if (!strncmp(cmd, "AT+VSM=12", 9)) end = "ERROR";      /* only the numbers 0 and 1 for LIN1 and LIN2 */
        else if (!strncmp(cmd, "AT+VSM=", 7)) fk_wide = cmd[7] == '1';
        else if (!strncmp(cmd, "AT+VLS=", 7)) end = "VCON";
        else if (!strcmp(cmd, "AT+VTX") || !strcmp(cmd, "AT+VRX")) {
          double t = fk_sec();
          memset(&fk_v, 0, sizeof(fk_v));
          fk_v.voice = 1; fk_v.mode = cmd[4] == 'T' ? 1 : 2; fk_v.t0 = t;
          end = "CONNECT";
        }
        n = (size_t)snprintf(out, sizeof(out), "%s\r\r\n%s\r\n%s\r\n", cmd, !strcmp(cmd, "ATI3") ? "Simulated V.90" : "", end);
        at = 0; cmd[0] = 0;
      } else if (l + 1 < sizeof(cmd)) { cmd[l] = (char)*v; cmd[l + 1] = 0; }
    } else r[k] = *v;
    return 1;
  }
  if (k < 2 && (r[3] & 0x80)) *v = dll[k];
  else if (k == 0 && at < n) *v = (uint8_t)out[at++];
  else if (k == 0 && fk_v.mode == 2) {      /* 500 Hz, 16 samples a wave; 10h goes out twice */
    static const signed char wave[16] = {0, 16, 28, 37, 40, 37, 28, 16, 0, -15, -28, -37, -40, -37, -28, -15};
    if (fk_v.over) { *v = 0x10; fk_v.over = 0; }
    else { *v = !fk_wide ? (fk_v.sent & 8 ? 0x7F : 0x80) : fk_v.sent & 1 ? (uint8_t)wave[fk_v.sent / 2 % 16] : 0x55; if (*v == 0x10) fk_v.over = 1; ++fk_v.sent; }
  }
  else if (k == 0) *v = 0;
  else if (k == 2) *v = (uint8_t)(r[2] & 1 ? 0xC1 : 1);
  else if (k == 6) { *v = 0xB0; if (fk_v.mode == 1) { fk_play_run(); if (fk_v.level > 320) *v = 0xA0; } }
  else if (k == 5) *v = (uint8_t)(0x60 | (at < n || (fk_v.mode == 2 && (fk_v.over || (fk_sec() - fk_v.t0) * (fk_wide ? 16000.0 : 8000.0) > (double)fk_v.sent))));
  else *v = r[k];
  return 1;
}
static uint32_t fk_cfg(uint16_t off) {
  uint32_t *r = fk_regs();
  if (r) return r[(off >> 2) & 63];
  switch (off) {
  case 0x00: return 0x88881283u;
  case 0x04: return 0x02000007u;
  case 0x40: return 0x83918381u;
  case 0x44: return 0x83B183A1u;
  case 0x48: return 0x83D30000u;
  case 0x4C: return 0x83F383E3u;
  case 0x50: return 0x01FFF023u;
  case 0x54: return 0x8C003F3Fu;
  case 0x58: return 0xE4000220u;
  case 0x5C: return 0xE3008340u;
  case 0x60: return 0xE4008220u;
  default: return 0;
  }
}

BOOL fake_DeviceIoControl(HANDLE h, DWORD code, LPVOID in, DWORD inb, LPVOID out, DWORD outb,
                          LPDWORD ret, LPOVERLAPPED ov) {
  DWORD n = 0;
  (void)ov;
  if (h != (HANDLE)(intptr_t)0x8888 || !g_open) {
    SetLastError(ERROR_INVALID_HANDLE);
    return FALSE;
  }
  /* in and out are often the same buffer (METHOD_BUFFERED): read the input
     first, then clear the output */
  uint8_t inb_copy[512];   /* IT8888_DMA_DUMP is over 256 bytes */
  if (in && inb && inb <= sizeof(inb_copy)) {
    memcpy(inb_copy, in, inb);
    in = inb_copy;
  }
  if (out && outb && (code != IOCTL_IT8888_DMA_WRITE))
    memset(out, 0, outb);
  sf_init();
  if (g_latched && !fk_host_only(code)) {
    g_sf.SlowRefused++;
    SetLastError(ERROR_SEM_TIMEOUT);   /* the driver's STATUS_IO_TIMEOUT */
    return FALSE;
  }
  if (!fk_r6_check(code)) {
    SetLastError(ERROR_RETRY);         /* the driver's STATUS_RETRY */
    return FALSE;
  }
  switch (code) {
  case IOCTL_IT8888_GET_SAFETY:
    if (outb >= sizeof(IT8888_SAFETY)) {
      IT8888_SAFETY *o = (IT8888_SAFETY *)out;
      *o = g_sf;
      if (isa8888_getenv("ISA8888_FAKE_TIMED_OUT")) { o->SlowCount = 1; o->SlowLastUs = 46000; }   /* an earlier access timed out */
      o->Flags = (g_latched ? IT8888_SAFETY_F_LATCHED : 0u) | (g_r6_pend ? IT8888_SAFETY_F_RULE6_PENDING : 0u);
      n = sizeof(*o);
    }
    break;
  case IOCTL_IT8888_SET_SAFETY:
    if (in && inb >= sizeof(IT8888_SAFETY) && outb >= sizeof(IT8888_SAFETY)) {
      IT8888_SAFETY q = *(IT8888_SAFETY *)in, *o = (IT8888_SAFETY *)out;
      uint32_t f = q.Flags;
      if (q.Version != IT8888_SAFETY_VERSION || (f & ~0x3Fu) ||
          ((f & IT8888_SAFETY_SET_RULE6_MODE) && q.Rule6Mode > IT8888_RULE6_REFUSE) ||
          ((f & IT8888_SAFETY_SET_RULE6_GAP) && q.Rule6GapUs > IT8888_RULE6_GAP_US_MAX) ||
          ((f & IT8888_SAFETY_SET_SLOW_MODE) && q.SlowMode > IT8888_SLOW_LATCH) ||
          ((f & IT8888_SAFETY_SET_SLOW_US) && (q.SlowUs < IT8888_SLOW_US_MIN || q.SlowUs > IT8888_SLOW_US_MAX))) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
      }
      if (f & IT8888_SAFETY_CLEAR_COUNTS) {
        size_t off = offsetof(IT8888_SAFETY, Rule6Checks);
        memset((uint8_t *)&g_sf + off, 0, sizeof(g_sf) - off);
      }
      if (f & IT8888_SAFETY_SET_RULE6_MODE) { g_sf.Rule6Mode = q.Rule6Mode; g_r6_pend = 0; g_r6_gap_until = 0.0; }
      if (f & IT8888_SAFETY_SET_RULE6_GAP) g_sf.Rule6GapUs = q.Rule6GapUs;
      if (f & IT8888_SAFETY_SET_SLOW_MODE) g_sf.SlowMode = q.SlowMode;
      if (f & IT8888_SAFETY_SET_SLOW_US) g_sf.SlowUs = q.SlowUs;
      if (f & IT8888_SAFETY_CLEAR_LATCH) g_latched = 0;
      *o = g_sf;
      o->Flags = (g_latched ? IT8888_SAFETY_F_LATCHED : 0u) | (g_r6_pend ? IT8888_SAFETY_F_RULE6_PENDING : 0u);
      n = sizeof(*o);
    }
    break;
  case IOCTL_IT8888_GET_FEATURES:
    /* 0x7F0: the 2026-12-14 driver safety bits (public.h IT8888_FEATURE_SINGLE_OWNER..NO_FREE_ARMED), mirrored only;
       0x1800: Part E (RULE6_WATCH, SLOW_LATCH), mirrored above */
    if (outb >= 4) { *(uint32_t *)out = 0x0Fu | 0x7F0u | 0x1800u; n = 4; }
    break;
  case IOCTL_IT8888_GET_STATE:   /* 2026-12-14: as the safety driver, idle and owned by the caller */
    if (outb >= sizeof(IT8888_STATE)) {
      IT8888_STATE *st = (IT8888_STATE *)out;
      st->Version = IT8888_STATE_VERSION;
      st->Features = 0x0Fu | 0x7F0u | 0x1800u;
      st->Flags = IT8888_STATE_OWNED | IT8888_STATE_CALLER_IS_OWNER;
      st->OwnerProcessId = (uint32_t)GetCurrentProcessId();
      st->ChannelAllowMask = fk_channels(NULL);
      /* test hooks: another owner, or an abandoned arm (dry runs only) */
      if (isa8888_getenv("ISA8888_FAKE_OTHER_OWNER")) {
        st->Flags = IT8888_STATE_OWNED;
        st->OwnerProcessId = (uint32_t)atoi(isa8888_getenv("ISA8888_FAKE_OTHER_OWNER"));
      }
      if (isa8888_getenv("ISA8888_FAKE_ABANDONED")) {
        st->Flags |= IT8888_STATE_ABANDONED;
        st->AbandonedChannel = 1; st->AbandonedFlags = 0x4005u; st->AbandonCount = 1;
        st->AbandonedProcessId = (uint32_t)atoi(isa8888_getenv("ISA8888_FAKE_ABANDONED"));
      }
      if (fk_lost(0)) st->Flags |= IT8888_STATE_POWER_LOST;
      st->Features |= IT8888_FEATURE_POWER_WATCH | IT8888_FEATURE_RECOVER;
      if (g_latched) st->Flags |= IT8888_STATE_SLOW_LATCHED;
      if (g_r6_pend) st->Flags |= IT8888_STATE_RULE6_PENDING;
      n = sizeof(IT8888_STATE);
    }
    break;
  case IOCTL_IT8888_SET_CHANNELS:
    if (in && inb >= sizeof(IT8888_CHANNELS) && outb >= sizeof(IT8888_CHANNELS)) {
      IT8888_CHANNELS c = *(IT8888_CHANNELS *)in;
      if (c.Mask & ~0xEFu) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
      c.OldMask = fk_channels(NULL); c.Reserved = 0;
      fk_channels(&c.Mask);
      *(IT8888_CHANNELS *)out = c;
      n = sizeof(c);
    }
    break;
  case IOCTL_IT8888_RECOVER:   /* IT8888_FAKE_RECOVER=<result>, default 0 = it worked */
    if (in && inb >= sizeof(IT8888_RECOVER) && outb >= sizeof(IT8888_RECOVER)) {
      IT8888_RECOVER *o = (IT8888_RECOVER *)out;
      int go = (((IT8888_RECOVER *)in)->Flags & IT8888_RECOVER_GO) != 0;
      memset(o, 0, sizeof(*o));
      o->Version = IT8888_RECOVER_VERSION;
      o->Result = isa8888_getenv("IT8888_FAKE_RECOVER") ? (uint32_t)atoi(isa8888_getenv("IT8888_FAKE_RECOVER")) : 0u;
      o->BridgeId = 0x10801B21u;
      o->CardId = o->Result ? 0xFFFFFFFFu : 0x88881283u;
      if (go && o->Result != IT8888_RECOVER_UNSUPPORTED) {
        o->Step = o->Result ? 5u : 4u; o->Rounds = o->Result ? 3u : 1u; o->TimeMs = o->Result ? 20000u : 2200u;
        if (!o->Result) {
          uint16_t k;
          (void)fk_lost(1);
          if (fk_pgus(0) && !isa8888_getenv("IT8888_FAKE_PGUS_STAYS")) { g_pg[0] = g_pg[1] = g_pg[2]; (void)fk_pgus(1); }   /* the ISA reset restarts it */
          for (k = 4; k < 0x100; k += 4) if (fk_regs()) fk_cfg_write(k, k == 4 ? 0x02000000u : 0);
        } else g_latched = 1;
      }
      n = sizeof(*o);
    }
    break;
  case IOCTL_IT8888_GET_INFO:
    if (outb >= sizeof(IT8888_INFO)) {
      IT8888_INFO *i = (IT8888_INFO *)out;
      i->VendorId = 0x1283; i->DeviceId = 0x8888; i->Started = 1;
      i->PciCommandStatus = fk_cfg(0x04);
      i->Cfg40 = fk_cfg(0x40); i->Cfg44 = fk_cfg(0x44); i->Cfg48 = fk_cfg(0x48);
      i->Cfg4C = fk_cfg(0x4C); i->Cfg50 = fk_cfg(0x50); i->Cfg54 = fk_cfg(0x54);
      i->DdmaBase[5] = 0x83D0; i->DdmaBase[0] = 0x8380; i->DdmaBase[1] = 0x8390; i->DdmaBase[2] = 0x83A0; i->DdmaBase[3] = 0x83B0;
      i->DmaLogicalAddress = 0x00A00000u; i->DmaSize = 65536;
      n = sizeof(IT8888_INFO);
    }
    break;
  case IOCTL_IT8888_CFG_READ:
    if (in && inb >= sizeof(IT8888_CFG_ACCESS) && outb >= sizeof(IT8888_CFG_ACCESS)) {
      IT8888_CFG_ACCESS a = *(IT8888_CFG_ACCESS *)in;
      double t0 = fk_ms();
      a.Value = fk_cfg(a.Offset);
      if (isa8888_getenv("IT8888_FAKE_WEDGED") && *isa8888_getenv("IT8888_FAKE_WEDGED") == '1') {
        Sleep(45);                 /* a wedged bridge: every config read times out after ~45 ms, all ones */
        a.Value = 0xFFFFFFFFu;
      }
      fk_acc(t0, IT8888_ACC_CFG_READ, a.Offset);
      if (g_armed && a.Value != 0xFFFFFFFFu) { g_r6_pend = 0; g_r6_gap_until = 0.0; }  /* a gate read that answered */
      *(IT8888_CFG_ACCESS *)out = a;
      n = sizeof(a);
    }
    break;
  case IOCTL_IT8888_CFG_WRITE:
    if (in && inb >= sizeof(IT8888_CFG_ACCESS) && ((IT8888_CFG_ACCESS *)in)->Width == 4)
      fk_cfg_write(((IT8888_CFG_ACCESS *)in)->Offset, ((IT8888_CFG_ACCESS *)in)->Value);
    break;
  case IOCTL_IT8888_INIT_DEFAULT: {
    static const struct { uint16_t off; uint32_t v; } d[] = {{0x40, 0x83918381u}, {0x44, 0x83B183A1u}, {0x48, 0x83D30000u},
                                                             {0x4C, 0x83F383E3u}, {0x50, 0x01FFF023u}, {0x54, 0x8C003F3Fu}};
    int k;
    for (k = 0; k < 6; ++k) fk_cfg_write(d[k].off, d[k].v);
    break;
  }
  case IOCTL_IT8888_DMA_INFO:
    if (outb >= sizeof(IT8888_DMA_INFO)) {
      IT8888_DMA_INFO *d = (IT8888_DMA_INFO *)out;
      d->BufferId = 1; d->Size = 65536; d->LogicalAddress = 0x00A00000u;
      n = sizeof(*d);
    }
    break;
  case IOCTL_IT8888_PORT_READ:
    if (in && inb >= sizeof(IT8888_PORT_ACCESS) && outb >= sizeof(IT8888_PORT_ACCESS)) {
      IT8888_PORT_ACCESS a = *(IT8888_PORT_ACCESS *)in;
      uint8_t v = 0;
      uint32_t w = 0;
      int ide = 0;
      double t0 = fk_ms();
      if (a.Port >= 0x8380 && a.Port <= 0x83FF) v = 0; /* the IT8888's DDMA registers */
      else { fk_slow(); ide = fk_ide(a.Port, &w, a.Width, 0) || fk_scsi_w(a.Port, &w, a.Width, 0); if (!ide && !fk_pgfx(a.Port, &v) && !fk_multi(a.Port, &v, 0) && !fk_modem(a.Port, &v, 0) && !fk_pnp_port(a.Port, &v, 0) && !fk_pc(a.Port, &v, 0) && !fk_pgus_read(a.Port, &v) && !fk_d16_read(a.Port, &v) && !fk_sb16_read(a.Port, &v)) { if (fk_empty(a.Port)) v = 0xFF; else g_be.port_read(g_be.ctx, a.Port, &v); } }
      fk_acc(t0, IT8888_ACC_PORT_READ, a.Port);
      fk_pause();
      fk_r6_note(a.Port, 0);
      a.Value = ide ? w : v;
      *(IT8888_PORT_ACCESS *)out = a;
      n = sizeof(a);
    }
    break;
  case IOCTL_IT8888_PORT_WRITE:
    if (in && inb >= sizeof(IT8888_PORT_ACCESS)) {
      IT8888_PORT_ACCESS a = *(IT8888_PORT_ACCESS *)in;
      double t0 = fk_ms();
      uint8_t v;
      if (!(a.Port >= 0x8380 && a.Port <= 0x83FF)) { v = (uint8_t)a.Value; fk_slow(); if (!fk_ide(a.Port, &a.Value, a.Width, 1) && !fk_multi(a.Port, &v, 1) && !fk_scsi_w(a.Port, &a.Value, a.Width, 1) && !fk_modem(a.Port, &v, 1) && !fk_pnp_port(a.Port, &v, 1) && !fk_pc(a.Port, &v, 1) && !fk_pgus_write(a.Port, (uint8_t)a.Value) && !fk_d16_write(a.Port, (uint8_t)a.Value) && !fk_sb16_write(a.Port, (uint8_t)a.Value)) g_be.port_write(g_be.ctx, a.Port, (uint8_t)a.Value); }
      fk_acc(t0, IT8888_ACC_PORT_WRITE, a.Port);
      fk_pause();
      fk_r6_note(a.Port, 1);
    }
    break;
  case IOCTL_IT8888_DMA_WRITE:
    if (in && inb >= 8) {
      const IT8888_DMA_WRITE *w = (const IT8888_DMA_WRITE *)in;
      if (fk_d16() && w->Count <= IT8888_DMA_WRITE_MAX && w->Offset <= 65536u - w->Count) memcpy(fk_d.mem + w->Offset, w->Data, w->Count);
      if (w->Count > IT8888_DMA_WRITE_MAX || g_be.dma_write(g_be.ctx, w->Offset, w->Data, w->Count) != 0) {
        SetLastError(ERROR_INVALID_PARAMETER);
        return FALSE;
      }
    }
    break;
  case IOCTL_IT8888_DDMA_ARM:
    if (in && inb >= sizeof(IT8888_DDMA_REQUEST)) {
      const IT8888_DDMA_REQUEST *q = (const IT8888_DDMA_REQUEST *)in;
      if (!fk_gate()) { SetLastError(ERROR_SEM_TIMEOUT); return FALSE; }
      if (fk_d16() && q->Channel == 5) {
        fk_d.addr = 0x00A00000u + q->BufferOffset; fk_d.count = q->Count - 1u;
        fk_d.dir = q->Direction == IT8888_DIR_ISA_TO_RAM; fk_d.armed = fk_d.masked = 1; g_armed = 1;
        break;
      }
      int rc = (q->Flags & IT8888_DDMA_FLAG_AUTOINIT) ? g_be.ddma_arm_ring(g_be.ctx, q->Channel, q->Count)
                                                      : g_be.ddma_arm_start(g_be.ctx, q->Channel, q->Count, 0);
      if (rc) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
      g_armed = 1;
    }
    break;
  case IOCTL_IT8888_DDMA_START:
    if (fk_d.armed && !(fk_channels(NULL) & 0x20u)) { SetLastError(ERROR_ACCESS_DENIED); return FALSE; }
    fk_d.masked = 0;
    n = outb;
    break;
  case IOCTL_IT8888_DDMA_CLEAR:
    fk_d.armed = 0; fk_d.masked = 1; g_armed = 0;
    break;
  case IOCTL_IT8888_DDMA_R8:
    if (in && inb >= sizeof(IT8888_DDMA_REG8) && outb >= sizeof(IT8888_DDMA_REG8)) {
      IT8888_DDMA_REG8 q = *(IT8888_DDMA_REG8 *)in;
      uint32_t r = q.Offset < 4 ? fk_d.addr >> (8 * q.Offset) : q.Offset < 6 ? fk_d.count >> (8 * (q.Offset - 4)) : 0;
      if (g_armed) { SetLastError(ERROR_BUSY); return FALSE; }
      q.Value = q.Channel != 5 || !fk_d16() ? 0 : q.Offset == 8 ? (!strcmp(fk_d16(), "noisy") ? 0x20 : 0) : !strcmp(fk_d16(), "holds") ? 0 : (uint8_t)r;
      *(IT8888_DDMA_REG8 *)out = q;
      n = sizeof(q);
    }
    break;
  case IOCTL_IT8888_DMA_DUMP:
    if (in && inb >= sizeof(IT8888_DMA_DUMP) && outb >= sizeof(IT8888_DMA_DUMP)) {
      IT8888_DMA_DUMP d = *(IT8888_DMA_DUMP *)in;
      if (d.Count > IT8888_DMA_DUMP_MAX || d.Offset > 65536u - d.Count) { SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
      memcpy(d.Data, fk_d.mem + d.Offset, d.Count);
      *(IT8888_DMA_DUMP *)out = d;
      n = sizeof(d);
    }
    break;
  case IOCTL_IT8888_DDMA_FINISH: {
    int gone = 0;
    isa8888_sim_stats st0, st1;
    if (!fk_gate()) { SetLastError(ERROR_SEM_TIMEOUT); return FALSE; }   /* channel left as it is */
    g_armed = 0;
    if (fk_d.armed) { fk_d16_run(); fk_d.armed = 0; fk_d.masked = 1; }
    if (fk_cfg(0x04) != 0xFFFFFFFFu) { g_r6_pend = 0; g_r6_gap_until = 0.0; }
    isa8888_sim_get_stats(&g_be, &st0);
    g_be.ddma_finish(g_be.ctx, &gone);
    isa8888_sim_get_stats(&g_be, &st1);
    fprintf(stderr, "it8888ctl_fake: DDMA_FINISH: %s\n", st1.finish_asking != st0.finish_asking
            ? "the card was STILL ASKING (playing, or a request raised by D0h/reset not yet served): a stranded DREQ on the real card"
            : "the card was not asking (any request left by D0h/reset was served by the live channel first)");
    if (out && outb >= sizeof(IT8888_DDMA_FINISH_RESULT)) {
      IT8888_DDMA_FINISH_RESULT *f = (IT8888_DDMA_FINISH_RESULT *)out;
      f->WasArmed = 1; f->Channel = 1; f->Base = 0x8390; f->CfgCmdStatus = fk_cfg(0x04);
      n = sizeof(*f);
    }
    break;
  }
  default: /* every other call: succeeds, zeroed output */
    n = outb;
    break;
  }
  if (ret)
    *ret = n;
  return TRUE;
}
