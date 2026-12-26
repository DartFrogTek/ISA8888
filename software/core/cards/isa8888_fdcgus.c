/* SPDX-License-Identifier: MIT */
/* A floppy controller and a PicoGUS on one ISA8888.  See isa8888_fdcgus.h. */
#include "isa8888_fdcgus.h"
#include "isa8888_gf1.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#define FG_SLOW_US  20000u
#define FG_DRAM_UP  0x00100u  /* uploads land here */
#define FG_DRAM_PIO 0x08000u  /* bytes written during the floppy's DMA */
#define FG_MAX_UP   8192u

typedef struct fg {
  const isa8888_backend *raw;
  isa8888_backend fdc;         /* what the floppy engine runs on: raw, with a hook in sleep_ms */
  isa8888_backend gus;         /* what the GF1 code runs on: raw, with timed ports */
  isa8888_backend io3;         /* the third card's ports, timed */
  const isa8888_fdcgus_opts *o;
  isa8888_fdcgus_result *res;
  isa8888_fdcgus_part *part;
  uint16_t gbase;
  int dead;                    /* no more card access */
  int fdc_armed;
  uint64_t next_us;            /* the next group */
  uint32_t seq, nup, turn;
  int third;                   /* it is the third card's turn */
  uint8_t up[FG_MAX_UP], back[FG_MAX_UP];
  uint8_t sec[512];            /* with no img */
} fg;

#if defined(__GNUC__) || defined(__clang__)
__attribute__((format(printf, 3, 4)))
#endif
static void fgsay(fg *g, int detail, const char *fmt, ...)
{
  char msg[256];
  va_list ap;
  void (*f)(void *, const char *) = detail ? g->o->detail : g->o->log;
  if (!f)
    return;
  va_start(ap, fmt);
  vsnprintf(msg, sizeof(msg), fmt, ap);
  va_end(ap);
  f(g->o->ctx, msg);
}

static uint64_t fg_now(void *c) { fg *g = (fg *)c; return g->raw->now_us(g->raw->ctx); }

static void fg_stop_all(void *c)
{
  fg *g = (fg *)c;
  g->dead = 1;
  if (g->raw->stop_all)
    g->raw->stop_all(g->raw->ctx);
}

/* ---- PicoGUS ports, timed ---- */

/* width 1 or 2 */
static int card_io(fg *g, int wr, unsigned width, uint16_t port, uint16_t *v)
{
  const char *card = g->third ? "third card" : "PicoGUS";
  uint64_t t0, dt;
  uint8_t b = (uint8_t)*v;
  int rc;
  if (g->dead)
    return -1;
  t0 = fg_now(g);
  if (width == 2u)
    rc = wr ? g->raw->port_write16(g->raw->ctx, port, *v) : g->raw->port_read16(g->raw->ctx, port, v);
  else
    rc = wr ? g->raw->port_write(g->raw->ctx, port, b) : g->raw->port_read(g->raw->ctx, port, &b);
  if (width == 1u)
    *v = b;
  dt = fg_now(g) - t0;
  if (dt > g->res->slowest_us)
    g->res->slowest_us = (uint32_t)dt;
  if (g->fdc_armed && dt > g->part->slowest_us)
    g->part->slowest_us = (uint32_t)dt;
  if (rc != 0 || dt >= FG_SLOW_US) {
    fg_stop_all(g); /* first: nothing more may reach the card */
    fgsay(g, 0, "%s %s %04X %s after %u us%s: no more card access until a power-off", card, wr ? "write" : "read",
          (unsigned)port, rc != 0 ? "refused" : "SLOW", (unsigned)dt, g->fdc_armed ? ", during the floppy's DMA" : "");
    return -1;
  }
  return 0;
}
static int gus_rd(void *c, uint16_t port, uint8_t *v)
{
  uint16_t w = 0;
  int rc = card_io((fg *)c, 0, 1, port, &w);
  *v = (uint8_t)w;
  return rc;
}
static int gus_wr(void *c, uint16_t port, uint8_t v)
{
  uint16_t w = v;
  return card_io((fg *)c, 1, 1, port, &w);
}
static int third_rd16(void *c, uint16_t port, uint16_t *v) { return card_io((fg *)c, 0, 2, port, v); }
static int third_wr16(void *c, uint16_t port, uint16_t v) { return card_io((fg *)c, 1, 2, port, &v); }
static int gus_arm(void *c, unsigned ch, uint32_t n, uint64_t dl)
{
  fg *g = (fg *)c;
  return g->dead ? -1 : g->raw->ddma_arm_start(g->raw->ctx, ch, n, dl);
}

