/* SPDX-License-Identifier: MIT */
/* A real floppy drive behind the IT8888, read through the service contract.
   See isa8888_floppy.h.  The card sequence follows it8888ctl fdc-image
   (it8888ctl.c, fdc_bringup / fdc_recal / fdc_seek_to / fdc_dma_xfer). */
#include "isa8888_floppy.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FLOPPY_SLOW_US      20000u   /* one port access this slow stops all card access */
#define FLOPPY_MAX_SPT      ISA8888_FLOPPY_MAX_SPT
#define FLOPPY_DEADLINE_US  6000000u /* backend watchdog for one armed read */

/* zeroed memory for the drive's state */
#ifndef ISA8888_FLOPPY_ALLOC
#define ISA8888_FLOPPY_ALLOC(n) calloc(1, (n))
#define ISA8888_FLOPPY_FREE(p) free(p)
#endif

#define CS_UNKNOWN 0u
#define CS_GOOD    1u
#define CS_BAD     2u   /* CRC on every try: data kept */
#define CS_MISSING 3u   /* not found on every try */

struct isa8888_floppy {
  isa8888_backend be;
  isa8888_floppy_opts o;
  const isa8888_fdc_geometry *g;
  int autogeom;              /* "auto": 360k, then 1200k if the first track has no sector headers */
  int auto_cfg;              /* geometry "auto" was asked for (flush starts the detection again) */
  uint16_t base;
  unsigned ch, retries, motor_off_ms;
  uint32_t slow_us;
  int stopped;
  uint32_t poll_gap_ms; /* while a DMA transfer runs: ms between MSR reads (0 = back to back) */
  int up;                    /* reset, SPECIFY and recalibrate done */
  int motor;                 /* motor on (DOR 1C) */
  int rate_pending;          /* write CCR before the next transfer (geometry changed) */
  unsigned curp;             /* physical cylinder under the head */
  uint64_t last_use_us;
  int cache_cyl, cache_head; /* -1 = empty */
  uint8_t cstat[FLOPPY_MAX_SPT + 1];
  uint8_t cdata[FLOPPY_MAX_SPT * 512u];
  uint8_t one[512];
#ifndef ISA8888_FLOPPY_SMALL
  uint8_t back[FLOPPY_MAX_SPT * 512u]; /* read back of a written track */
#endif
  uint8_t lres[7];           /* the last DMA command's result */
  int nlres;
  isa8888_floppy_stats st;
};

/* ---- log and clock ---- */

#ifdef ISA8888_FLOPPY_SMALL
#define FLOG(args) ((void)0)
#define FERR(args) ((void)err, (void)errlen, (void)gn)
#else
#define FERR(args) snprintf args
#define FLOG(args) flog args
#if defined(__GNUC__) || defined(__clang__)
__attribute__((format(printf, 2, 3)))
#endif
static void flog(isa8888_floppy *f, const char *fmt, ...)
{
  char msg[256];
  va_list ap;
  if (!f->o.log)
    return;
  va_start(ap, fmt);
  vsnprintf(msg, sizeof(msg), fmt, ap);
  va_end(ap);
  f->o.log(f->o.log_ctx, msg);
}
#endif

static uint64_t clock_us(isa8888_floppy *f) { return f->be.now_us(f->be.ctx); }
static void wait_ms(isa8888_floppy *f, uint32_t ms) { f->be.sleep_ms(f->be.ctx, ms); }

static void stop_all(isa8888_floppy *f, const char *why)
{
  (void)why;
  if (!f->stopped)
    FLOG((f, "floppy: %s: no more card access until a power-off", why));
  f->stopped = 1;
  f->up = 0;
  if (f->be.stop_all)
    f->be.stop_all(f->be.ctx);
}

/* ---- timed port access (it8888ctl fdc_io) ---- */

static int io_access(isa8888_floppy *f, int wr, unsigned reg, uint8_t *v)
{
  uint64_t t0, dt;
  int rc;
  uint16_t port = (uint16_t)(f->base + reg);
  if (f->stopped)
    return -1;
  t0 = clock_us(f);
  rc = wr ? f->be.port_write(f->be.ctx, port, *v) : f->be.port_read(f->be.ctx, port, v);
  dt = clock_us(f) - t0;
  if (dt > f->st.slowest_us)
    f->st.slowest_us = (uint32_t)(dt > 0xFFFFFFFFu ? 0xFFFFFFFFu : dt);
  if (rc != 0 || (dt >= f->slow_us && (!f->be.was_slow || f->be.was_slow(f->be.ctx)))) {
#ifdef ISA8888_FLOPPY_SMALL
    stop_all(f, "slow");
#else
    char why[96];
    snprintf(why, sizeof(why), "FDC %s %04X %s after %u us", wr ? "write" : "read", (unsigned)port,
             rc != 0 ? "refused" : "SLOW", (unsigned)dt);
    stop_all(f, why);
#endif
    return -1;
  }
  return 0;
}
static int io_in(isa8888_floppy *f, unsigned reg, uint8_t *v) { return io_access(f, 0, reg, v); }
static int io_out(isa8888_floppy *f, unsigned reg, uint8_t v) { return io_access(f, 1, reg, &v); }

/* Poll MSR until (MSR & mask) == want.  0 = there, 1 = error (stopped or
   nothing answering), 2 = timeout. */
static int wait_msr(isa8888_floppy *f, uint8_t mask, uint8_t want, uint32_t ms, uint8_t *last)
{
  uint64_t t0 = clock_us(f);
  uint8_t m = 0;
  do {
    if (io_in(f, ISA8888_FDC_REG_MSR, &m))
      return 1;
    if (m == 0xFF) {
      if (last) *last = m;
      return 1;
    }
    if ((m & mask) == want) {
      if (last) *last = m;
      return 0;
    }
    if (f->poll_gap_ms)
      wait_ms(f, f->poll_gap_ms); /* a few MSR reads during the transfer, not a tight loop */
  } while (clock_us(f) - t0 < (uint64_t)ms * 1000u);
  if (last) *last = m;
  return 2;
}

