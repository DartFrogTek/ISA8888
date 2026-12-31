/*
 * it8dos commands for every card on the ISA8888, as on Windows:
 *
 *   setup          one setup per boot: IT8888 init, the port block on the
 *                  bridges, every card type's port window, link power saving
 *                  off (it8888ctl setup)
 *   cards          setup, then the list of cards that answer
 *   test [options] setup, cards, then a test of each card that answers, with
 *                  the names and the order of software/testbed/regress.ps1:
 *                  floppy READ ID and whole disk, PicoGUS DMA uploads, NE2000
 *                  address and buffer RAM, all of them at once, then the
 *                  counters
 *   mode <name>    switch a PicoGUS to another mode while the PC runs: saves the
 *                  mode in it, resets the slot and the ISA bus, which starts it
 *                  again, and does the setup again (picogus_mode.ps1)
 *
 * The order of the setup, the card list, the floppy, the PicoGUS and the
 * NE2000 are core code, shared with Windows and compiled into this file.
 *
 * Every line also goes to a log file that is written to the disk at once: if
 * the PC freezes, its last line is the step that did it.  One access of 20 ms
 * or more stops all card access: behind an ASM1083 the next one freezes the PC.
 */
#include "dos_svc.h"

#include "../../../core/hw/setup.c"
#include "../../../core/hw/recover.c"
#include "../../../core/fdc/fdc.c"
#include "../../../core/cards/isa8888_mem.c"
#include "../../../core/cards/isa8888_find.c"
#include "../../../core/cards/isa8888_gf1.h"
#include "../../../core/cards/isa8888_pnp.c"
#include "../../../core/cards/isa8888_ortec.c"
#include "../../../core/cards/isa8888_floppy.c"
#include "../../../core/cards/isa8888_fdcgus.c"
#include "../../../core/cards/isa8888_ne2k.c"
#define ISA8888_SCSI_SMALL
#include "../../../core/cards/isa8888_scsi.c"

#include <conio.h>
#include <i86.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CARDS_CHANNELS 0x06u  /* until the cards are known: 1 = PicoGUS, 2 = floppy */

/* ---- screen and log ---- */

static FILE *lf;

static void log_line(const char *m) {
  if (!lf)
    return;
  fputs(m, lf);
  fputc('\n', lf);
  fflush(lf);
  (void)_dos_commit(fileno(lf));
}

static void say(const char *fmt, ...) {
  char m[256];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(m, sizeof m, fmt, ap);
  va_end(ap);
  log_line(m);   /* first: a freeze keeps the screen, not what was not written yet */
  puts(m);
}

/* the log only: the step about to run */
static void note(const char *fmt, ...) {
  char m[256];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(m, sizeof m, fmt, ap);
  va_end(ap);
  log_line(m);
}
static void cb_note(void *c, const char *m) { (void)c; log_line(m); }
static void cb_say(void *c, const char *m) { (void)c; log_line(m); puts(m); }

/* Ctrl-C ends a test between two steps, never with a channel armed */
static volatile int broke;
static void on_break(int sig) {
  (void)sig;
  broke = 1;
  signal(SIGINT, on_break);
}
static int cb_stop(void *c) { (void)c; return broke; }

/* ---- results ---- */

#define MAX_RESULTS 16
static struct { const char *name, *status; char detail[96]; } res[MAX_RESULTS];
static int n_res, n_fail;

static void result(const char *name, const char *status, const char *fmt, ...) {
  va_list ap;
  if (n_res >= MAX_RESULTS)
    return;
  res[n_res].name = name;
  res[n_res].status = status;
  va_start(ap, fmt);
  vsnprintf(res[n_res].detail, sizeof res[n_res].detail, fmt, ap);
  va_end(ap);
  if (!strcmp(status, "FAIL"))
    n_fail++;
  say("[%s] %s: %s", status, name, res[n_res].detail);
  n_res++;
}

/* ---- SHA-256 (FIPS 180-4), to compare a disk with the one read on Windows ---- */

typedef struct sha { u32 h[8]; u8 b[64]; u32 len; } sha;

static u32 ror(u32 v, int n) { return (v >> n) | (v << (32 - n)); }

static void sha_block(sha *s) {
  static const u32 k[64] = {
    0x428a2f98ul,0x71374491ul,0xb5c0fbcful,0xe9b5dba5ul,0x3956c25bul,0x59f111f1ul,0x923f82a4ul,0xab1c5ed5ul,
    0xd807aa98ul,0x12835b01ul,0x243185beul,0x550c7dc3ul,0x72be5d74ul,0x80deb1feul,0x9bdc06a7ul,0xc19bf174ul,
    0xe49b69c1ul,0xefbe4786ul,0x0fc19dc6ul,0x240ca1ccul,0x2de92c6ful,0x4a7484aaul,0x5cb0a9dcul,0x76f988daul,
    0x983e5152ul,0xa831c66dul,0xb00327c8ul,0xbf597fc7ul,0xc6e00bf3ul,0xd5a79147ul,0x06ca6351ul,0x14292967ul,
    0x27b70a85ul,0x2e1b2138ul,0x4d2c6dfcul,0x53380d13ul,0x650a7354ul,0x766a0abbul,0x81c2c92eul,0x92722c85ul,
    0xa2bfe8a1ul,0xa81a664bul,0xc24b8b70ul,0xc76c51a3ul,0xd192e819ul,0xd6990624ul,0xf40e3585ul,0x106aa070ul,
    0x19a4c116ul,0x1e376c08ul,0x2748774cul,0x34b0bcb5ul,0x391c0cb3ul,0x4ed8aa4aul,0x5b9cca4ful,0x682e6ff3ul,
    0x748f82eeul,0x78a5636ful,0x84c87814ul,0x8cc70208ul,0x90befffaul,0xa4506cebul,0xbef9a3f7ul,0xc67178f2ul
  };
  u32 w[64], a[8], t1, t2;
  int i;
  for (i = 0; i < 16; ++i)
    w[i] = ((u32)s->b[4 * i] << 24) | ((u32)s->b[4 * i + 1] << 16) | ((u32)s->b[4 * i + 2] << 8) | s->b[4 * i + 3];
  for (; i < 64; ++i)
    w[i] = w[i - 16] + (ror(w[i - 15], 7) ^ ror(w[i - 15], 18) ^ (w[i - 15] >> 3)) + w[i - 7] +
           (ror(w[i - 2], 17) ^ ror(w[i - 2], 19) ^ (w[i - 2] >> 10));
  for (i = 0; i < 8; ++i) a[i] = s->h[i];
  for (i = 0; i < 64; ++i) {
    t1 = a[7] + (ror(a[4], 6) ^ ror(a[4], 11) ^ ror(a[4], 25)) + ((a[4] & a[5]) ^ (~a[4] & a[6])) + k[i] + w[i];
    t2 = (ror(a[0], 2) ^ ror(a[0], 13) ^ ror(a[0], 22)) + ((a[0] & a[1]) ^ (a[0] & a[2]) ^ (a[1] & a[2]));
    a[7] = a[6]; a[6] = a[5]; a[5] = a[4]; a[4] = a[3] + t1;
    a[3] = a[2]; a[2] = a[1]; a[1] = a[0]; a[0] = t1 + t2;
  }
  for (i = 0; i < 8; ++i) s->h[i] += a[i];
}