/* One group: status port, a DRAM byte out, the same byte back. */
static void gus_group(fg *g)
{
  uint8_t v = 0, want = (uint8_t)(g->seq * 73u + 0x35u);
  uint32_t at = FG_DRAM_PIO + (g->seq & 0x3FFFu);
  ++g->seq;
  if (gus_rd(g, (uint16_t)(g->gbase + ISA8888_GF1_IRQSTAT), &v) || isa8888_gf1_poke(&g->gus, g->gbase, at, want) ||
      isa8888_gf1_peek(&g->gus, g->gbase, at, &v))
    return;
  ++g->part->groups;
  if (v != want) {
    if (++g->part->group_bad <= 5u)
      fgsay(g, 0, "PicoGUS DRAM %05X during the floppy's DMA: wrote %02X, read %02X", (unsigned)at, want, v);
  }
}

/* The third card's turn.  Its last access is a read, as the group's. */
static void third_turn(fg *g)
{
  int rc;
  g->third = 1;
  rc = g->o->third(g->o->ctx, &g->io3);
  g->third = 0;
  if (rc < 0) {
    if (!g->dead)
      fg_stop_all(g);
    return;
  }
  ++g->part->thirds;
  if (rc && ++g->part->third_bad <= 5u)
    fgsay(g, 0, "third card, turn %u during the floppy's DMA: wrong bytes", (unsigned)g->part->thirds);
}

/* ---- the floppy engine's backend ---- */

static int f_rd(void *c, uint16_t p, uint8_t *v)
{
  fg *g = (fg *)c;
  return g->dead ? -1 : g->raw->port_read(g->raw->ctx, p, v);
}
static int f_wr(void *c, uint16_t p, uint8_t v)
{
  fg *g = (fg *)c;
  return g->dead ? -1 : g->raw->port_write(g->raw->ctx, p, v);
}
static uint32_t f_size(void *c) { fg *g = (fg *)c; return g->raw->dma_buf_size(g->raw->ctx); }
static int f_dw(void *c, uint32_t off, const uint8_t *d, uint32_t n) { fg *g = (fg *)c; return g->raw->dma_write(g->raw->ctx, off, d, n); }
static int f_dr(void *c, uint32_t off, uint8_t *d, uint32_t n) { fg *g = (fg *)c; return g->raw->dma_read(g->raw->ctx, off, d, n); }
static uint32_t f_off(void *c, uint32_t n) { fg *g = (fg *)c; return g->raw->dma_isa_offset(g->raw->ctx, n); }
static int f_arm(void *c, unsigned ch, uint32_t off, uint32_t n, uint64_t dl)
{
  fg *g = (fg *)c;
  int rc = g->dead ? -1 : g->raw->ddma_arm_read(g->raw->ctx, ch, off, n, dl);
  if (rc == 0) {
    g->fdc_armed = 1;
    g->next_us = fg_now(g);
  }
  return rc;
}
static int f_fin(void *c, int *gone)
{
  fg *g = (fg *)c;
  g->fdc_armed = 0;
  return g->dead ? -1 : g->raw->ddma_finish(g->raw->ctx, gone);
}

/* The engine sleeps while a track comes in: once for most of the transfer,
   then between its MSR reads.  The groups go in there; the engine always
   reads the FDC's result after them, so the last access before the finish
   stays an FDC result read. */
static void f_sleep(void *c, uint32_t ms)
{
  fg *g = (fg *)c;
  unsigned pace = g->part ? g->o->pace[g->part - g->res->part] : 0u;
  uint64_t now, end;
  if (!g->fdc_armed || !pace) {
    g->raw->sleep_ms(g->raw->ctx, ms);
    return;
  }
  end = fg_now(g) + (uint64_t)ms * 1000u;
  while (!g->dead && (now = fg_now(g)) < end) {
    uint64_t until = g->next_us < end ? g->next_us : end;
    if (now >= g->next_us) {
      if (g->o->third && (g->turn++ & 1u))
        third_turn(g);
      else
        gus_group(g);
      g->next_us = fg_now(g) + (uint64_t)pace * 1000u;
    } else {
      g->raw->sleep_ms(g->raw->ctx, (uint32_t)((until - now + 999u) / 1000u));
    }
  }
}

/* ---- one upload between two tracks ---- */