static int fdc_send(isa8888_floppy *f, const uint8_t *b, int n, const char *what)
{
  int i;
  uint8_t m = 0;
  (void)what;
  for (i = 0; i < n; ++i) {
    int w = wait_msr(f, 0xC0, 0x80, 500, &m);
    if (w) {
      if (!f->stopped)
        FLOG((f, "floppy: %s byte %d not taken (MSR %02X%s)", what, i, m, w == 2 ? ", timeout" : ""));
      return 1;
    }
    if (io_out(f, ISA8888_FDC_REG_FIFO, b[i]))
      return 1;
  }
  return 0;
}

/* Result phase: read while MSR = RQM|DIO|CB.  Returns the byte count. */
static int fdc_result(isa8888_floppy *f, uint8_t *res, int max, uint32_t first_ms)
{
  int n = 0;
  uint32_t wait = first_ms;
  while (n < max) {
    if (wait_msr(f, 0xD0, 0xD0, wait, NULL))
      break;
    if (io_in(f, ISA8888_FDC_REG_FIFO, &res[n]))
      break;
    ++n;
    wait = 200;
  }
  return n;
}

/* Result phase of a DMA command (READ DATA, WRITE DATA, FORMAT).  2026-12-20:
   behind an ASM1083 bridge, MSR reads polled back to back while the DMA
   channel moved data twice took 39-43 ms (a safety stop).  Stay off the bus
   for the shortest time the transfer can take (250 kbps MFM: at most about
   31 bytes per ms), then read MSR every 3 ms.  Fixed it in it8888ctl: a full
   360K read (about 700 transfers) and a full write with no slow access. */
static int fdc_result_dma(isa8888_floppy *f, uint8_t *res, unsigned bytes)
{
  uint32_t quiet = (uint32_t)(bytes / 32u);
  int n;
  if (quiet > 10u)
    wait_ms(f, quiet - 5u);
  f->poll_gap_ms = 3;
  n = fdc_result(f, res, 7, 2500);
  f->poll_gap_ms = 0;
  return n;
}

static int fdc_sense(isa8888_floppy *f, uint8_t *st0, uint8_t *pcn)
{
  uint8_t c[1], r[2] = {0, 0};
  isa8888_fdc_cmd_sense_interrupt(c);
  if (fdc_send(f, c, 1, "SENSE INTERRUPT") || fdc_result(f, r, 2, 500) != 2)
    return 1;
  *st0 = r[0];
  *pcn = r[1];
  return 0;
}

/* ---- bring-up, recalibrate, seek (it8888ctl fdc_bringup / fdc_recal / fdc_seek_to) ---- */

static int fdc_bringup(isa8888_floppy *f)
{
  uint8_t m = 0, st0 = 0, pcn = 0, spec[3];
  int i;
  ++f->st.bringups;
  isa8888_fdc_cmd_specify(spec, 0xDF, 0x10, 0); /* 03 DF 20: DMA mode */
  if (io_out(f, ISA8888_FDC_REG_DOR, 0x00))
    return 1;
  wait_ms(f, 50);
  if (io_in(f, ISA8888_FDC_REG_MSR, &m) || io_out(f, ISA8888_FDC_REG_CCR, f->g->rate_select) ||
      io_in(f, ISA8888_FDC_REG_MSR, &m) || io_out(f, ISA8888_FDC_REG_DOR, isa8888_fdc_dor(0, 0, 1)))
    return 1;
  f->rate_pending = 0;
  wait_ms(f, 100);
  for (i = 0; i < 4; ++i)
    if (fdc_sense(f, &st0, &pcn))
      return 1;
  if (fdc_send(f, spec, 3, "SPECIFY"))
    return 1;
  if (io_in(f, ISA8888_FDC_REG_MSR, &m) || io_out(f, ISA8888_FDC_REG_DOR, isa8888_fdc_dor(0, 1, 1)))
    return 1;
  f->motor = 1;
  wait_ms(f, 1000);
  return 0;
}

static int fdc_recal(isa8888_floppy *f)
{
  uint8_t st0 = 0, pcn = 0, recal[2];
  int i;
  ++f->st.recalibrates;
  isa8888_fdc_cmd_recalibrate(recal, 0);
  for (i = 0; i < 2; ++i) {
    if (fdc_send(f, recal, 2, "RECALIBRATE"))
      return 1;
    wait_ms(f, 1000);
    if (fdc_sense(f, &st0, &pcn))
      return 1;
  }
  if (!isa8888_fdc_seek_done(st0) || pcn != 0) {
    FLOG((f, "floppy: RECALIBRATE -> ST0 %02X PCN %02X (want 20 00)", st0, pcn));
    return 1;
  }
  f->curp = 0;
  return 0;
}

static int fdc_seek(isa8888_floppy *f, unsigned head, unsigned pcyl)
{
  uint8_t seek[3], st0 = 0, pcn = 0;
  unsigned d = pcyl > f->curp ? pcyl - f->curp : f->curp - pcyl, ms;
  if (d == 0)
    return 0;
  ++f->st.seeks;
  if (fdc_send(f, seek, isa8888_fdc_cmd_seek(seek, 0, head, pcyl), "SEEK"))
    return 1;
  ms = d * 10u + 60u;
  wait_ms(f, ms > 1000u ? 1000u : ms);
  if (fdc_sense(f, &st0, &pcn))
    return 1;
  if (!isa8888_fdc_seek_done(st0) || pcn != pcyl) {
    FLOG((f, "floppy: SEEK %u -> ST0 %02X PCN %02X", pcyl, st0, pcn));
    return 1;
  }
  f->curp = pcyl;
  wait_ms(f, 25); /* head settle */
  return 0;
}