static void sha_start(sha *s) {
  static const u32 h0[8] = { 0x6a09e667ul,0xbb67ae85ul,0x3c6ef372ul,0xa54ff53aul,
                             0x510e527ful,0x9b05688cul,0x1f83d9abul,0x5be0cd19ul };
  memcpy(s->h, h0, sizeof h0);
  s->len = 0;
}

static void sha_add(sha *s, const u8 *d, unsigned n) {
  while (n--) {
    s->b[(unsigned)(s->len++ & 63u)] = *d++;
    if ((s->len & 63u) == 0)
      sha_block(s);
  }
}

static void sha_hex(sha *s, char out[65]) {
  u32 bits = s->len << 3;   /* a floppy: far below 2^32 bits */
  u8 v = 0x80;
  int i;
  sha_add(s, &v, 1);
  v = 0;
  while ((s->len & 63u) != 60u)
    sha_add(s, &v, 1);
  for (i = 24; i >= 0; i -= 8) {
    v = (u8)(bits >> i);
    sha_add(s, &v, 1);
  }
  for (i = 0; i < 8; ++i)
    sprintf(out + 8 * i, "%08lX", s->h[i]);
}

/* ---- the setup ---- */

typedef struct su {
  dos_path p;
  isa8888_svc_opts o;
} su;

static u32 crd(const IT8_PCI_DEV *d, u8 off) { return it8_pci_read(d->bus, d->dev, d->fn, off, 4); }

static int su_read(void *c, uint8_t off, uint32_t *v) { *v = crd(&((su *)c)->p.it8888, off); return 0; }
static int su_write(void *c, uint8_t off, uint32_t v) {
  su *s = (su *)c;
  it8_pci_write(s->p.it8888.bus, s->p.it8888.dev, s->p.it8888.fn, off, 4, it8_path_cfg(&s->p, off, v));
  return 0;
}
static int su_init(void *c) {
  static IT8_CONTEXT ctx;
  it8_zero_context(&ctx);
  ctx.pci = ((su *)c)->p.it8888;
  return it8_apply_default_init(&ctx) == IT8_OK ? 0 : 1;
}
static int su_bridges(void *c) {
  su *s = (su *)c;
  unsigned i;
  for (i = 0; i < s->p.n_up; ++i)
    if (!it8_bridge_apply(&s->p.up[i]) || !it8_bridge_ok(&s->p.up[i], 0, ""))
      return 1;
  return 0;
}
static int su_dma(void *c) { (void)c; return it8_buf_alloc() ? 0 : 1; }

/* Link Control bits 1:0 off on every PCIe port above a link to the card.  A
   16-bit write: Link Status next to it has write-1-to-clear bits. */
static int su_aspm(void *c) {
  su *s = (su *)c;
  unsigned i, n;
  int found = 0;
  for (i = 0; i < s->p.n_up; ++i) {
    const IT8_PCI_DEV *d = &s->p.up[i];
    u8 at = (u8)(crd(d, 0x34) & 0xFCu);
    u32 v, type;
    if (!(crd(d, 0x04) & 0x00100000ul))
      continue;   /* no capability list */
    for (n = 0; at >= 0x40u && n < 48u; ++n, at = (u8)((v >> 8) & 0xFCu)) {
      v = crd(d, at);
      if ((v & 0xFFu) != 0x10u)
        continue;
      type = (v >> 20) & 15u;
      if (type != ISA8888_PCIE_ROOT_PORT && type != ISA8888_PCIE_DOWNSTREAM)
        break;
      found = 1;
      v = crd(d, (u8)(at + 0x10u));
      if (v & 3u) {
        it8_pci_write(d->bus, d->dev, d->fn, (u8)(at + 0x10u), 2, v & 0xFFFCul);
        if (crd(d, (u8)(at + 0x10u)) & 3u)
          return 1;
      }
      break;
    }
  }
  return found ? 0 : 1;
}

static void su_say(void *c, int step, int r) {
  (void)c;
  if (r < 0)
    note("setup: %s", isa8888_setup_step_name(step));
  else if (step != ISA8888_STEP_CHECK && !(step == ISA8888_STEP_MEMORY && r == 2))
    say("  %-22s %s", isa8888_setup_step_name(step), r == 0 ? "done" : r == 1 ? "FAILED" : "not done");
}

/* Does anything else on the root bus own ports in the alias block?  Its config
   says so; the BIOS gives the IT8888 none, so it does not look for a clash. */
static int block_taken(const dos_path *p) {
  u32 lo = it8_alias, hi = (u32)it8_alias + 0xFFFul, v, b, l;
  u8 dev, fn, off;
  unsigned bar;
  int taken = 0;
  for (dev = 0; dev < 32u; ++dev) {
    for (fn = 0; fn < 8u; ++fn) {
      u8 hdr;
      IT8_PCI_DEV d;
      memset(&d, 0, sizeof d);
      d.dev = dev;
      d.fn = fn;
      v = crd(&d, 0x00);
      if (v == 0xFFFFFFFFul || v == 0) {
        if (fn == 0)
          break;
        continue;
      }
      hdr = (u8)(crd(&d, 0x0C) >> 16);
      if ((crd(&d, 0x04) & 1u) && !(p->n_up && p->up[0].dev == dev && p->up[0].fn == fn)) {
        if ((hdr & 0x7Fu) == 1u) {
          if (isa8888_path_io_window(crd(&d, 0x1C), crd(&d, 0x30), &b, &l) && b <= hi && l >= lo) {
            say("  00:%02X.%u passes ports %04lX-%04lX to another card", dev, fn, b, l);
            taken = 1;
          }
        } else if ((hdr & 0x7Fu) == 0) {
          for (bar = 0; bar < 6u; ++bar) {
            off = (u8)(0x10u + 4u * bar);
            v = crd(&d, off);
            b = v & 0xFFFCul;
            /* at most 256 ports, aligned: one that starts below the block ends below it */
            if ((v & 1u) && b >= lo && b <= hi) {
              say("  00:%02X.%u has ports at %04lX", dev, fn, b);
              taken = 1;
            }
          }
        }
      }
      if (fn == 0 && !(hdr & 0x80u))
        break;
    }
  }
  return taken;
}

/* Protected mode bit: EMM386 or a Windows DOS box.  An I/O access may then be
   trapped, and a segment address is not a bus address. */