static void gus_upload(fg *g)
{
  isa8888_gf1_upload u;
  uint32_t n = g->o->upload_bytes ? g->o->upload_bytes : 512u, i, bad = 0, first = 0;
  uint8_t v = 0;
  int rc;
  ++g->nup;
  for (i = 0; i < n; ++i) /* every byte differs from the upload before */
    g->up[i] = (uint8_t)(g->nup * 167u + i * 31u + (i >> 8));
  if (g->raw->dma_write(g->raw->ctx, 0, g->up, n) != 0) {
    fgsay(g, 0, "PicoGUS upload %u: DMA buffer write refused", (unsigned)g->nup);
    fg_stop_all(g);
    return;
  }
  /* a card read as the last access before the arm */
  if (gus_rd(g, (uint16_t)(g->gbase + ISA8888_GF1_IRQSTAT), &v))
    return;
  g->raw->sleep_ms(g->raw->ctx, 2);
  fgsay(g, 1, "PicoGUS upload %u: %u bytes on channel %u", (unsigned)g->nup, (unsigned)n, g->o->gus_ch ? g->o->gus_ch : 1u);
  rc = isa8888_gf1_ddma_upload(&g->gus, g->gbase, g->o->gus_ch ? g->o->gus_ch : 1u, FG_DRAM_UP, n, 0x01, 120000u, 3000u,
                               NULL, NULL, &u);
  if (g->dead)
    return;
  if (rc || u.gone || u.slow) {
    fgsay(g, 0, "PicoGUS upload %u: %s", (unsigned)g->nup, rc == 1 ? "arm refused" : rc ? "start refused" : "the IT8888 did not answer after the finish");
    fg_stop_all(g);
    return;
  }
  ++g->part->uploads;
  if (!u.tc) {
    ++g->part->upload_bad;
    fgsay(g, 0, "PicoGUS upload %u: no terminal count after 3 s (41h = %02X)", (unsigned)g->nup, u.ctrl);
    return;
  }
  if (isa8888_gf1_dram_read(&g->gus, g->gbase, FG_DRAM_UP, g->back, n))
    return;
  for (i = 0; i < n; ++i)
    if (g->back[i] != g->up[i] && bad++ == 0)
      first = i;
  if (bad) {
    ++g->part->upload_bad;
    fgsay(g, 0, "PicoGUS upload %u: %u of %u bytes wrong, first at %u (wrote %02X, read %02X)", (unsigned)g->nup,
          (unsigned)bad, (unsigned)n, (unsigned)first, g->up[first], g->back[first]);
  }
}

/* ---- the run ---- */