/* Up, motor on, head on the physical cylinder.  0 = ready, else a code. */
static int ready_at(isa8888_floppy *f, unsigned head, unsigned pcyl)
{
  uint8_t m = 0;
  if (!f->up) {
    if (io_in(f, ISA8888_FDC_REG_MSR, &m))
      return ISA8888_FLOPPY_STOPPED;
    if (m == 0xFF) {
      FLOG((f, "floppy: nothing answers at %04X (cfg60 = E30087F0 not set this boot? run dev_fdc_readid.ps1)",
           (unsigned)(f->base + ISA8888_FDC_REG_MSR)));
      return ISA8888_FLOPPY_FAILED;
    }
    FLOG((f, "floppy: FDC at %04X: reset, CCR %02X (%s), SPECIFY DMA, motor on, recalibrate", (unsigned)f->base,
         f->g->rate_select, f->g->short_name));
    if (fdc_bringup(f) || fdc_recal(f))
      return f->stopped ? ISA8888_FLOPPY_STOPPED : ISA8888_FLOPPY_FAILED;
    f->up = 1;
  } else {
    if (f->rate_pending) {
      if (io_in(f, ISA8888_FDC_REG_MSR, &m) || io_out(f, ISA8888_FDC_REG_CCR, f->g->rate_select))
        return ISA8888_FLOPPY_STOPPED;
      f->rate_pending = 0;
    }
    if (!f->motor) {
      if (io_in(f, ISA8888_FDC_REG_MSR, &m) || io_out(f, ISA8888_FDC_REG_DOR, isa8888_fdc_dor(0, 1, 1)))
        return ISA8888_FLOPPY_STOPPED;
      f->motor = 1;
      wait_ms(f, 1000); /* spin up */
    }
  }
  if (fdc_seek(f, head, pcyl)) {
    if (f->stopped)
      return ISA8888_FLOPPY_STOPPED;
    FLOG((f, "floppy: SEEK to %u failed: recalibrate and try once more", pcyl));
    if (fdc_recal(f) || fdc_seek(f, head, pcyl)) {
      f->up = 0;
      return f->stopped ? ISA8888_FLOPPY_STOPPED : ISA8888_FLOPPY_FAILED;
    }
  }
  return 0;
}

/* ---- one armed transfer (it8888ctl fdc_dma_xfer / fdc_dma_out) ----
   One DMA command on channel 2.  to_isa = 0: READ DATA, `cnt` bytes come
   into `out` (the buffer is filled with A5h first, so a sector the DMA
   never reached shows); to_isa = 1: WRITE DATA or FORMAT TRACK, `cnt` bytes
   of `in` go out.  0 = clean; 1 = FDC or data error, the channel finished
   cleanly (res holds the result); 2 = the FDC never finished and was reset
   (bring it up again); -1 = stop now. */
static int fdc_dma(isa8888_floppy *f, int to_isa, const uint8_t *cmd, int ncmd, const char *what,
                   const uint8_t *in, uint8_t *out, uint32_t cnt, uint8_t *res, int *nres)
{
  uint32_t off, i;
  uint8_t m = 0, fill[512];
  int n = 0, reset = 0, gone = 0, untouched = 0;
  memset(res, 0, 7);
  *nres = 0;
  off = f->be.dma_isa_offset(f->be.ctx, cnt);
  if (off == 0xFFFFFFFFu) {
    FLOG((f, "floppy: no %u bytes inside one 64 KB page of the DMA buffer", (unsigned)cnt));
    return -1;
  }
  if (to_isa) {
    for (i = 0; i < cnt; i += 512u)
      if (f->be.dma_write(f->be.ctx, off + i, in + i, cnt - i < 512u ? cnt - i : 512u) != 0) {
        stop_all(f, "DMA buffer write refused");
        return -1;
      }
  } else {
    memset(fill, 0xA5, sizeof(fill));
    for (i = 0; i < cnt; i += 512u)
      if (f->be.dma_write(f->be.ctx, off + i, fill, cnt - i < 512u ? cnt - i : 512u) != 0) {
        stop_all(f, "DMA buffer write refused");
        return -1;
      }
  }
  /* a card read after the last card write, then off the bus */
  if (io_in(f, ISA8888_FDC_REG_MSR, &m))
    return -1;
  wait_ms(f, 10);
  if ((to_isa ? f->be.ddma_arm_write : f->be.ddma_arm_read)(f->be.ctx, f->ch, off, cnt,
                                                            clock_us(f) + FLOPPY_DEADLINE_US) != 0) {
    stop_all(f, to_isa ? "DDMA arm (RAM->ISA) refused" : "DDMA arm (ISA->RAM) refused");
    return -1;
  }
  if (fdc_send(f, cmd, ncmd, what) == 0) {
    n = fdc_result_dma(f, res, cnt);
    if (n == 7)
      goto finish; /* the last card access was a result read */
  }
  if (f->stopped)
    return -1; /* a slow or refused access: no finish (it8888ctl: the gate decides) */
  FLOG((f, "floppy: %s: no full result (%d bytes): DOR 08 (reset, gate on), MSR read, then the finish", what, n));
  if (io_out(f, ISA8888_FDC_REG_DOR, 0x08) || io_in(f, ISA8888_FDC_REG_MSR, &m))
    return -1;
  f->up = 0;
  f->motor = 0;
  reset = 1;
finish:
  if (f->be.ddma_finish(f->be.ctx, &gone) != 0 || gone) {
    stop_all(f, gone ? "the IT8888 did not answer after the finish" : "DDMA finish refused");
    return -1;
  }
  if (!to_isa) {
    if (f->be.dma_read(f->be.ctx, off, out, cnt) != 0) {
      stop_all(f, "DMA buffer read refused");
      return -1;
    }
    for (i = 0; i < 512u && i < cnt; ++i)
      if (out[cnt - 512u + i] == 0xA5)
        ++untouched;
  }
  *nres = n;
  memcpy(f->lres, res, 7);
  f->nlres = n;
  if (reset)
    return 2;
  if (n == 7 && (res[0] & 0xC0) == 0 && res[1] == 0 && res[2] == 0 && untouched < 512)
    return 0;
  return 1;
}