extern unsigned read_msw(void);
#pragma aux read_msw = 0x0F 0x01 0xE0 value [ax];

static const char *const pgus_modes[7] = { "", "gus", "adlib", "midi", "psg", "sb", "usb" };

/* 0 = set up; 2 = not run, 4 = not run under EMM386 or JEMMEX, 6 = something is wrong with the card's PCI side */
/* *open: ISA8888_OPEN_.. bits*/
static int do_setup(su *s, int vga, int scsi, int disks, int *open) {
  isa8888_setup_ops op;
  isa8888_setup_report r;
  unsigned i;
  int rc;

  if (!it8_sim && (read_msw() & 1u)) {
    say("This DOS runs in protected mode (EMM386, JEMM386 or a Windows DOS box): boot without it.");
    return 4;
  }
  note("finding the IT8888");
  if (!it8_path_find(&s->p)) {
    log_line("IT8888 not found");
    return 2;
  }
  say("IT8888 at %02X:%02X.%u rev %02X, port block %04X", s->p.it8888.bus, s->p.it8888.dev, s->p.it8888.fn,
      s->p.it8888.revision, it8_alias);
  if (!s->p.n_up && s->p.it8888.bus != 0) {
    say("The bridges above it were not found.");
    return 2;
  }
  for (i = 0; i < s->p.n_up; ++i) {
    const IT8_PCI_DEV *d = &s->p.up[i];
    say("  below %02X:%02X.%u %04X:%04X%s", d->bus, d->dev, d->fn, d->vendor, d->device,
        i + 1u == s->p.n_up && s->p.asm108x ? " (ASM1083: slow decode)" : "");
  }

  memset(&op, 0, sizeof op);
  op.ctx = s;
  op.cfg_read = su_read;
  op.cfg_write = su_write;
  op.init = su_init;
  op.bridges = su_bridges;
  op.aspm = su_aspm;
  op.dma = su_dma;
  op.say = su_say;
  op.vga = vga;
  op.scsi = scsi;
  op.disks = disks;

  if (isa8888_setup_state(&op, it8_alias, &rc) == ISA8888_SETUP_NONE && block_taken(&s->p)) {
    say("Ports %04X-%04X are in use: pick another block, for example it8dos -a A000 ...", it8_alias,
        (unsigned)(it8_alias + 0xFFFu));
    return 2;
  }
  say("Card setup:");
  rc = isa8888_setup_run(&op, it8_alias, &r);
  if (rc == ISA8888_SETUP_ALREADY) {
    for (i = 0; i < s->p.n_up; ++i)
      if (!it8_bridge_ok(&s->p.up[i], 0, "")) {
        say("The IT8888 is set up, but a bridge above it is closed. Power off for 30 seconds.");
        return 6;
      }
    say("  this boot is set up already: nothing written");
  } else if (rc == ISA8888_SETUP_REFUSED) {
    if (r.state == ISA8888_SETUP_SILENT)
      say("The IT8888 does not answer. Nothing written. Power off for 30 seconds.");
    else
      say("This boot has another, partial setup (gussetup or init). Restart the PC, then run this first.");
    return 6;
  } else if (rc == ISA8888_SETUP_FAILED) {
    if (r.bad_reg)
      say("Window %02Xh: wrote %08lX, reads %08lX", r.bad_reg, r.wrote, r.read);
    say("The setup failed at: %s. Power off for 30 seconds.", isa8888_setup_step_name(r.step));
    return 6;
  }
  *open = r.open;
  if (!r.dma) {
    say("No 64 KB of conventional memory free for the DMA buffer.");
    return 2;
  }
  return 0;
}

/* The cards for a batch file: "set GUS=1" and so on.  0 = written. */
static int list_cards(const char *name, const isa8888_found *f) {
  FILE *q = fopen(name, "w");
  unsigned now = f->pgus ? isa8888_pgus_mode_now(f->pgus_fw, f->pgus_mode) : 0;
  if (!q)
    return 1;
  fprintf(q, "set FDC=%s\nset NE2K=%s\nset GUS=%s\n", f->fdc ? "1" : "", f->ne2k ? "1" : "", f->gus ? "1" : "");
  fprintf(q, "set PGUS=%s\n", f->pgus ? now < 7u && now ? pgus_modes[now] : "?" : "");
  /* a card of its own: a PicoGUS in that mode answers as one too */
  if (f->sb && now != 5u)
    fprintf(q, "set SB=%u\nset SBPNP=%s\n", f->sb_major, f->sb_pnp ? "1" : "");
  else
    fputs("set SB=\nset SBPNP=\n", q);
  return fclose(q) != 0;
}

static int found_n(const isa8888_found *f) { return (f->fdc != 0) + (f->gus != 0) + (f->ne2k != 0); }

static void print_pnp(const isa8888_pnp *p) {
  static const char *const why[] = {"off", "set now", "on", "left off: nothing free that it can use", "not switched on: wants card memory",
                                    "left off: it did not take the values"};
  char id[8], m[128];
  int i, k, j, n;
  for (i = 0; i < p->n_cards; ++i) {
    isa8888_pnp_id(p->card[i].id, id);
    say("Plug and Play card %s %s%s", id, p->card[i].name, p->card[i].sum_ok ? "" : " (its description has an error)");
    for (k = 0; k < p->n_parts; ++k) {
      const isa8888_pnp_part *t = &p->part[k];
      if (t->card != i) continue;
      m[0] = 0;
      for (j = n = 0; j < t->n_io; ++j)
        n += t->io[j] ? sprintf(m + n, "%s %Xh (%04X)", j ? "," : ": ports", t->io[j], t->base[j]) : sprintf(m + n, ", MIDI off");
      if (t->irq) n += sprintf(m + n, ", IRQ %u", t->irq);
      if (t->dma) sprintf(m + n, ", DMA %u", t->dma);
      isa8888_pnp_id(t->id, id);
      say("  %s %s%s", id, why[t->state % 6u], m);
    }
  }
}