int isa8888_fdcgus_run(const isa8888_backend *be, const isa8888_fdcgus_opts *o, uint8_t *img,
                       isa8888_fdcgus_result *res, char *err, size_t errlen)
{
  static fg gs; /* 16 KB of buffers: not on the stack; one run at a time */
  fg *g = &gs;
  isa8888_floppy *f;
  isa8888_floppy_opts fo;
  const isa8888_fdc_geometry *geo = o ? isa8888_fdc_geometry_by_name(o->geometry && o->geometry[0] ? o->geometry : "360k") : NULL;
  uint32_t n = o && o->upload_bytes ? o->upload_bytes : 512u, tracks, t, bad = 0;
  uint8_t v = 0;
  unsigned p, spt;

  if (res)
    memset(res, 0, sizeof(*res));
  if (!be || (!img && !(o && o->sector)) || !res || !geo) {
    snprintf(err, errlen, "unknown floppy geometry");
    return -1;
  }
  if ((n & 15u) || n > FG_MAX_UP) {
    snprintf(err, errlen, "upload bytes must be a multiple of 16, at most %u", FG_MAX_UP);
    return -1;
  }
  if (!be->ddma_arm_start) {
    snprintf(err, errlen, "this backend has no RAM->ISA DDMA for the PicoGUS");
    return -1;
  }
  memset(g, 0, sizeof(*g));
  g->raw = be;
  g->o = o;
  g->res = res;
  g->gbase = o->gus_base ? o->gus_base : 0x8240u;

  g->gus.ctx = g;
  g->gus.port_read = gus_rd;
  g->gus.port_write = gus_wr;
  g->gus.ddma_arm_start = gus_arm;
  g->gus.ddma_finish = f_fin;
  g->gus.now_us = fg_now;
  g->gus.sleep_ms = f_sleep;

  g->io3.ctx = g;
  g->io3.port_read = gus_rd;
  g->io3.port_write = gus_wr;
  if (be->port_read16 && be->port_write16) {
    g->io3.port_read16 = third_rd16;
    g->io3.port_write16 = third_wr16;
  }
  g->io3.now_us = fg_now;

  g->fdc.ctx = g;
  g->fdc.port_read = f_rd;
  g->fdc.port_write = f_wr;
  g->fdc.dma_buf_size = f_size;
  g->fdc.dma_write = f_dw;
  g->fdc.dma_read = f_dr;
  g->fdc.dma_isa_offset = f_off;
  g->fdc.ddma_arm_read = f_arm;
  g->fdc.ddma_finish = f_fin;
  g->fdc.now_us = fg_now;
  g->fdc.sleep_ms = f_sleep;
  g->fdc.stop_all = fg_stop_all;

  memset(&fo, 0, sizeof(fo));
  fo.base = o->fdc_base;
  fo.geometry = geo->short_name;
  fo.retries = o->retries;
  fo.log = o->detail;
  fo.log_ctx = o->ctx;
  f = isa8888_floppy_create(&g->fdc, &fo, err, errlen);
  if (!f)
    return -1;

  spt = geo->sectors_per_track;
  tracks = (uint32_t)geo->cylinders * geo->heads;
  res->sectors = isa8888_fdc_total_sectors(geo);
  g->part = &res->part[0];

  /* GF1 out of reset with DAC and IRQs off, DMA control cleared */
  if (gus_rd(g, (uint16_t)(g->gbase + ISA8888_GF1_IRQSTAT), &v) == 0 && v == 0xFF) {
    isa8888_floppy_destroy(f);
    snprintf(err, errlen, "the PicoGUS status port %04X reads FF: no answer", (unsigned)(g->gbase + ISA8888_GF1_IRQSTAT));
    return -1;
  }
  if (!g->dead && isa8888_gf1_write8(&g->gus, g->gbase, ISA8888_GF1_REG_RESET, 0x01) == 0 &&
      isa8888_gf1_write8(&g->gus, g->gbase, ISA8888_GF1_REG_DMA_CTRL, 0x00) == 0)
    (void)isa8888_gf1_read8(&g->gus, g->gbase, ISA8888_GF1_REG_DMA_CTRL, &v);
  be->sleep_ms(be->ctx, 10);

  for (t = 0; t < tracks && !g->dead; ++t) {
    unsigned s, cyl = (unsigned)(t / geo->heads), head = (unsigned)(t % geo->heads);
    unsigned pi = (unsigned)(t * ISA8888_FDCGUS_PARTS / tracks);
    isa8888_floppy_stats a, b;
    if (o->stop && o->stop(o->ctx)) {
      res->ended = 1;
      fgsay(g, 0, "stopped cleanly before C%02u H%u: no channel is armed", cyl, head);
      break;
    }
    g->part = &res->part[pi];
    if (t == 0 || pi != (unsigned)((t - 1u) * ISA8888_FDCGUS_PARTS / tracks)) {
      if (o->pace[pi])
        fgsay(g, 0, "part %u, from C%02u: PicoGUS used every %u ms while a track comes in, and an upload after each track", pi + 1u, cyl, o->pace[pi]);
      else
        fgsay(g, 0, "part %u, from C%02u: a PicoGUS upload after each track, nothing while a track comes in", pi + 1u, cyl);
    }
    fgsay(g, 1, "C%02u H%u: reading", cyl, head);
    isa8888_floppy_get_stats(f, &a);
    for (s = 0; s < spt && !g->dead; ++s) {
      uint8_t *out = img ? img + ((size_t)t * spt + s) * 512u : g->sec;
      int k = isa8888_floppy_read(f, t * spt + s, out);
      if (k == ISA8888_FLOPPY_OK) {
        ++g->part->sectors_ok;
        if (o->sector)
          o->sector(o->ctx, t * spt + s, out, 0);
        continue;
      }
      if (k == ISA8888_FLOPPY_STOPPED) {
        g->dead = 1;
        break;
      }
      ++g->part->sectors_bad;
      if (k != ISA8888_FLOPPY_BAD_DATA)
        memset(out, 0, 512);
      if (o->sector)
        o->sector(o->ctx, t * spt + s, out, 1);
      fgsay(g, 0, "C/H/S %u/%u/%u: %s", cyl, head, s + 1u, k == ISA8888_FLOPPY_BAD_DATA ? "CRC error on every try" : k == ISA8888_FLOPPY_NOT_FOUND ? "not found" : "FDC error");
      if (t == 0 && s == 0) { /* no disk or the wrong geometry: every track would go this way */
        res->ended = 1;
        fgsay(g, 0, "the first sector does not read: no disk, or not a %s disk. Ending; no channel is armed", geo->short_name);
        break;
      }
    }
    isa8888_floppy_get_stats(f, &b);
    g->part->short_tracks += b.track_partial + b.track_failed - a.track_partial - a.track_failed;
    if (g->dead || res->ended)
      break;
    ++g->part->tracks;
    gus_upload(g);
  }
  res->stopped = g->dead;
  g->part = NULL;
  isa8888_floppy_destroy(f); /* motor off, unless stopped */
  if (g->dead)
    res->stopped = 1;
  for (p = 0; p < ISA8888_FDCGUS_PARTS; ++p)
    bad += res->part[p].sectors_bad + res->part[p].upload_bad + res->part[p].group_bad + res->part[p].third_bad;
  return res->stopped || res->ended ? 2 : bad ? 1 : 0;
}