/* Sectors sec..eot of one track side into out (READ DATA). */
static int fdc_xfer(isa8888_floppy *f, unsigned cyl, unsigned head, unsigned sec, unsigned eot,
                    uint8_t *out, uint8_t *res, int *nres)
{
  uint8_t cmd[9];
  isa8888_fdc_cmd_read_data(cmd, 0, cyl, head, sec, eot, f->g->gap);
  return fdc_dma(f, 0, cmd, 9, "READ DATA", NULL, out, (eot - sec + 1u) * 512u, res, nres);
}

/* ---- the cache and the reads ---- */

static void cache_drop(isa8888_floppy *f)
{
  f->cache_cyl = -1;
  f->cache_head = -1;
  memset(f->cstat, CS_UNKNOWN, sizeof(f->cstat));
}

static int set_geometry(isa8888_floppy *f, const isa8888_fdc_geometry *g)
{
  if (g == f->g)
    return 0;
  if (f->g && g->rate_select != f->g->rate_select)
    f->rate_pending = 1;
  f->g = g;
  cache_drop(f);
  return 1;
}

/* Whole track side into the cache; marks what came in good. */
static int read_track(isa8888_floppy *f, unsigned cyl, unsigned head)
{
  uint8_t res[7];
  int nres = 0, k;
  unsigned spt = f->g->sectors_per_track, s;
  ++f->st.track_reads;
  cache_drop(f);
  f->cache_cyl = (int)cyl;
  f->cache_head = (int)head;
  k = fdc_xfer(f, cyl, head, 1, spt, f->cdata, res, &nres);
  if (k < 0)
    return ISA8888_FLOPPY_STOPPED;
  if (k == 0) {
    for (s = 1; s <= spt; ++s)
      f->cstat[s] = CS_GOOD;
    ++f->st.track_ok;
    return 0;
  }
  if (k == 1 && nres == 7 && res[5] > 1 && res[5] <= spt && res[3] == cyl && res[4] == head) {
    for (s = 1; s < res[5]; ++s)
      f->cstat[s] = CS_GOOD;
    ++f->st.track_partial;
    FLOG((f, "floppy: C%02u H%u: track read stopped at sector %u (ST0 %02X ST1 %02X ST2 %02X); sectors 1-%u kept",
         cyl, head, res[5], res[0], res[1], res[2], res[5] - 1u));
  } else {
    ++f->st.track_failed;
    FLOG((f, "floppy: C%02u H%u: track read failed (%d result bytes, ST0 %02X ST1 %02X ST2 %02X)", cyl, head,
         nres, res[0], res[1], res[2]));
  }
  if (k == 2) {
    int rc = ready_at(f, head, f->g->double_step ? cyl * 2u : cyl);
    if (rc)
      return rc;
  }
  return 0;
}

/* One sector with retries (it8888ctl fdc-image's single-sector loop). */
static int read_one(isa8888_floppy *f, unsigned cyl, unsigned head, unsigned sec)
{
  uint8_t res[7] = {0};
  unsigned t, pcyl = f->g->double_step ? cyl * 2u : cyl;
  int k = 1, nres = 0, rc;
  for (t = 0; t < f->retries; ++t) {
    ++f->st.sector_tries;
    k = fdc_xfer(f, cyl, head, sec, sec, f->one, res, &nres);
    if (k == 0) {
      memcpy(f->cdata + (sec - 1u) * 512u, f->one, 512);
      f->cstat[sec] = CS_GOOD;
      return 0;
    }
    if (k < 0)
      return ISA8888_FLOPPY_STOPPED;
    if (k == 2) {
      if ((rc = ready_at(f, head, pcyl)) != 0)
        return rc;
    } else if (t + 2u == f->retries && f->retries > 1u) {
      /* a CRC retry is another pass under the head; recalibrate only before the last try */
      if (fdc_recal(f))
        return f->stopped ? ISA8888_FLOPPY_STOPPED : ISA8888_FLOPPY_FAILED;
      if ((rc = ready_at(f, head, pcyl)) != 0)
        return rc;
    }
  }
  if (k == 1 && nres == 7 && (res[1] & 0x20)) {
    /* CRC error in the data field: the DMA moved all 512 bytes; keep the last try's */
    memcpy(f->cdata + (sec - 1u) * 512u, f->one, 512);
    f->cstat[sec] = CS_BAD;
    ++f->st.sector_bad;
    FLOG((f, "floppy: C/H/S %u/%u/%u: CRC error on all %u tries", cyl, head, sec, f->retries));
    return ISA8888_FLOPPY_BAD_DATA;
  }
  if (k == 1 && nres == 7 && (res[1] & 0x05)) {
    f->cstat[sec] = CS_MISSING;
    ++f->st.sector_not_found;
    FLOG((f, "floppy: C/H/S %u/%u/%u: not found (ST0 %02X ST1 %02X ST2 %02X)", cyl, head, sec, res[0], res[1], res[2]));
    return ISA8888_FLOPPY_NOT_FOUND;
  }
  FLOG((f, "floppy: C/H/S %u/%u/%u: failed after %u tries (%d result bytes, ST0 %02X ST1 %02X ST2 %02X)", cyl, head,
       sec, f->retries, nres, res[0], res[1], res[2]));
  return ISA8888_FLOPPY_FAILED;
}

static int read_lba(isa8888_floppy *f, uint32_t lba, uint8_t *out512)
{
  uint32_t c32 = 0, h32 = 0, s32 = 0;
  unsigned pcyl;
  int rc;
  if (isa8888_fdc_lba_to_chs(f->g, lba, &c32, &h32, &s32) != 0)
    return ISA8888_FLOPPY_NOT_FOUND;
  if (f->cache_cyl == (int)c32 && f->cache_head == (int)h32 && f->cstat[s32] != CS_UNKNOWN) {
    ++f->st.cache_hits;
    if (f->cstat[s32] == CS_MISSING)
      return ISA8888_FLOPPY_NOT_FOUND;
    memcpy(out512, f->cdata + (s32 - 1u) * 512u, 512);
    return f->cstat[s32] == CS_GOOD ? ISA8888_FLOPPY_OK : ISA8888_FLOPPY_BAD_DATA;
  }
  pcyl = f->g->double_step ? c32 * 2u : c32;
  if ((rc = ready_at(f, h32, pcyl)) != 0)
    return rc;
  if (f->cache_cyl != (int)c32 || f->cache_head != (int)h32)
    if ((rc = read_track(f, c32, h32)) != 0)
      return rc;
  if (f->cstat[s32] == CS_UNKNOWN)
    rc = read_one(f, c32, h32, s32);
  if (rc == ISA8888_FLOPPY_OK || rc == ISA8888_FLOPPY_BAD_DATA)
    memcpy(out512, f->cdata + (s32 - 1u) * 512u, 512);
  return rc;
}