static void print_found(const isa8888_found *f) {
  say("Cards that answer:");
  if (f->fdc) say("  floppy controller at 3F0h (3F4h reads %02X)", f->fdc_msr);
  if (f->pgus) {
    unsigned now = isa8888_pgus_mode_now(f->pgus_fw, f->pgus_mode);
    say("  PicoGUS, firmware %s, in %s mode", f->pgus_fw, isa8888_pgus_mode_name(now));
    if (now != f->pgus_mode) say("    %s mode is saved in it: from the next power-off on", isa8888_pgus_mode_name(f->pgus_mode));
  }
  if (f->gus) say("  Gravis Ultrasound at 240h%s", f->pgus ? "" : " (a PicoGUS in GUS mode, or a real one)");
  if (f->sb) say("  Sound Blaster at 220h, DSP %u.%02u", f->sb_major, f->sb_minor);
  if (f->sb && f->sb_cfg) say("    IRQ %u, DMA %u%s", f->sb_irq, f->sb_dma, f->sb_cfg == ISA8888_SB_CFG_SET ? ", set now" : f->sb_pnp ? " (Plug and Play)" :
                              f->sb_cfg == ISA8888_SB_CFG_FIXED ? ": not right for the bridge, and it did not take new ones" : "");
  if (f->ne2k) say("  NE2000 at 300h (reads %02X)", f->ne2k_cr);
  if (f->picomem) say("  PicoMEM at 2A0h");
  if (f->pgfx) say("  PicoGFX at 2A0h (version %u)", f->pgfx_ver);
  if (f->video)
    say("  video card: %s%s", f->video == ISA8888_VIDEO_VGA ? "VGA" : f->video == ISA8888_VIDEO_COLOR ? "CGA type" : "MDA or Hercules type",
        f->video_woken ? " (switched on now)" : "");
  if (!f->fdc && !f->pgus && !f->gus && !f->sb && !f->ne2k && !f->picomem && !f->pgfx && !f->video)
    say("  none");
}

/* ---- the tests ---- */

static isa8888_svc *S;
static isa8888_backend *B;
static const char *geom = "360k";
static const char *want_sha;       /* first digits of the known-good SHA-256 */
static FILE *img;
static sha sh;
static u32 sectors_bad;

static int dead(void) { return S->block; }

static void take_sector(void *c, uint32_t i, const uint8_t *d, int bad) {
  (void)c;
  sha_add(&sh, d, 512);
  if (bad)
    sectors_bad++;
  if (img && fwrite(d, 1, 512, img) != 512) {
    say("the image file could not be written (disk full?): going on without it");
    fclose(img);
    img = NULL;
  }
  if (i % 18u == 17u) {   /* a cylinder of a 360K disk */
    putchar('.');
    fflush(stdout);
  }
}

static int test_floppy(char hex[65]) {
  isa8888_floppy_opts o;
  isa8888_floppy_stats st;
  isa8888_floppy *f;
  static u8 sec[512];
  char err[96];
  u8 id[4];
  int h, k = 0, ok = 0;
  u32 i, n;

  hex[0] = 0;
  memset(&o, 0, sizeof o);
  o.base = isa8888_setup_port(it8_alias, 0x3F0);
  o.geometry = geom;
  o.log = cb_note;
  f = isa8888_floppy_create(B, &o, err, sizeof err);
  if (!f) {
    result("floppy READ ID", "FAIL", "%s", err);
    return 0;
  }
  say("Floppy: READ ID, then the whole disk");
  for (h = 0; h < 2 && !dead(); ++h) {
    k = isa8888_floppy_read_id(f, 0, h, id);
    note("READ ID head %d: %d, C%u H%u R%u N%u", h, k, id[0], id[1], id[2], id[3]);
    if (k == 0 && id[0] == 0 && id[1] == h && id[3] == 2)
      ok++;
  }
  if (ok != 2) {
    result("floppy READ ID", "FAIL", dead() ? "stopped" : "%d of 2 heads clean: is a %s disk in the drive?", ok, geom);
    isa8888_floppy_destroy(f);
    return 0;
  }
  result("floppy READ ID", "PASS", "both heads clean at %u kbps", isa8888_floppy_geometry(f)->data_rate_kbps);

  sha_start(&sh);
  sectors_bad = 0;
  n = isa8888_fdc_total_sectors(isa8888_floppy_geometry(f));
  for (i = 0; i < n && !broke; ++i) {
    if (!isa8888_floppy_cached(f, i))
      note("sector %lu", i);
    k = isa8888_floppy_read(f, i, sec);
    if (k == ISA8888_FLOPPY_STOPPED)
      break;
    if (k != ISA8888_FLOPPY_OK && k != ISA8888_FLOPPY_BAD_DATA)
      memset(sec, 0, sizeof sec);
    take_sector(NULL, i, sec, k != ISA8888_FLOPPY_OK);
  }
  putchar('\n');
  isa8888_floppy_get_stats(f, &st);
  isa8888_floppy_destroy(f);
  if (i < n) {
    result("floppy image", "FAIL", "%s at sector %lu of %lu", dead() ? "stopped" : "ended", i, n);
    return 0;
  }
  sha_hex(&sh, hex);
  say("  SHA-256 %s", hex);
  if (sectors_bad)
    result("floppy image", "FAIL", "%lu of %lu sectors bad", sectors_bad, n);
  else if (want_sha && strnicmp(hex, want_sha, strlen(want_sha)))
    result("floppy image", "FAIL", "%lu sectors, but not the disk with SHA-256 %s", n, want_sha);
  else
    result("floppy image", "PASS", "%lu sectors, %lu retries%s", n, st.sector_tries,
           want_sha ? ", same as known-good" : ", compare the SHA-256 with Windows");
  return !sectors_bad;
}

/* A GUS that answers at 240h: is it also the one at 340h, and is its memory there?  With
   nothing on DREQ1 an unmasked channel froze the PC, so no DMA before this.  A SCSI card
   that was used earlier in this boot can sit on 340h too: where its wake-up port is open it
   is switched off.  As isa8888_gf1_check(). */
static int gus_check(int opened, uint8_t seen[4]) {
  const u16 base = isa8888_setup_port(it8_alias, 0x240);
  int k = isa8888_gf1_check(B, base, seen);
  if (k > 0 && (opened & ISA8888_OPEN_SCSI)) {
    note("340h: %02X %02X, memory %02X %02X: a SCSI card there is told to go off", seen[0], seen[1], seen[2], seen[3]);
    if (isa8888_scsi_off(B, isa8888_setup_scsi_port(it8_alias), isa8888_setup_port(it8_alias, 0x379),
                         (u16)(base + ISA8888_GF1_IRQSTAT)))
      return -1;
    k = isa8888_gf1_check(B, base, seen);
    if (!k)
      say("    a SCSI card had its ports 340h: switched off, hd8888 wakes it again");
  }
  if (k > 0) {
    say(k == 2 ? "    but its ports 340h-347h do not answer: does a SCSI card have them?" : "    but its memory does not answer (%02X %02X, want 55 AA)",
        seen[2], seen[3]);
    say("    Power off at the wall for 30 seconds.");
  }
  return k;
}