/* ---- writing (it8888ctl fdc-write-test / fdc-write-image) ---- */

static unsigned pcyl_of(const isa8888_floppy *f, unsigned cyl) { return f->g->double_step ? cyl * 2u : cyl; }

/* Up and on the cylinder for a write: a write fixes the geometry (no more
   rate guessing) and drops the cached track. */
static int write_prep(isa8888_floppy *f, unsigned cyl, unsigned head)
{
  if (f->stopped)
    return ISA8888_FLOPPY_STOPPED;
  if (cyl >= f->g->cylinders || head >= f->g->heads)
    return ISA8888_FLOPPY_BAD_ARG;
  if (!f->be.ddma_arm_write) {
    FLOG((f, "floppy: this backend cannot write (no RAM->ISA floppy arm)"));
    return ISA8888_FLOPPY_FAILED;
  }
  f->autogeom = 0;
  f->last_use_us = clock_us(f);
  if (f->cache_cyl == (int)cyl && f->cache_head == (int)head)
    cache_drop(f);
  return ready_at(f, head, pcyl_of(f, cyl));
}

static int dma_code(isa8888_floppy *f, int k)
{
  if (k < 0)
    return ISA8888_FLOPPY_STOPPED;
  if (k == 0)
    return ISA8888_FLOPPY_OK;
  if (k == 2)
    return ISA8888_FLOPPY_FAILED;
  if (f->nlres == 7 && (f->lres[1] & ISA8888_FDC_ST1_NOT_WRITABLE))
    return ISA8888_FLOPPY_PROTECTED;
  if (f->nlres == 7 && (f->lres[1] & 0x05))
    return ISA8888_FLOPPY_NOT_FOUND;
  if (f->nlres == 7 && (f->lres[1] & 0x20))
    return ISA8888_FLOPPY_BAD_DATA;
  return ISA8888_FLOPPY_FAILED;
}

int isa8888_floppy_check_writable(isa8888_floppy *f)
{
  uint8_t c[2], st3 = 0;
  int rc;
  if (!f)
    return ISA8888_FLOPPY_BAD_ARG;
  if (f->stopped)
    return ISA8888_FLOPPY_STOPPED;
  if ((rc = ready_at(f, 0, f->curp)) != 0)
    return rc;
  isa8888_fdc_cmd_sense_drive(c, 0, 0);
  if (fdc_send(f, c, 2, "SENSE DRIVE STATUS") || fdc_result(f, &st3, 1, 500) != 1)
    return f->stopped ? ISA8888_FLOPPY_STOPPED : ISA8888_FLOPPY_FAILED;
  FLOG((f, "floppy: SENSE DRIVE STATUS -> ST3 %02X%s", st3, (st3 & ISA8888_FDC_ST3_WRITE_PROTECT) ? " (write protected)" : ""));
  return (st3 & ISA8888_FDC_ST3_WRITE_PROTECT) ? ISA8888_FLOPPY_PROTECTED : ISA8888_FLOPPY_OK;
}

int isa8888_floppy_read_id(isa8888_floppy *f, unsigned cyl, unsigned head, uint8_t chrn[4])
{
  uint8_t c[2], r[7];
  int rc, n;
  if (!f || !chrn)
    return ISA8888_FLOPPY_BAD_ARG;
  if (f->stopped)
    return ISA8888_FLOPPY_STOPPED;
  if (cyl >= f->g->cylinders || head >= f->g->heads)
    return ISA8888_FLOPPY_BAD_ARG;
  f->last_use_us = clock_us(f);
  if ((rc = ready_at(f, head, pcyl_of(f, cyl))) != 0)
    return rc;
  isa8888_fdc_cmd_read_id(c, 0, head);
  memset(r, 0, sizeof(r));
  if (fdc_send(f, c, 2, "READ ID"))
    return f->stopped ? ISA8888_FLOPPY_STOPPED : ISA8888_FLOPPY_FAILED;
  n = fdc_result(f, r, 7, 1500);
  memcpy(f->lres, r, 7);
  f->nlres = n;
  if (n != 7)
    return f->stopped ? ISA8888_FLOPPY_STOPPED : ISA8888_FLOPPY_FAILED;
  memcpy(chrn, r + 3, 4);
  if ((r[0] & 0xC0) == 0)
    return ISA8888_FLOPPY_OK;
  return (r[1] & 0x01) ? ISA8888_FLOPPY_NOT_FOUND : ISA8888_FLOPPY_FAILED;
}

int isa8888_floppy_format_track(isa8888_floppy *f, unsigned cyl, unsigned head)
{
  uint8_t cmd[6], ids[FLOPPY_MAX_SPT * 4u], res[7];
  int rc, nres = 0;
  unsigned spt;
  if (!f)
    return ISA8888_FLOPPY_BAD_ARG;
  if ((rc = write_prep(f, cyl, head)) != 0)
    return rc;
  spt = f->g->sectors_per_track;
  isa8888_fdc_format_ids(ids, cyl, head, spt);
  isa8888_fdc_cmd_format_track(cmd, 0, head, spt, f->g->format_gap, ISA8888_FDC_FORMAT_FILL);
  ++f->st.formats;
  rc = dma_code(f, fdc_dma(f, 1, cmd, 6, "FORMAT TRACK", ids, NULL, spt * 4u, res, &nres));
  if (rc != ISA8888_FLOPPY_OK && rc != ISA8888_FLOPPY_STOPPED)
    FLOG((f, "floppy: C%02u H%u: FORMAT failed (ST0 %02X ST1 %02X ST2 %02X)", cyl, head, res[0], res[1], res[2]));
  return rc;
}

int isa8888_floppy_write_track(isa8888_floppy *f, unsigned cyl, unsigned head, const uint8_t *data)
{
  uint8_t cmd[9], res[7];
  int rc, nres = 0;
  unsigned spt;
  if (!f || !data)
    return ISA8888_FLOPPY_BAD_ARG;
  if ((rc = write_prep(f, cyl, head)) != 0)
    return rc;
  spt = f->g->sectors_per_track;
  isa8888_fdc_cmd_write_data(cmd, 0, cyl, head, 1, spt, f->g->gap);
  ++f->st.track_writes;
  rc = dma_code(f, fdc_dma(f, 1, cmd, 9, "WRITE DATA", data, NULL, spt * 512u, res, &nres));
  if (rc != ISA8888_FLOPPY_OK && rc != ISA8888_FLOPPY_STOPPED)
    FLOG((f, "floppy: C%02u H%u: WRITE failed at R %u (ST0 %02X ST1 %02X ST2 %02X)%s", cyl, head, res[5], res[0], res[1],
         res[2], (res[1] & 0x02) ? " write protected" : (res[1] & 0x10) ? " underrun" : (res[1] & 0x04) ? " sector not found" : ""));
  return rc;
}

int isa8888_floppy_write_sectors(isa8888_floppy *f, unsigned cyl, unsigned head, unsigned sec, unsigned count,
                                 const uint8_t *data)
{
  uint8_t cmd[9], res[7], id[4];
  int rc, nres = 0;
  unsigned moved;
  if (!f || !data || sec == 0 || count == 0 || sec + count - 1u > f->g->sectors_per_track)
    return ISA8888_FLOPPY_BAD_ARG;
  if (f->stopped)
    return ISA8888_FLOPPY_STOPPED;
  moved = !f->up || !f->motor || f->curp != pcyl_of(f, cyl);
  if ((rc = write_prep(f, cyl, head)) != 0)
    return rc;
  if (moved) {
    if ((rc = isa8888_floppy_read_id(f, cyl, head, id)) != 0)
      return rc;
    if (id[0] != cyl || id[1] != head || id[2] > f->g->sectors_per_track || id[3] != 2)
      return ISA8888_FLOPPY_NOT_FOUND;
  }
  isa8888_fdc_cmd_write_data(cmd, 0, cyl, head, sec, sec + count - 1u, f->g->gap);
  rc = dma_code(f, fdc_dma(f, 1, cmd, 9, "WRITE DATA", data, NULL, (uint32_t)count * 512u, res, &nres));
  if (rc != ISA8888_FLOPPY_OK && rc != ISA8888_FLOPPY_STOPPED)
    FLOG((f, "floppy: C%02u H%u: WRITE of sectors %u-%u failed at R %u (ST0 %02X ST1 %02X ST2 %02X)", cyl, head, sec,
         sec + count - 1u, res[5], res[0], res[1], res[2]));
  f->last_use_us = clock_us(f);
  return rc;
}

int isa8888_floppy_check_disk(isa8888_floppy *f)
{
  uint8_t c[2], r[7];
  int rc;
  if (!f)
    return ISA8888_FLOPPY_BAD_ARG;
  if (f->stopped)
    return ISA8888_FLOPPY_STOPPED;
  if (f->up && f->motor)
    return ISA8888_FLOPPY_OK;
  f->last_use_us = clock_us(f);
  if ((rc = ready_at(f, 0, f->curp)) != 0)
    return rc;
  isa8888_fdc_cmd_read_id(c, 0, 0);
  if (fdc_send(f, c, 2, "READ ID") == 0 && fdc_result(f, r, 7, 1500) == 7)
    return ISA8888_FLOPPY_OK;
  if (f->stopped)
    return ISA8888_FLOPPY_STOPPED;
  /* no index hole came by and the FDC still waits for one: reset, motor off */
  f->up = 0;
  f->motor = 0;
  if (io_out(f, ISA8888_FDC_REG_DOR, 0x08) || io_in(f, ISA8888_FDC_REG_MSR, r))
    return ISA8888_FLOPPY_STOPPED;
  return ISA8888_FLOPPY_FAILED;
}

int isa8888_floppy_set_layout(isa8888_floppy *f, const char *geometry)
{
  const isa8888_fdc_geometry *g = f ? isa8888_fdc_geometry_by_name(geometry) : NULL;
  if (!g || g->sectors_per_track > FLOPPY_MAX_SPT)
    return 0;
  f->autogeom = 0;
  set_geometry(f, g);
  return 1;
}

int isa8888_floppy_read_track(isa8888_floppy *f, unsigned cyl, unsigned head, uint8_t *out)
{
  uint8_t res[7];
  int rc, nres = 0;
  if (!f || !out)
    return ISA8888_FLOPPY_BAD_ARG;
  if (f->stopped)
    return ISA8888_FLOPPY_STOPPED;
  if (cyl >= f->g->cylinders || head >= f->g->heads)
    return ISA8888_FLOPPY_BAD_ARG;
  f->last_use_us = clock_us(f);
  if ((rc = ready_at(f, head, pcyl_of(f, cyl))) != 0)
    return rc;
  ++f->st.track_reads;
  return dma_code(f, fdc_xfer(f, cyl, head, 1, f->g->sectors_per_track, out, res, &nres));
}