/* one upload to DRAM 100h, every byte read back.  0 = good */
static int gus_one(u16 base, unsigned n, unsigned seq, u32 *kick_to_tc) {
  static u8 buf[512];
  isa8888_gf1_upload u;
  unsigned i, bad = 0;
  u8 v;
  int rc;
  for (i = 0; i < n; ++i) {
    buf[i & 511u] = (u8)(seq * 167u + i * 31u + (i >> 8));
    if ((i & 511u) == 511u || i + 1u == n)
      if (B->dma_write(B->ctx, i & ~511u, buf, (i & 511u) + 1u))
        return 1;
  }
  /* the last card access before the arm is a read (rule 6) */
  if (B->port_read(B->ctx, (u16)(base + ISA8888_GF1_IRQSTAT), &v))
    return 1;
  B->sleep_ms(B->ctx, 2);
  note("PicoGUS upload %u: %u bytes", seq, n);
  rc = isa8888_gf1_ddma_upload(B, base, 1, 0x100, n, 0x01, 120000ul, 3000, NULL, NULL, &u);
  if (rc || u.gone || u.slow || !u.tc) {
    say("PicoGUS upload %u: %s", seq, rc == 1 ? "arm refused" : rc ? "start refused" : u.gone ? "the IT8888 did not answer after the finish" :
        u.slow ? "a slow access" : "no terminal count");
    if (rc || u.gone || u.slow)
      B->stop_all(B->ctx);
    else
      (void)B->port_read(B->ctx, (u16)(base + ISA8888_GF1_IRQSTAT), &v);
    return 1;
  }
  *kick_to_tc = (u32)(u.tc_us - u.kick_us);
  for (i = 0; i < n; ++i) {
    if (isa8888_gf1_peek(B, base, 0x100ul + i, &v))
      return 1;
    if (v != (u8)(seq * 167u + i * 31u + (i >> 8)) && bad++ == 0)
      say("PicoGUS upload %u: byte %u reads %02X", seq, i, v);
  }
  return bad != 0;
}

static void test_gus(int opened) {
  u16 base = isa8888_setup_port(it8_alias, 0x240);
  u32 us = 0, total = 0;
  unsigned i;
  uint8_t seen[4];
  int k;
  say("PicoGUS: 11 DMA uploads, each read back");
  k = gus_check(opened, seen);
  if (k) {
    if (k < 0)
      result("PicoGUS DDMA upload", "FAIL", "stopped before the first upload");
    else
      result("PicoGUS DDMA upload", "FAIL", "%s, registers %02X %02X, memory %02X %02X, want 55 AA: nothing armed",
             k == 2 ? "340h does not answer" : "no memory", seen[0], seen[1], seen[2], seen[3]);
    return;
  }
  for (i = 0; i < 11u && !broke; ++i) {
    if (gus_one(base, i ? 512u : 8192u, i, &us)) {
      result("PicoGUS DDMA upload", "FAIL", "upload %u of 11", i + 1u);
      return;
    }
    total += us;
  }
  if (i < 11u) {
    result("PicoGUS DDMA upload", "FAIL", "ended after %u of 11", i);
    return;
  }
  result("PicoGUS DDMA upload", "PASS", "11 uploads, 13312 bytes, none wrong, %lu KB/s", 13312000ul / (total ? total : 1ul));
}

/* the NE2000's turn while a floppy track comes in */
static isa8888_ne2k ne;
static u16 ne_base;
static u32 ne_seq;
static int ne_turn(void *c, const isa8888_backend *io) {
  (void)c;
  return isa8888_ne2k_ram_turn(io, ne_base, &ne, ne_seq++);
}

static void test_together(const char *hex1, int with_ne2k) {
  const char *name = with_ne2k ? "all three cards at once" : "floppy and GUS at once";
  static isa8888_fdcgus_result r;
  isa8888_fdcgus_opts o;
  char err[96], hex[65];
  u32 up = 0, grp = 0, bad = 0, third = 0;
  int i, rc;
  memset(&o, 0, sizeof o);
  o.fdc_base = isa8888_setup_port(it8_alias, 0x3F0);
  o.gus_base = isa8888_setup_port(it8_alias, 0x240);
  o.geometry = geom;
  o.pace[1] = 50;   /* as it8888ctl fdc-gus-image */
  o.pace[2] = 10;
  o.pace[3] = 3;
  o.stop = cb_stop;
  o.log = cb_say;
  o.detail = cb_note;
  o.sector = take_sector;
  if (with_ne2k) {
    o.third = ne_turn;
    ne_seq = 0;
  }
  say("%s at once: the whole disk again, an upload after each track", with_ne2k ? "Floppy, PicoGUS and NE2000" : "Floppy and PicoGUS");
  sha_start(&sh);
  sectors_bad = 0;
  rc = isa8888_fdcgus_run(B, &o, NULL, &r, err, sizeof err);
  putchar('\n');
  if (rc < 0) {
    result(name, "FAIL", "%s", err);
    return;
  }
  for (i = 0; i < (int)ISA8888_FDCGUS_PARTS; ++i) {
    up += r.part[i].uploads;
    grp += r.part[i].groups;
    bad += r.part[i].upload_bad + r.part[i].group_bad + r.part[i].third_bad;
    third += r.part[i].thirds;
  }
  if (rc == 2) {
    result(name, "FAIL", "%s after %lu uploads", r.stopped ? "stopped" : "ended", up);
    return;
  }
  sha_hex(&sh, hex);
  if (rc || strcmp(hex, hex1))
    result(name, "FAIL", "%lu PicoGUS or NE2000 errors, %lu bad sectors, disk %s", bad, sectors_bad,
           strcmp(hex, hex1) ? "differs from the first read" : "the same");
  else
    result(name, "PASS", with_ne2k ? "%lu uploads, %lu PicoGUS and %lu NE2000 checks during a whole disk, same disk"
                                   : "%lu uploads and %lu checks during a whole disk, same disk", up, grp, third);
}

static void test_ne2k(void) {
  u16 base = ne_base = isa8888_setup_port(it8_alias, 0x300);
  int k;
  say("NE2000: station address and buffer RAM");
  k = isa8888_ne2k_probe(B, base, &ne);
  if (k) {
    result("NE2000 address", "FAIL", k < 0 ? "stopped" : "no 8390 at 300h (00h reads %02X)", ne.cr);
    return;
  }
  result("NE2000 address", "PASS", "%02X:%02X:%02X:%02X:%02X:%02X%s", ne.mac[0], ne.mac[1], ne.mac[2], ne.mac[3], ne.mac[4],
         ne.mac[5], ne.slot8 ? ", in an 8-bit slot" : "");
  k = isa8888_ne2k_ram_test(B, base, &ne);
  result("NE2000 buffer RAM", k ? "FAIL" : "PASS", k < 0 ? "stopped" : "%u words written and read back, %u wrong", ne.words,
         ne.words_bad);
}

static void usage(void) {
  puts("it8dos test [disk=360k|360k-250|320k|320k-250|1200k] [sha=<first digits>] [out=<file>] [skip=fdc,gus,ne2k] [ortec=c000|d000] [log=<file>] [sum=<file>]");
  puts("  ortec=: an Ortec card is fitted, with its memory there (its jumper); also for it8dos cards");
}