#ifndef ISA8888_FLOPPY_SMALL
int isa8888_floppy_put_track(isa8888_floppy *f, unsigned cyl, unsigned head, const uint8_t *data, unsigned flags,
                             unsigned tries, unsigned *passes)
{
  unsigned t, spt, i;
  int rc = ISA8888_FLOPPY_FAILED;
  if (passes)
    *passes = 0;
  if (!f || !data)
    return ISA8888_FLOPPY_BAD_ARG;
  if (tries < 1u)
    tries = 1u;
  if (tries > 10u)
    tries = 10u;
  spt = f->g->sectors_per_track;
  for (t = 0; t < tries; ++t) {
    if (passes)
      *passes = t + 1u;
    if (t) {
      /* it8888ctl fdc-write-image: after an FDC that never finished it is
         brought up again (ready_at does that); a recalibrate before the
         last try */
      if (f->up && t + 1u == tries && tries > 1u)
        if (fdc_recal(f))
          return f->stopped ? ISA8888_FLOPPY_STOPPED : ISA8888_FLOPPY_FAILED;
    }
    if (flags & ISA8888_FLOPPY_PUT_FORMAT) {
      rc = isa8888_floppy_format_track(f, cyl, head);
      if (rc == ISA8888_FLOPPY_STOPPED || rc == ISA8888_FLOPPY_PROTECTED || rc == ISA8888_FLOPPY_BAD_ARG)
        return rc;
      if (rc != ISA8888_FLOPPY_OK)
        continue;
    }
    rc = isa8888_floppy_write_track(f, cyl, head, data);
    if (rc == ISA8888_FLOPPY_STOPPED || rc == ISA8888_FLOPPY_PROTECTED || rc == ISA8888_FLOPPY_BAD_ARG)
      return rc;
    if (rc != ISA8888_FLOPPY_OK)
      continue;
    if (!(flags & ISA8888_FLOPPY_PUT_VERIFY))
      return ISA8888_FLOPPY_OK;
    rc = isa8888_floppy_read_track(f, cyl, head, f->back);
    if (rc == ISA8888_FLOPPY_STOPPED)
      return rc;
    if (rc != ISA8888_FLOPPY_OK) {
      FLOG((f, "floppy: C%02u H%u: read back failed at R %u (ST0 %02X ST1 %02X ST2 %02X)", cyl, head, f->lres[5], f->lres[0],
           f->lres[1], f->lres[2]));
      rc = ISA8888_FLOPPY_VERIFY;
      continue;
    }
    for (i = 0; i < spt * 512u; ++i)
      if (f->back[i] != data[i])
        break;
    if (i == spt * 512u)
      return ISA8888_FLOPPY_OK;
    FLOG((f, "floppy: C%02u H%u: read back differs at sector %u offset %u", cyl, head, i / 512u + 1u, i % 512u));
    rc = ISA8888_FLOPPY_VERIFY;
  }
  return rc;
}

#endif

void isa8888_floppy_last_result(const isa8888_floppy *f, uint8_t res[7], int *n)
{
  if (!f)
    return;
  if (res)
    memcpy(res, f->lres, 7);
  if (n)
    *n = f->nlres;
}

/* ---- public ---- */

isa8888_floppy *isa8888_floppy_create(const isa8888_backend *be, const isa8888_floppy_opts *o,
                                      char *err, size_t errlen)
{
  isa8888_floppy *f;
  const isa8888_fdc_geometry *g = NULL;
  const char *gn = (o && o->geometry && o->geometry[0]) ? o->geometry : "auto";
  int autog = 0;
  if (!be || !be->port_read || !be->port_write || !be->now_us || !be->sleep_ms || !be->dma_buf_size ||
      !be->dma_write || !be->dma_read || !be->dma_isa_offset || !be->ddma_arm_read || !be->ddma_finish) {
    FERR((err, errlen, "this backend cannot read a floppy (no ISA->RAM DDMA): it8888vdma driver or backend too old"));
    return NULL;
  }
  if (!strcmp(gn, "auto")) {
    autog = 1;
    g = isa8888_fdc_geometry_by_name("360k");
  } else {
    g = isa8888_fdc_geometry_by_name(gn);
  }
  if (!g || g->sectors_per_track > FLOPPY_MAX_SPT || g->bytes_per_sector != 512u) {
    FERR((err, errlen, "floppy geometry '%s' unknown (auto, 360k, 360k-250, 320k, 320k-250, 1200k)", gn));
    return NULL;
  }
  if (be->dma_buf_size(be->ctx) < FLOPPY_MAX_SPT * 512u) {
    FERR((err, errlen, "no DMA buffer below 16 MB for a floppy track"));
    return NULL;
  }
  f = (isa8888_floppy *)ISA8888_FLOPPY_ALLOC(sizeof(*f));
  if (!f) {
    FERR((err, errlen, "out of memory"));
    return NULL;
  }
  f->be = *be;
  if (o)
    f->o = *o;
  f->o.geometry = NULL; /* the caller's string is not kept */
  f->g = g;
  f->autogeom = autog;
  f->auto_cfg = autog;
  f->base = (o && o->base) ? o->base : 0x87F0u;
  f->ch = (o && o->dma_channel) ? o->dma_channel : 2u;
  f->retries = (o && o->retries) ? o->retries : 5u;
  if (f->retries > 50u)
    f->retries = 50u;
  f->slow_us = (o && o->slow_us) ? o->slow_us : FLOPPY_SLOW_US;
  f->motor_off_ms = (o && o->motor_off_ms) ? o->motor_off_ms : 3000u;
  if (f->base < 0x8000u || f->base > 0xFFF8u || ((f->base & 0xFFFu) >= 0x378u && (f->base & 0xFFFu) <= 0x3FFu)) {
    FERR((err, errlen, "floppy base %04X must be in 8000-FFF8 and clear of the IT8888 DDMA registers (380-3FF in its block)",
             (unsigned)f->base));
    ISA8888_FLOPPY_FREE(f);
    return NULL;
  }
  if (f->ch != 2u) {
    FERR((err, errlen, "floppy DMA channel must be 2"));
    ISA8888_FLOPPY_FREE(f);
    return NULL;
  }
  cache_drop(f);
  return f;
}