/* fd8888 (fd8888.c) has the floppy controller and answers this BIOS call */
static int fd8888_resident(void) {
  union REGS q;
  q.x.ax = 0xD800;
  q.x.dx = 0;
  int86(0x13, &q, &q);
  return q.x.ax == 0x8888u;
}

int it8_cmd_cards(int argc, char **argv) {
  int testing = !strcmp(argv[1], "test"), listing = testing || !strcmp(argv[1], "cards");
  int opened = 0, vga = 0, scsi = 0, disks = 0, i, rc;
  const char *skip = "", *log = "IT8DOS.LOG", *out = NULL, *sum = NULL, *list = NULL;
  static su s;
  static isa8888_found f;
  static isa8888_pnp pnp;
  static char hex[65];
  isa8888_svc_stats st;
  u32 us, ortec = 0;
  int stopped, gus_ok, ne_ok;

  for (i = 2; i < argc; ++i) {
    char *v = strchr(argv[i], '=');
    if (v) ++v;
    if (!strcmp(argv[i], "pgus") && !testing) continue;   /* needed until 2026-12-26 */
    else if (!strcmp(argv[i], "vga")) vga = 1;           /* port 102h in place of the Plug and Play port */
    else if (!strcmp(argv[i], "scsi")) scsi = 1;         /* a SCSI card's wake-up port in place of the PicoGUS's own and the IDE ports */
    else if (!strcmp(argv[i], "disks")) disks = 1;       /* the wake-up port in place of 280h-2FFh: SCSI, IDE and the PicoGUS */
    else if (listing && v && *v && !strncmp(argv[i], "list=", 5)) list = v;
    else if (listing && v && !strncmp(argv[i], "ortec=", 6) && (ortec = isa8888_ortec_mem(v)) != 0) continue;   /* the user names it */
    else if (v && *v && !strncmp(argv[i], "log=", 4)) log = v;
    else if (testing && v && !strncmp(argv[i], "disk=", 5) && isa8888_fdc_geometry_by_name(v)) geom = v;
    else if (testing && v && *v && strlen(v) <= 64 && !strncmp(argv[i], "sha=", 4)) want_sha = v;
    else if (testing && v && *v && !strncmp(argv[i], "out=", 4)) out = v;
    else if (testing && v && *v && !strncmp(argv[i], "sum=", 4)) sum = v;
    else if (testing && v && !strncmp(argv[i], "skip=", 5)) skip = v;
    else {
      usage();
      return 1;
    }
  }
  if (listing && fd8888_resident()) {
    puts("fd8888 is loaded and uses the floppy controller: run fd8888 /u first.");
    return 1;
  }
  n_res = n_fail = broke = 0;
  lf = fopen(log, "a");
  if (!lf)
    printf("no log: %s cannot be written here\n", log);
  signal(SIGINT, on_break);
  note("---- it8dos %s, built %s %s%s", argv[1], __DATE__, __TIME__, it8_sim ? ", SIMULATED" : "");

  rc = it8_clock_check(&us);
  if (testing)
    result("clock", rc ? "FAIL" : "PASS", "4 ticks take %lu us, expect about 219700", us);
  if (rc) {
    say("The clock is wrong, so a slow card access could not be seen. Nothing touched.");
    rc = 2;
    goto done;
  }
  memset(&s, 0, sizeof s);
  rc = do_setup(&s, vga, scsi, disks, &opened);
  if (!rc && ((scsi && !(opened & ISA8888_OPEN_SCSI)) || (disks && (!(opened & ISA8888_OPEN_SCSI) || !(opened & ISA8888_OPEN_PGUS))))) {
    say("This boot was set up without \"%s\". Restart the PC, then run setup %s first.", disks ? "disks" : "scsi", disks ? "disks" : "scsi");
    rc = 6;
  }
  if (rc || !listing)
    goto done;

  s.o.channel_allow = CARDS_CHANNELS;
  s.o.stop_on_slow = 1;
  rc = it8_svc_begin(&s.p, &s.o, &S, &B);
  if (rc) {
    say("The IT8888 does not answer (%d). Power off for 30 seconds.", rc);
    rc = 6;
    goto done;
  }
  note("asking every card port");
  if (isa8888_find_cards(B, it8_alias, opened, &f)) {
    result("cards that answer", "FAIL", "a card access was slow");
  } else if (ortec && (i = isa8888_ortec_declare(&f, ortec)) != ISA8888_ORTEC_OK) {
    print_found(&f);
    result("Ortec card", "FAIL", i == ISA8888_ORTEC_PORTS_TAKEN ? "the card above at 2A0h has its ports 2A0h-2A2h too: take one of the two out"
                                                               : "the BIOS of another card is inside its memory: take one of the two out");
  } else if (
      ((opened & ISA8888_OPEN_PNP) && isa8888_pnp_setup(B, it8_alias, &f, &pnp)) || isa8888_sb16_config(B, it8_alias, &f)) {
    result("cards that answer", "FAIL", "a card access was slow");
  } else {
    print_pnp(&pnp);
    print_found(&f);
    if (f.ortec) {
      say("  Ortec card, as you said, not looked for: ports 292h-2A2h (%04X-%04X)", isa8888_setup_port(it8_alias, ISA8888_ORTEC_PORT),
          isa8888_setup_port(it8_alias, ISA8888_ORTEC_PORT_LAST));
      say("    its memory at %05lXh: DOS has no card memory through the ISA8888 yet", (unsigned long)f.ortec);
      if ((opened & ISA8888_OPEN_PNP) && isa8888_ortec_pnp_clash(&pnp) >= 0)
        say("    a Plug and Play card was switched on near its ports earlier in this boot: restart with the power off, then this first");
    }
    /* only the DMA channels of the cards that answer, as `it8888ctl setup` on Windows */
    i = isa8888_found_channels(&f, CARDS_CHANNELS);
    if (i) {
      S->o.channel_allow = (u8)i;
      say("DMA channels for them:%s%s%s", i & 2 ? " 1" : "", i & 4 ? " 2" : "", i & 8 ? " 3" : "");
    }
    if (f.gus && !testing) {             /* the test does it before its uploads */
      uint8_t seen[4];
      (void)gus_check(opened, seen);
    }
    if (list && list_cards(list, &f))
      say("%s cannot be written", list);
    if (testing) {
      if (!found_n(&f))
        result("cards that answer", "FAIL", "no card with a test");
      else
        result("cards that answer", "PASS", "%s%s%s", f.fdc ? "floppy controller " : "", f.gus ? "PicoGUS " : "", f.ne2k ? "NE2000" : "");
      if (out && f.fdc && (img = fopen(out, "wb")) == NULL)
        say("%s cannot be written: no image file", out);
      hex[0] = 0;
      if (f.fdc && !strstr(skip, "fdc") && !dead() && !broke) {
        i = test_floppy(hex);
        if (img) {
          fclose(img);
          img = NULL;
        }
        if (!i)
          hex[0] = 0;
      }
      gus_ok = ne_ok = 0;
      if (f.gus && !strstr(skip, "gus") && !dead() && !broke) {
        i = n_fail;
        test_gus(opened);
        gus_ok = n_fail == i;
      }
      if (f.ne2k && !strstr(skip, "ne2k") && !dead() && !broke) {
        i = n_fail;
        test_ne2k();
        ne_ok = n_fail == i;
      }
      if (gus_ok && hex[0] && !dead() && !broke)
        test_together(hex, ne_ok);
    }
  }
  if (img) {
    fclose(img);
    img = NULL;
  }
  stopped = dead();
  it8_svc_end();
  st = S->st;
  say("%lu accesses, slowest %lu us (%s %04X)", st.accesses, st.max_us, st.max_kind <= ISA8888_SVC_ACC_PORT_WRITE ? "port" : "config",
      st.max_where);
  if (testing)
    result("slow accesses", st.slow || stopped ? "FAIL" : "PASS", "%lu of 20 ms or more%s", st.slow,
           stopped ? ", card access stopped" : ", nothing stopped");
  if (st.slow || stopped)
    say("Card access was stopped. Power off at the wall for 30 seconds before the next run.");
  if (broke)
    say("Ended with Ctrl-C.");
  rc = st.slow || stopped ? 6 : broke || n_fail ? 5 : 0;

done:
  it8_svc_end();
  if (testing) {
    say("");
    for (i = 0; i < n_res; ++i)
      say("%-4s  %-24s %s", res[i].status, res[i].name, res[i].detail);
    say(rc ? "FAIL" : "PASS");
    if (sum) {   /* the results alone, added to a report */
      FILE *q = fopen(sum, "a");
      for (i = 0; q && i < n_res; ++i)
        fprintf(q, "%-4s  %-24s %s\n", res[i].status, res[i].name, res[i].detail);
      if (q)
        fclose(q);
    }
  }
  if (lf)
    fclose(lf);
  lf = NULL;
  signal(SIGINT, SIG_DFL);
  if (listing || rc)
    printf("(log: %s)\n", log);
  return rc;
}

/* ---- mode: another mode for a PicoGUS ---- */

typedef volatile struct it8_share IT8_FAR *it8sh_t;
#define IT8SH_LAYOUT
#include "it8share.h"

/* The block that gus8888, fd8888, ne8888, cd8888, hd8888 and id8888 share (it8share.h).  1 = one of them
   is loaded: the reset would take its card away. */
static int drivers_loaded(void) {
  union REGS o;
  struct SREGS g;
  unsigned m;
  o.h.ah = 0x52;
  int86x(0x21, &o, &o, &g);
  m = *(u16 IT8_FAR *)MK_FP(g.es, o.x.bx - 2);
  for (;;) {
    u8 IT8_FAR *h = (u8 IT8_FAR *)MK_FP(m, 0);
    if (h[0] != 'M' && h[0] != 'Z')
      return 0;
    if (*(u16 IT8_FAR *)(h + 1) == IT8SH_OWNER && !_fmemcmp(h + 8, IT8SH_NAME, 8) && !_fmemcmp(h + 16, IT8SH_NAME, 8)) {
      it8_share IT8_FAR *q = (it8_share IT8_FAR *)(h + 16);
      return q->gus || q->guard || q->net_port || q->cd || q->disks;
    }
    if (h[0] == 'Z')
      return 0;
    m += *(u16 IT8_FAR *)(h + 3) + 1u;
  }
}

/* DOS was started from a disk behind this ISA8888 (id8888_int13.h)? */
static int started_from_it(void) {
  union REGS q;
  q.x.ax = 0x8813;
  q.x.bx = 0x4449;
  q.x.cx = 0;
  q.x.si = 0;
  q.x.dx = 0x80;
  int86(0x13, &q, &q);
  return q.x.bx == 0x8813u && (q.x.si == 0 || q.x.si == it8_alias);
}

static int rec_read(void *c, uint8_t bus, uint8_t dev, uint8_t fn, uint8_t off, uint32_t *v) {
  (void)c;
  *v = it8_pci_read(bus, dev, fn, off, 4);
  return 1;
}
static void rec_write(void *c, uint8_t bus, uint8_t dev, uint8_t fn, uint8_t off, uint8_t width, uint32_t v) {
  (void)c;
  it8_pci_write(bus, dev, fn, off, width, v);
}
static void rec_wait(void *c, unsigned ms) { (void)c; delay(ms); }
static void rec_note(void *c, int step, int round) {
  (void)c;
  note("reset, round %d: %s", round, isa8888_recover_step_name(step));
}

/* Can this slot be reset alone?  Its bridge right below a root port, and nothing
   but the IT8888 behind it. */
static int slot_alone(const dos_path *p, isa8888_recover_save *sv) {
  isa8888_pci_node n[2];
  unsigned i;
  u8 dev;
  if (p->n_up < 2)
    return 0;
  memset(n, 0, sizeof n);
  for (i = 0; i < 2; ++i) {
    const IT8_PCI_DEV *d = &p->up[p->n_up - 2u + i];
    n[i].bus = d->bus;
    n[i].dev = d->dev;
    n[i].fn = d->fn;
  }
  for (dev = 0; dev < 32u; ++dev)
    if (dev != p->it8888.dev && it8_pci_read(p->it8888.bus, dev, 0, 0, 4) != 0xFFFFFFFFul)
      return 0;
  return isa8888_recover_prepare(rec_read, NULL, &n[0], &n[1], p->it8888.bus, p->it8888.dev, p->it8888.fn, sv);
}

/* Setup, then the PicoGUS's name and modes.  0 = f says it; else the exit code. */
static int mode_open;                   /* ISA8888_OPEN_.. of that setup */
static int pgus_ask(su *s, isa8888_found *f) {
  static int disks;                     /* after the reset the same ports again */
  int opened = 0, rc = do_setup(s, 0, 0, disks, &opened);
  mode_open = opened;
  if (rc)
    return rc;
  disks = (opened & ISA8888_OPEN_NO_280) && (opened & ISA8888_OPEN_PGUS);
  if (!(opened & ISA8888_OPEN_PGUS)) {
    say("This boot was set up without the PicoGUS's own port. Restart the PC and run this first.");
    return 2;
  }
  s->o.channel_allow = 0;
  s->o.stop_on_slow = 1;
  rc = it8_svc_begin(&s->p, &s->o, &S, &B);
  if (rc) {
    say("The IT8888 does not answer (%d). Power off for 30 seconds.", rc);
    return 6;
  }
  memset(f, 0, sizeof *f);
  if (isa8888_find_pgus(B, it8_alias, f)) {
    say("A card access was slow. Power off at the wall for 30 seconds.");
    return 6;
  }
  if (!f->pgus) {
    say("No PicoGUS answers.");
    return 5;
  }
  return 0;
}