int isa8888_floppy_read(isa8888_floppy *f, uint32_t lba, uint8_t *out512)
{
  int rc;
  if (!f || !out512)
    return ISA8888_FLOPPY_BAD_ARG;
  if (f->stopped)
    return ISA8888_FLOPPY_STOPPED;
  ++f->st.sector_reads;
  f->last_use_us = clock_us(f);
  if (f->autogeom && lba == 0 && f->g->id == ISA8888_FDC_GEOM_360K) {
    /* the 360K guess: one single-sector try after the track read, so a
       1.2 MB disk (no headers at 300 kbps, about 0.4 s a try) is found
       quickly; a 360K boot sector that fails for another reason gets the
       full retries */
    unsigned keep = f->retries;
    f->retries = 1;
    rc = read_lba(f, lba, out512);
    f->retries = keep;
    if ((rc == ISA8888_FLOPPY_BAD_DATA || rc == ISA8888_FLOPPY_FAILED) && !f->stopped) {
      cache_drop(f);
      rc = read_lba(f, lba, out512);
    }
  } else {
    rc = read_lba(f, lba, out512);
  }
  if (rc == ISA8888_FLOPPY_NOT_FOUND && f->autogeom && lba == 0 && f->g->id == ISA8888_FDC_GEOM_360K &&
      !f->stopped) {
    FLOG((f, "floppy: no 360K sector headers at 300 kbps: trying 1.2 MB (500 kbps)"));
    set_geometry(f, isa8888_fdc_geometry_by_name("1200k"));
    rc = read_lba(f, lba, out512);
    if (rc == ISA8888_FLOPPY_NOT_FOUND && !f->stopped)
      set_geometry(f, isa8888_fdc_geometry_by_name("360k"));
  }
  if (rc == ISA8888_FLOPPY_OK && lba == 0)
    f->autogeom = 0; /* the disk answered: keep this rate */
  f->last_use_us = clock_us(f);
  return rc;
}

int isa8888_floppy_cached(const isa8888_floppy *f, uint32_t lba)
{
  uint32_t c = 0, h = 0, s = 0;
  if (!f)
    return 0;
  if (isa8888_fdc_lba_to_chs(f->g, lba, &c, &h, &s) != 0)
    return 1;
  return f->cache_cyl == (int)c && f->cache_head == (int)h && f->cstat[s] != CS_UNKNOWN;
}

void isa8888_floppy_poll(isa8888_floppy *f)
{
  uint8_t m = 0;
  if (!f || f->stopped || !f->motor)
    return;
  if (clock_us(f) - f->last_use_us < (uint64_t)f->motor_off_ms * 1000u)
    return;
  /* motor off, gate stays on; the next read spins up and reads the disk fresh */
  if (io_in(f, ISA8888_FDC_REG_MSR, &m) == 0 && io_out(f, ISA8888_FDC_REG_DOR, isa8888_fdc_dor(0, 0, 1)) == 0 &&
      io_in(f, ISA8888_FDC_REG_MSR, &m) == 0) { /* a read after the write */
    f->motor = 0;
    ++f->st.motor_offs;
  }
  cache_drop(f);
}

void isa8888_floppy_flush(isa8888_floppy *f)
{
  if (!f)
    return;
  cache_drop(f);
  if (f->auto_cfg) {
    f->autogeom = 1;
    set_geometry(f, isa8888_fdc_geometry_by_name("360k"));
  }
}

void isa8888_floppy_destroy(isa8888_floppy *f)
{
  uint8_t m = 0;
  if (!f)
    return;
  if (!f->stopped && f->motor)
    if (io_in(f, ISA8888_FDC_REG_MSR, &m) == 0 && io_out(f, ISA8888_FDC_REG_DOR, isa8888_fdc_dor(0, 0, 1)) == 0)
      io_in(f, ISA8888_FDC_REG_MSR, &m); /* a read after the write */
  ISA8888_FLOPPY_FREE(f);
}

const isa8888_fdc_geometry *isa8888_floppy_geometry(const isa8888_floppy *f) { return f ? f->g : NULL; }

int isa8888_floppy_adopt_bpb(isa8888_floppy *f, const uint8_t *b)
{
  unsigned bps, bspt, bhd, btot;
  const isa8888_fdc_geometry *m;
  if (!f || !b)
    return 0;
  bps = b[11] | (unsigned)b[12] << 8;
  bspt = b[24] | (unsigned)b[25] << 8;
  bhd = b[26] | (unsigned)b[27] << 8;
  btot = b[19] | (unsigned)b[20] << 8;
  if (bps != 512u || bspt < 8u || bspt > FLOPPY_MAX_SPT || bhd < 1u || bhd > 2u || btot < 320u || btot > 2880u)
    return 0; /* no usable BPB (DOS 1.x, not a DOS disk): keep the geometry */
  if (bspt == f->g->sectors_per_track && bhd == f->g->heads && btot == isa8888_fdc_total_sectors(f->g))
    return 0;
  m = isa8888_fdc_geometry_match(bspt, bhd, btot);
  if (m && m->rate_select != f->g->rate_select && m->sectors_per_track == 8u) {
    /* 320K at the rate we read the boot sector with */
    const isa8888_fdc_geometry *alt = isa8888_fdc_geometry_by_name(f->g->rate_select == 0x02 ? "320k-250" : "320k");
    if (alt) m = alt;
  }
  if (!m || m->rate_select != f->g->rate_select) {
    FLOG((f, "floppy: the boot sector says %u sectors/track, %u heads, %u sectors: no layout at %u kbps for that; keeping %s",
         bspt, bhd, btot, f->g->data_rate_kbps, f->g->short_name));
    return 0;
  }
  FLOG((f, "floppy: the boot sector says %u sectors/track, %u heads, %u sectors: reading the disk as %s", bspt, bhd,
       btot, m->short_name));
  return set_geometry(f, m);
}

int isa8888_floppy_stopped(const isa8888_floppy *f) { return f ? f->stopped : 1; }

void isa8888_floppy_get_stats(const isa8888_floppy *f, isa8888_floppy_stats *st)
{
  if (f && st)
    *st = f->st;
}