int it8_cmd_mode(int argc, char **argv) {
  static su s;
  static isa8888_found f;
  static isa8888_recover_save sv;
  isa8888_recover_ops op;
  isa8888_recover_report r;
  unsigned want, now;
  uint8_t v = 0;
  uint16_t ctrl;
  int rc, can;

  for (want = argc == 3 ? 1u : 7u; want < 7u && strcmp(argv[2], pgus_modes[want]); ++want) {
  }
  if (want == 7u) {
    puts("it8dos mode gus|sb|adlib|midi|psg|usb     ; psg = Tandy and CMS, usb = CD-ROM");
    return 1;
  }
  if (it8_card == 1u && drivers_loaded()) {
    puts("A driver for the cards is loaded, and the switch resets them. Take it out first: fd8888, ne8888,");
    puts("cd8888, hd8888 and id8888 with /u; for gus8888 restart the PC.");
    return 1;
  }
  if (!it8_sim && started_from_it()) {
    puts("DOS runs from the disk on this ISA8888, and the switch would reset that disk's card.");
    puts("Start the PC from the DOS stick, then switch the mode.");
    return 1;
  }
  lf = fopen("IT8DOS.LOG", "a");
  note("---- it8dos mode %s, built %s %s%s", argv[2], __DATE__, __TIME__, it8_sim ? ", SIMULATED" : "");
  memset(&s, 0, sizeof s);
  rc = pgus_ask(&s, &f);
  if (rc)
    goto done;
  now = isa8888_pgus_mode_now(f.pgus_fw, f.pgus_mode);
  say("PicoGUS, firmware %s, in %s mode", f.pgus_fw, isa8888_pgus_mode_name(now));
  if (now == want && f.pgus_mode == want) {
    say("RESULT: OK, it is in that mode already.");
    goto done;
  }
  if (f.pgus_protocol != 4) {
    say("Its firmware speaks protocol %u, and this knows 4 (v4.1.1): nothing was changed.", f.pgus_protocol);
    rc = 2;
    goto done;
  }
  can = slot_alone(&s.p, &sv);
  ctrl = isa8888_setup_port(it8_alias, 0x1D0);
  if (f.pgus_mode != want) {
    note("writing mode %u", want);
    if (isa8888_pgus_write8(B, ctrl, 0x03, (uint8_t)want) || isa8888_pgus_read8(B, ctrl, 0x03, &v)) {
      say("A card access was slow. Power off at the wall for 30 seconds.");
      rc = 6;
      goto done;
    }
    if (v != want) {
      say("The PicoGUS did not take the mode (it reads %u). Nothing was saved.", v);
      rc = 5;
      goto done;
    }
    note("saving it");
    if (isa8888_pgus_write8(B, ctrl, 0xE1, 0xFF)) {
      say("A card access was slow. Power off at the wall for 30 seconds.");
      rc = 6;
      goto done;
    }
    delay(2000);                        /* it writes its flash memory */
    (void)isa8888_pgus_read8(B, ctrl, 0x01, &v);
    if (dead()) {
      say("The PicoGUS did not answer after saving. Power off at the wall for 30 seconds.");
      rc = 6;
      goto done;
    }
    say("%s mode is saved in it.", isa8888_pgus_mode_name(want));
  }
  it8_svc_end();
  if (now == want) {
    say("RESULT: OK, it goes on in that mode.");
    goto done;
  }
  if (!can) {
    say("This slot cannot be reset by itself: another card is behind the same bridge, or no PCI Express");
    say("port is above it. Power off at the wall for 30 seconds: the PicoGUS then starts in that mode.");
    rc = 3;
    goto done;
  }
  say("Resetting the slot and the ISA bus, about 5 seconds...");
  memset(&op, 0, sizeof op);
  op.read32 = rec_read;
  op.write = rec_write;
  op.delay_ms = rec_wait;
  op.say = rec_note;
  rc = isa8888_recover_run(&op, &sv, &r);
  if (rc == ISA8888_RECOVER_UNSUPPORTED || (rc == ISA8888_RECOVER_NOT_RESET && r.step == ISA8888_REC_HOT_RESET)) {
    say("The slot's reset does nothing here. Power off at the wall for 30 seconds: the PicoGUS then starts in that mode.");
    rc = 3;
    goto done;
  }
  if (rc) {
    say("RESULT: FAIL, the card did not come back (%s). Power off at the wall for 30 seconds:", isa8888_recover_step_name(r.step));
    say("the PicoGUS then starts in that mode.");
    rc = 6;
    goto done;
  }
  delay(2000);                          /* its firmware starts */
  memset(&s, 0, sizeof s);
  rc = pgus_ask(&s, &f);
  if (rc)
    goto done;
  now = isa8888_pgus_mode_now(f.pgus_fw, f.pgus_mode);
  if (now == want) {
    uint8_t seen[4];
    rc = now == ISA8888_PGUS_MODE_GUS ? gus_check(mode_open, seen) : 0;
    if (rc) {
      say("RESULT: FAIL, the PicoGUS is in GUS mode, but no game could use it yet: %s.", rc < 0 ? "a card access was slow" : "see above");
      rc = rc < 0 ? 6 : 3;               /* 3: the mode is saved, a power-off is needed */
    } else
      say("RESULT: OK, the PicoGUS runs in %s mode now.", isa8888_pgus_mode_name(now));
  } else {
    say("RESULT: FAIL, it is still in %s mode. Power off at the wall for 30 seconds: it then starts in the new one.",
        isa8888_pgus_mode_name(now));
    rc = 3;
  }

done:
  it8_svc_end();
  if (lf)
    fclose(lf);
  lf = NULL;
  return rc;
}

/* ---- reboot: the PC starts again, as with its reset button ----
   For regall.bat, which goes on after it.  Also under JEMMEX. */
int it8_cmd_reboot(void) {
  int i;
  if (it8_sim) {
    puts("reboot: not on a simulated machine");
    return 1;
  }
  fflush(stdout);
  bdos(0x0D, 0, 0);                     /* what waits in DOS's buffers goes out */
  delay(1000);
  outp(0xCF9, 0x02);                    /* the chipset's reset register: the PCI cards too */
  delay(1);
  outp(0xCF9, 0x06);
  delay(500);
  for (i = 0; i < 1000 && (inp(0x64) & 2); ++i)
    delay(1);
  outp(0x64, 0xFE);                     /* an older PC: its keyboard controller */
  delay(500);
  puts("The PC did not restart by itself: press Ctrl-Alt-Del.");
  return 1;
}
