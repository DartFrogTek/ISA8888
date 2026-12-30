/* SPDX-License-Identifier: MIT */
/* Simulated FDC + 1.2 MB drive behind the backend interface (see the header). */
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L /* clock_gettime, usleep under -std=c99 */
#endif
#include "isa8888_fdc_sim.h"
#include "../../include/isa8888/fdc.h"

#include "isa8888_crt.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <time.h>
#endif

#define FS_BUF      65536u
#define FS_MAXFAULT 64u
#define FS_PCYLS    80u     /* physical cylinders of the 1.2 MB drive */

typedef struct fs_ctx {
  isa8888_fdc_sim_opts o;
  isa8888_fdc_sim_stats st;
  uint16_t base;
  uint64_t vclock, t0;
  uint32_t accesses;
  /* the disk */
  uint8_t *img;
  const isa8888_fdc_geometry *g;
  isa8888_fdc_sim_fault faults[FS_MAXFAULT];
  unsigned fault_hits[FS_MAXFAULT];
  unsigned nfaults;
  /* the FDC */
  uint8_t dor, ccr;
  int specified;
  unsigned pcn;
  unsigned pending_ints;     /* after a reset: four SENSE INTERRUPTs (drives 0-3) */
  int int_valid;
  uint8_t int_st0;
  int ejected, stuck;        /* no disk; a command waits for an index hole that never comes */
  uint8_t cmd[9];
  unsigned ncmd, need;
  uint8_t res[7];
  unsigned nres, rpos;
  /* host DMA buffer and channel 2 */
  uint8_t hbuf[FS_BUF];
  int armed, arm_to_isa;
  uint32_t arm_off, arm_count;
  int since_arm_ok;          /* only MSR reads since the arm so far */
  int last_was_result;
  /* the PicoGUS (gus_base) and channel 1 */
  uint8_t g_al_cmd, g_tctl, g_dctl, g_tcount[2]; /* 2x8h echo, regs 45h and 41h, timer counts */
  int g_ton[2], g_tirq[2], g_dirq, g_dirq_done;
  uint64_t g_tnext[2];
  uint8_t g_voice;           /* 3x2h */
  uint16_t g_vreg[32][16];   /* registers 00h-0Dh of each voice, read back at 80h-8Dh */
  uint8_t *dram;
  struct {                   /* the voice's last volume ramp */
    uint64_t t0;
    uint32_t us;             /* how long it takes */
    uint16_t from, to;       /* volume, 12 bits */
    uint8_t on, irq;         /* going; done and asking */
  } g_ramp[32];
  uint8_t g_nv;              /* active voices */
  uint8_t g_reg, g_lo;
  uint16_t g_dma;            /* 42h */
  uint32_t g_addr;           /* 43h, 44h */
  uint32_t g_reads;          /* DRAM data port reads */
  int g_run;                 /* 41h bit 0 written: transfer going or done */
  uint64_t g_done;           /* its TC time */
  int armed1, last_was_read;
  uint32_t arm1_count;
  uint64_t busy_until;       /* READ DATA in its execution phase until then */       /* the last card access was a FIFO result read or an MSR read */
} fs_ctx;

static void rule_break(fs_ctx *s, const char *what)
{
  if (!s->st.rule_breaks)
    snprintf(s->st.first_break, sizeof(s->st.first_break), "%s", what);
  ++s->st.rule_breaks;
}

/* ---- clock ---- */

static uint64_t real_us(void)
{
#ifdef _WIN32
  LARGE_INTEGER q, f;
  QueryPerformanceCounter(&q);
  QueryPerformanceFrequency(&f);
  return (uint64_t)((double)q.QuadPart * 1000000.0 / (double)f.QuadPart);
#else
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u;
#endif
}

static uint64_t fs_now(void *c)
{
  fs_ctx *s = (fs_ctx *)c;
  return s->o.real_time ? real_us() - s->t0 + s->vclock : s->vclock;
}

static void fs_sleep(void *c, uint32_t ms)
{
  fs_ctx *s = (fs_ctx *)c;
  if (!s->o.real_time) {
    s->vclock += (uint64_t)ms * 1000u;
    return;
  }
#ifdef _WIN32
  Sleep(ms);
#else
  {
    struct timespec ts;
    ts.tv_sec = (time_t)(ms / 1000u);
    ts.tv_nsec = (long)(ms % 1000u) * 1000000L;
    nanosleep(&ts, NULL);
  }
#endif
}

/* One port access: 2 us, or 25 ms for the injected slow one. */
static int fs_access(fs_ctx *s)
{
  if (s->st.stopped) {
    ++s->st.accesses_after_stop;
    return -1;
  }
  ++s->accesses;
  if (s->o.slow_at && s->accesses == s->o.slow_at)
    s->vclock += 25000u;
  else if (!s->o.real_time)
    s->vclock += 2u;
  return 0;
}

/* ---- the disk ---- */

static int fault_of(fs_ctx *s, uint32_t lba, unsigned *idx)
{
  unsigned i;
  for (i = 0; i < s->nfaults; ++i)
    if (s->faults[i].lba == lba) {
      *idx = i;
      return (int)s->faults[i].kind;
    }
  return 0;
}

/* Sector header (cyl, head, sec) under the head at the current rate?
   -1 = no headers on this track at all (wrong rate, odd step, no disk),
   0 = no such sector, 1 = there. */
static int header_at(fs_ctx *s, unsigned cyl, unsigned head, unsigned sec, uint32_t *lba)
{
  unsigned idcyl;
  if (!s->img || s->ccr != s->g->rate_select || !(s->dor & 0x10))
    return -1;
  if (s->g->double_step) {
    if (s->pcn & 1u)
      return -1;
    idcyl = s->pcn / 2u;
  } else {
    idcyl = s->pcn;
  }
  if (idcyl >= s->g->cylinders || head >= s->g->heads)
    return -1;
  if (cyl != idcyl || sec < 1u || sec > s->g->sectors_per_track)
    return 0;
  *lba = isa8888_fdc_chs_to_lba(s->g, cyl, head, sec);
  {
    unsigned fi;
    if (fault_of(s, *lba, &fi) == (int)ISA8888_FDC_SIM_MISSING)
      return 0;
  }
  return 1;
}

static int load_disk(fs_ctx *s, const char *image, const uint8_t *data, uint32_t len, const char *geometry,
                     char *err, size_t errlen)
{
  uint8_t *buf = NULL;
  uint32_t n = 0;
  const isa8888_fdc_geometry *g;
  if (image && image[0]) {
    FILE *f = isa8888_fopen(image, "rb");
    long sz;
    if (!f) {
      snprintf(err, errlen, "fdc sim: cannot open image '%s'", image);
      return -1;
    }
    fseek(f, 0, SEEK_END);
    sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0 || sz > 2000000L) {
      fclose(f);
      snprintf(err, errlen, "fdc sim: image '%s' has a size no floppy has", image);
      return -1;
    }
    n = (uint32_t)sz;
    buf = (uint8_t *)malloc(n);
    if (!buf || fread(buf, 1, n, f) != n) {
      fclose(f);
      free(buf);
      snprintf(err, errlen, "fdc sim: cannot read image '%s'", image);
      return -1;
    }
    fclose(f);
  } else if (data && len) {
    n = len;
    buf = (uint8_t *)malloc(n);
    if (!buf) {
      snprintf(err, errlen, "fdc sim: out of memory");
      return -1;
    }
    memcpy(buf, data, n);
  } else {
    snprintf(err, errlen, "fdc sim: no disk image (fdc image = <file>)");
    return -1;
  }
  if (geometry && geometry[0] && strcmp(geometry, "auto") != 0)
    g = isa8888_fdc_geometry_by_name(geometry);
  else
    g = n == 368640u ? isa8888_fdc_geometry_by_name("360k")
      : n == 1228800u ? isa8888_fdc_geometry_by_name("1200k")
      : n == 327680u ? isa8888_fdc_geometry_by_name("320k") : NULL;
  if (!g || n < isa8888_fdc_total_sectors(g) * 512u) {
    free(buf);
    snprintf(err, errlen, "fdc sim: a %u-byte image is no 360k, 320k or 1200k disk", (unsigned)n);
    return -1;
  }
  free(s->img);
  s->img = buf;
  s->g = g;
  return 0;
}

/* ---- the FDC ---- */

static unsigned cmd_len(uint8_t c)
{
  switch (c & 0x1Fu) {
  case 0x03: return 3;   /* SPECIFY */
  case 0x08: return 1;   /* SENSE INTERRUPT */
  case 0x07: return 2;   /* RECALIBRATE */
  case 0x0F: return 3;   /* SEEK */
  case 0x0A: return 2;   /* READ ID */
  case 0x06: return 9;   /* READ DATA */
  case 0x05: return 9;   /* WRITE DATA */
  case 0x0D: return 6;   /* FORMAT TRACK */
  case 0x04: return 2;   /* SENSE DRIVE STATUS */
  default:   return 1;   /* invalid: one byte, result 80h */
  }
}

static void result(fs_ctx *s, const uint8_t *r, unsigned n)
{
  memcpy(s->res, r, n);
  s->nres = n;
  s->rpos = 0;
}

static void do_read_data(fs_ctx *s)
{
  unsigned head = (s->cmd[1] >> 2) & 1u, cyl = s->cmd[2], sec = s->cmd[4], eot = s->cmd[6];
  uint8_t r[7];
  uint32_t lba = 0, moved = 0;
  uint8_t st0 = (uint8_t)(head << 2), st1 = 0, st2 = 0;
  ++s->st.read_datas;
  if (!s->armed || s->arm_to_isa || !(s->dor & 0x08)) {
    /* no DMA (or the gate is off): the FDC waits for DACK forever; the
       core's result wait times out and it resets */
    rule_break(s, !s->armed ? "READ DATA with no channel armed" : s->arm_to_isa ? "READ DATA with the channel armed RAM->ISA"
                                                                               : "READ DATA with the DOR gate off");
    s->nres = 0;
    return;
  }
  for (;;) {
    int h = header_at(s, cyl, head, sec, &lba);
    unsigned fi = 0;
    if (h < 0) {
      st0 |= 0x40; st1 |= 0x01; /* missing address mark */
      ++s->st.not_found;
      break;
    }
    if (h == 0) {
      st0 |= 0x40; st1 |= 0x04; /* no data: sector not found */
      ++s->st.not_found;
      break;
    }
    if (moved + 512u > s->arm_count) {
      st0 |= 0x40; st1 |= 0x10; /* overrun: the channel ran out */
      break;
    }
    memcpy(s->hbuf + s->arm_off + moved, s->img + lba * 512u, 512);
    moved += 512u;
    ++s->st.sectors_moved;
    if (fault_of(s, lba, &fi) == (int)ISA8888_FDC_SIM_CRC &&
        (s->faults[fi].tries == 0 || s->fault_hits[fi] < s->faults[fi].tries)) {
      ++s->fault_hits[fi];
      s->hbuf[s->arm_off + moved - 1u] ^= 0x5A; /* a real CRC error: bytes are off */
      st0 |= 0x40; st1 |= 0x20; st2 |= 0x20;
      ++s->st.crc_errors;
      break;
    }
    if (moved == s->arm_count) {
      /* terminal count: normal end */
      if (sec == eot) { ++cyl; sec = 1; } else { ++sec; }
      break;
    }
    if (sec == eot) {
      /* end of track before TC: the PC FDC reports "end of cylinder" */
      st0 |= 0x40; st1 |= 0x80;
      ++cyl; sec = 1;
      break;
    }
    ++sec;
  }
  r[0] = st0; r[1] = st1; r[2] = st2;
  r[3] = (uint8_t)cyl; r[4] = (uint8_t)head; r[5] = (uint8_t)sec; r[6] = 2;
  /* busy (MSR CB, no RQM) for the half turn to the first sector and then
     about 20 ms a sector: the core polls MSR meanwhile */
  s->busy_until = fs_now(s) + 100000u + 20000u * (moved / 512u);
  result(s, r, 7);
}

/* WRITE DATA: sectors from the host buffer onto the disk, as READ DATA. */
static void do_write_data(fs_ctx *s)
{
  unsigned head = (s->cmd[1] >> 2) & 1u, cyl = s->cmd[2], sec = s->cmd[4], eot = s->cmd[6];
  uint8_t r[7];
  uint32_t lba = 0, moved = 0;
  uint8_t st0 = (uint8_t)(head << 2), st1 = 0, st2 = 0;
  ++s->st.write_datas;
  if (!s->armed || !s->arm_to_isa || !(s->dor & 0x08)) {
    rule_break(s, !s->armed ? "WRITE DATA with no channel armed" : !s->arm_to_isa ? "WRITE DATA with the channel armed ISA->RAM"
                                                                                  : "WRITE DATA with the DOR gate off");
    s->nres = 0;
    return;
  }
  if (s->o.write_protect) {
    st0 |= 0x40; st1 |= 0x02; /* not writable */
  } else {
    for (;;) {
      int h = header_at(s, cyl, head, sec, &lba);
      if (h < 0) { st0 |= 0x40; st1 |= 0x01; ++s->st.not_found; break; }
      if (h == 0) { st0 |= 0x40; st1 |= 0x04; ++s->st.not_found; break; }
      if (moved + 512u > s->arm_count) { st0 |= 0x40; st1 |= 0x10; break; }
      memcpy(s->img + lba * 512u, s->hbuf + s->arm_off + moved, 512);
      moved += 512u;
      ++s->st.sectors_written;
      if (moved == s->arm_count) { if (sec == eot) { ++cyl; sec = 1; } else { ++sec; } break; }
      if (sec == eot) { st0 |= 0x40; st1 |= 0x80; ++cyl; sec = 1; break; }
      ++sec;
    }
  }
  r[0] = st0; r[1] = st1; r[2] = st2;
  r[3] = (uint8_t)cyl; r[4] = (uint8_t)head; r[5] = (uint8_t)sec; r[6] = 2;
  s->busy_until = fs_now(s) + 100000u + 20000u * (moved / 512u);
  result(s, r, 7);
}

/* FORMAT TRACK: the ID table (spt * 4 bytes) from the host buffer; the
   track's sectors become the fill byte.  Missing-sector faults on the track
   are healed (a fresh format writes new headers). */
static void do_format(fs_ctx *s)
{
  unsigned head = (s->cmd[1] >> 2) & 1u, n = s->cmd[3], i;
  uint8_t r[7], fill = s->cmd[5];
  uint8_t st0 = (uint8_t)(head << 2), st1 = 0;
  unsigned idcyl = s->g && s->g->double_step ? s->pcn / 2u : s->pcn;
  ++s->st.formats;
  memset(r, 0, sizeof(r));
  if (!s->armed || !s->arm_to_isa || !(s->dor & 0x08)) {
    rule_break(s, !s->armed ? "FORMAT with no channel armed" : !s->arm_to_isa ? "FORMAT with the channel armed ISA->RAM"
                                                                              : "FORMAT with the DOR gate off");
    s->nres = 0;
    return;
  }
  if (s->o.write_protect) {
    st0 |= 0x40; st1 |= 0x02;
  } else if (!s->img || s->ccr != s->g->rate_select || (s->g->double_step && (s->pcn & 1u)) ||
             idcyl >= s->g->cylinders || n != s->g->sectors_per_track || s->arm_count < n * 4u) {
    /* a format the sim's disk cannot hold: refuse rather than model it */
    rule_break(s, "FORMAT that does not match the disk's geometry, rate or stepping");
    st0 |= 0x40; st1 |= 0x10;
  } else {
    const uint8_t *ids = s->hbuf + s->arm_off;
    for (i = 0; i < n; ++i)
      if (ids[i * 4u] != idcyl || ids[i * 4u + 1u] != head || ids[i * 4u + 2u] != i + 1u || ids[i * 4u + 3u] != 2u) {
        rule_break(s, "FORMAT ID table is not sectors 1..spt of this cylinder and head");
        break;
      }
    for (i = 1; i <= n; ++i) {
      uint32_t lba = isa8888_fdc_chs_to_lba(s->g, idcyl, head, i);
      unsigned k;
      memset(s->img + lba * 512u, fill, 512);
      for (k = 0; k < s->nfaults; ++k)
        if (s->faults[k].lba == lba && s->faults[k].kind == ISA8888_FDC_SIM_MISSING)
          s->faults[k].lba = 0xFFFFFFFFu;
    }
  }
  r[0] = st0; r[1] = st1; r[3] = (uint8_t)idcyl; r[4] = (uint8_t)head; r[5] = (uint8_t)n; r[6] = 2;
  s->busy_until = fs_now(s) + 200000u;
  result(s, r, 7);
}

static void execute(fs_ctx *s)
{
  uint8_t r[7];
  uint8_t c = s->cmd[0];
  if (s->ejected && ((c & 0x1Fu) == 0x0Au || (c & 0x1Fu) == 0x06u || (c & 0x1Fu) == 0x05u || (c & 0x1Fu) == 0x0Du)) {
    s->stuck = 1;
    s->nres = 0;
    return;
  }
  switch (c & 0x1Fu) {
  case 0x03:
    ++s->st.specifies;
    s->specified = 1;
    if (s->cmd[2] & 1u)
      rule_break(s, "SPECIFY with non-DMA set");
    s->nres = 0;
    break;
  case 0x08:
    if (s->pending_ints) {
      r[0] = (uint8_t)(0xC0u | (4u - s->pending_ints));
      r[1] = (uint8_t)s->pcn;
      --s->pending_ints;
      result(s, r, 2);
    } else if (s->int_valid) {
      r[0] = s->int_st0;
      r[1] = (uint8_t)s->pcn;
      s->int_valid = 0;
      result(s, r, 2);
    } else {
      r[0] = 0x80;
      result(s, r, 1);
    }
    break;
  case 0x07:
    ++s->st.recals;
    s->pcn = 0;
    s->int_st0 = (uint8_t)(0x20u | (s->cmd[1] & 3u));
    s->int_valid = 1;
    s->nres = 0;
    break;
  case 0x0F:
    ++s->st.seeks;
    s->pcn = s->cmd[2] < FS_PCYLS ? s->cmd[2] : FS_PCYLS - 1u;
    s->int_st0 = (uint8_t)(0x20u | (s->cmd[1] & 7u));
    s->int_valid = 1;
    s->nres = 0;
    break;
  case 0x0A: {
    unsigned head = (s->cmd[1] >> 2) & 1u;
    uint32_t lba = 0;
    unsigned idcyl = s->g && s->g->double_step ? s->pcn / 2u : s->pcn;
    ++s->st.read_ids;
    memset(r, 0, sizeof(r));
    if (header_at(s, idcyl, head, 1, &lba) < 0) {
      r[0] = (uint8_t)(0x40u | (head << 2));
      r[1] = 0x01;
    } else {
      r[0] = (uint8_t)(head << 2);
      r[3] = (uint8_t)idcyl; r[4] = (uint8_t)head; r[5] = 1; r[6] = 2;
    }
    result(s, r, 7);
    break;
  }
  case 0x06:
    do_read_data(s);
    break;
  case 0x05:
    do_write_data(s);
    break;
  case 0x0D:
    do_format(s);
    break;
  case 0x04:
    ++s->st.sense_drives;
    /* ST3: write protect, ready, track 0, two-sided, head, drive */
    r[0] = (uint8_t)((s->o.write_protect ? 0x40u : 0u) | 0x20u | (s->pcn == 0 ? 0x10u : 0u) | 0x08u | (s->cmd[1] & 7u));
    result(s, r, 1);
    break;
  default:
    r[0] = 0x80;
    result(s, r, 1);
    break;
  }
}

static uint8_t msr(fs_ctx *s)
{
  if (!(s->dor & 0x04))
    return 0x00;                 /* held in reset */
  if (s->stuck || fs_now(s) < s->busy_until)
    return 0x10;                 /* execution phase */
  if (s->rpos < s->nres)
    return 0xD0;                 /* result: RQM | DIO | CB */
  if (s->ncmd)
    return 0x90;                 /* taking command bytes: RQM | CB */
  return 0x80;
}

#define FS_DRAM 0x100000u

static int is_gus(const fs_ctx *s, uint16_t port)
{
  return s->o.gus_base && port >= s->o.gus_base && port < s->o.gus_base + 0x110u;
}

/* A volume ramp moves by the rate register's step once a voice frame, 1.6 us a
   voice.  When it is over it may ask for an IRQ. */
static void gus_ramp_start(fs_ctx *s, unsigned n)
{
  uint8_t ctl = (uint8_t)(s->g_vreg[n][13] >> 8);
  unsigned rate = s->g_vreg[n][6] >> 8, a = s->g_vreg[n][9] >> 4, b, d;
  s->g_ramp[n].on = s->g_ramp[n].irq = 0;
  if ((ctl & 3u) || !(rate & 63u))
    return;
  b = (ctl & 0x40u ? s->g_vreg[n][7] : s->g_vreg[n][8]) >> 4;
  d = ctl & 0x40u ? (a > b ? a - b : 0u) : (b > a ? b - a : 0u);
  s->g_ramp[n].t0 = fs_now(s);
  s->g_ramp[n].from = (uint16_t)a;
  s->g_ramp[n].to = (uint16_t)(d ? b : a);
  s->g_ramp[n].us = (uint32_t)(((uint64_t)d << (3u * (rate >> 6))) * (s->g_nv < 14u ? 14u : s->g_nv) * 16u / 10u / (rate & 63u) *
                                (s->o.gus_ramp_x ? s->o.gus_ramp_x : 1u));
  s->g_ramp[n].on = 1;
}
static void gus_ramp(fs_ctx *s, unsigned n)
{
  uint64_t dt;
  int span;
  if (!s->g_ramp[n].on)
    return;
  dt = fs_now(s) - s->g_ramp[n].t0;
  span = (int)s->g_ramp[n].to - (int)s->g_ramp[n].from;
  if (dt < s->g_ramp[n].us) {
    s->g_vreg[n][9] = (uint16_t)((s->g_ramp[n].from + (int)((int64_t)span * (int64_t)dt / (int64_t)s->g_ramp[n].us)) << 4);
    return;
  }
  s->g_vreg[n][9] = (uint16_t)(s->g_ramp[n].to << 4);
  s->g_vreg[n][13] |= 0x0100u;
  s->g_ramp[n].on = 0;
  s->g_ramp[n].irq = (s->g_vreg[n][13] >> 13) & 1u;
}
static int gus_ramp_asks(fs_ctx *s)
{
  int n, who = -1;
  for (n = 31; n >= 0; --n) {
    gus_ramp(s, (unsigned)n);
    if (s->g_ramp[n].irq)
      who = n;
  }
  return who;
}

/* The GF1's timers (80 and 320 us a count) and the DMA's terminal count IRQ,
   as the IRQ status register at base+6 shows them. */
static uint8_t gus_irqstat(fs_ctx *s)
{
  uint64_t t = fs_now(s);
  unsigned i;
  for (i = 0; i < 2; ++i) {
    uint32_t per = (256u - s->g_tcount[i]) * (i ? 320u : 80u);
    if (!s->g_ton[i] || t < s->g_tnext[i])
      continue;
    s->g_tnext[i] += per * ((t - s->g_tnext[i]) / per + 1u);
    if (s->g_tctl & (4u << i))
      s->g_tirq[i] = 1;
  }
  if (s->g_run && !s->o.gus_dead && t >= s->g_done && (s->g_dctl & 0x20u) && !s->g_dirq_done)
    s->g_dirq = s->g_dirq_done = 1;
  return (uint8_t)((gus_ramp_asks(s) >= 0 ? 0x40 : 0) | (s->g_tirq[0] ? 0x04 : 0) | (s->g_tirq[1] ? 0x08 : 0) | (s->g_dirq ? 0x80 : 0));
}

/* A read of register 41h takes the DMA's IRQ back. */
static int gus_dma_ack(fs_ctx *s)
{
  s->g_dirq = 0;
  return 0;
}

static void gus_timer_write(fs_ctx *s, uint8_t v)
{
  unsigned i;
  if (s->g_al_cmd != 0x04u || (v & 0x80u))
    return;
  for (i = 0; i < 2; ++i) {
    int on = (v >> i) & 1;
    if (on && !s->g_ton[i])
      s->g_tnext[i] = fs_now(s) + (256u - s->g_tcount[i]) * (i ? 320u : 80u);
    s->g_ton[i] = on;
  }
}

static uint8_t gus_access(fs_ctx *s, int wr, unsigned reg, uint8_t v)
{
  ++s->st.gus_accesses;
  if (s->armed)
    ++s->st.gus_while_fdc;
  if (s->armed && s->since_arm_ok) {
    s->since_arm_ok = 0;
    rule_break(s, "a PicoGUS access between the arm and the FDC command");
  }
  s->last_was_result = 0;
  if (!wr) {
    if (reg == 0x006u)
      return gus_irqstat(s);
    if (reg == 0x00Au) /* how a program finds a GUS: the last byte written to 2x8h */
      return s->g_al_cmd;
    if (reg == 0x105u && s->g_reg == 0x8Fu)
    {
      int n = gus_ramp_asks(s);
      if (n < 0)
        return 0xE0; /* no voice asks */
      s->g_ramp[n].irq = 0;
      return (uint8_t)(0xA0 | n);
    }
    if ((reg == 0x105u || reg == 0x104u) && s->g_reg >= 0x80u && s->g_reg <= 0x8Du) {
      uint16_t r;
      gus_ramp(s, s->g_voice);
      r = s->g_vreg[s->g_voice][s->g_reg & 15u];
      if (s->g_reg == 0x8Du && s->g_ramp[s->g_voice].irq)
        r |= 0x8000u;
      return (uint8_t)(reg == 0x105u ? r >> 8 : r);
    }
    if (reg == 0x105u && s->g_reg == 0x41u && !gus_dma_ack(s))
      return (uint8_t)(s->g_run && !s->o.gus_dead && fs_now(s) >= s->g_done ? 0x41 : s->g_run ? 0x01 : 0x00);
    if (reg == 0x107u)
      return (uint8_t)(s->dram[s->g_addr % FS_DRAM] ^ (++s->g_reads == s->o.gus_flip_at ? 0x10 : 0));
    return 0x00;
  }
  if (reg == 0x008u)
    s->g_al_cmd = v;
  else if (reg == 0x009u)
    gus_timer_write(s, v);
  else if (reg == 0x102u)
    s->g_voice = v & 31u;
  else if (reg == 0x103u)
    s->g_reg = v;
  else if (reg == 0x104u)
    s->g_lo = v;
  else if (reg == 0x107u)
    s->dram[s->g_addr % FS_DRAM] = v;
  else if (reg == 0x105u) {
    if (s->g_reg < 0x0Eu) {
      if (s->g_reg == 0 && !(v & 3u))
        ++s->st.gus_voices;
      if (s->g_reg != 13u)
        gus_ramp(s, s->g_voice);
      s->g_vreg[s->g_voice][s->g_reg] = (uint16_t)(s->g_lo | (unsigned)v << 8);
      if (s->g_reg == 13u)
        gus_ramp_start(s, s->g_voice);
    } else if (s->g_reg == 0x0Eu) {
      s->g_nv = (uint8_t)((v & 31u) + 1u);
    } else if (s->g_reg == 0x42u)
      s->g_dma = (uint16_t)(s->g_lo | (unsigned)v << 8);
    else if (s->g_reg == 0x43u)
      s->g_addr = (s->g_addr & 0xFF0000u) | s->g_lo | (uint32_t)v << 8;
    else if (s->g_reg == 0x44u)
      s->g_addr = (s->g_addr & 0xFFFFu) | (uint32_t)v << 16;
    else if (s->g_reg == 0x45u) {
      s->g_tctl = v;
      if (!(v & 0x04u)) s->g_tirq[0] = 0;
      if (!(v & 0x08u)) s->g_tirq[1] = 0;
    } else if (s->g_reg == 0x46u || s->g_reg == 0x47u)
      s->g_tcount[s->g_reg - 0x46u] = v;
    else if (s->g_reg == 0x41u) {
      s->g_dctl = v;
      s->g_dirq_done = 0;
      s->g_run = v & 1;
      if (s->g_run && !s->armed1)
        rule_break(s, "PicoGUS DMA started with channel 1 not armed");
      else if (s->g_run) {
        uint32_t i;
        for (i = 0; i < s->arm1_count && !s->o.gus_dead; ++i)
          s->dram[(((uint32_t)s->g_dma << 4) + i) % FS_DRAM] = s->hbuf[i];
        s->g_done = fs_now(s) + s->arm1_count * 1000u / 85u; /* 85 KB/s */
      }
    }
  }
  return 0;
}

static int fs_port_read(void *c, uint16_t port, uint8_t *v)
{
  fs_ctx *s = (fs_ctx *)c;
  unsigned reg = (unsigned)(port - s->base);
  if (fs_access(s))
    return -1;
  ++s->st.port_reads;
  s->last_was_read = 1;
  if (is_gus(s, port)) {
    *v = gus_access(s, 0, (unsigned)(port - s->o.gus_base), 0);
    return 0;
  }
  *v = 0xFF;
  if (s->o.dead || port < s->base || reg > 7u) {
    s->last_was_result = 0;
    return 0;
  }
  if (reg == ISA8888_FDC_REG_MSR) {
    *v = msr(s);
    s->last_was_result = 1;
  } else if (reg == ISA8888_FDC_REG_FIFO) {
    if (s->rpos < s->nres && fs_now(s) >= s->busy_until) {
      *v = s->res[s->rpos++];
      if (s->rpos == s->nres)
        s->nres = s->rpos = 0;
    }
    s->last_was_result = 1;
    if (s->armed && s->since_arm_ok) {
      s->since_arm_ok = 0;
      rule_break(s, "FIFO read between the arm and READ DATA");
    }
  } else if (reg == ISA8888_FDC_REG_DIR) {
    *v = 0x00;
    s->last_was_result = 0;
  } else {
    s->last_was_result = 0;
  }
  return 0;
}

static int fs_port_write(void *c, uint16_t port, uint8_t v)
{
  fs_ctx *s = (fs_ctx *)c;
  unsigned reg = (unsigned)(port - s->base);
  if (fs_access(s))
    return -1;
  ++s->st.port_writes;
  s->last_was_read = 0;
  if (is_gus(s, port)) {
    gus_access(s, 1, (unsigned)(port - s->o.gus_base), v);
    return 0;
  }
  s->last_was_result = 0;
  if (port < s->base || reg > 7u)
    return 0;
  if (s->armed && s->since_arm_ok && reg != ISA8888_FDC_REG_FIFO) {
    s->since_arm_ok = 0;
    rule_break(s, "a register write between the arm and READ DATA");
  }
  if (reg == ISA8888_FDC_REG_DOR) {
    if (!(s->dor & 0x04) && (v & 0x04)) {
      /* reset released: four drives report a ready change */
      ++s->st.resets;
      s->pending_ints = 4;
      s->int_valid = 0;
      s->specified = 0;
    }
    if (!(v & 0x04)) {
      s->stuck = 0;
      s->ncmd = 0;
      s->nres = s->rpos = 0;
    }
    s->dor = v;
  } else if (reg == ISA8888_FDC_REG_CCR || reg == ISA8888_FDC_REG_DSR) {
    s->ccr = (uint8_t)(v & 3u);
  } else if (reg == ISA8888_FDC_REG_FIFO) {
    if (!(s->dor & 0x04) || s->rpos < s->nres)
      return 0;                  /* ignored: in reset, or a result is waiting */
    if (s->armed)
      s->since_arm_ok = 0;       /* the command bytes: what an arm is for */
    if (s->ncmd == 0)
      s->need = cmd_len(v);
    s->cmd[s->ncmd++] = v;
    if (s->ncmd == s->need) {
      s->ncmd = 0;
      execute(s);
    }
  }
  return 0;
}

/* ---- host buffer and DMA ---- */

static uint32_t fs_buf_size(void *c) { (void)c; return FS_BUF; }

static int fs_dma_write(void *c, uint32_t off, const uint8_t *d, uint32_t n)
{
  fs_ctx *s = (fs_ctx *)c;
  if (off > FS_BUF || n > FS_BUF - off)
    return -1;
  memcpy(s->hbuf + off, d, n);
  return 0;
}

static int fs_dma_read(void *c, uint32_t off, uint8_t *d, uint32_t n)
{
  fs_ctx *s = (fs_ctx *)c;
  if (off > FS_BUF || n > FS_BUF - off)
    return -1;
  memcpy(d, s->hbuf + off, n);
  return 0;
}

static uint32_t fs_isa_offset(void *c, uint32_t count)
{
  (void)c;
  return count <= FS_BUF ? 0u : 0xFFFFFFFFu;
}

static int fs_arm(fs_ctx *s, int to_isa, unsigned ch, uint32_t off, uint32_t count);
static int fs_arm_read(void *c, unsigned ch, uint32_t off, uint32_t count, uint64_t deadline)
{
  (void)deadline;
  return fs_arm((fs_ctx *)c, 0, ch, off, count);
}
static int fs_arm_write(void *c, unsigned ch, uint32_t off, uint32_t count, uint64_t deadline)
{
  (void)deadline;
  return fs_arm((fs_ctx *)c, 1, ch, off, count);
}
static int fs_arm(fs_ctx *s, int to_isa, unsigned ch, uint32_t off, uint32_t count)
{
  if (s->st.stopped) {
    ++s->st.accesses_after_stop;
    return -1;
  }
  if (ch != 2u || off > FS_BUF || count == 0 || count > FS_BUF - off)
    return -1;
  if (s->armed || s->armed1)
    rule_break(s, "arm while armed");
  if (!s->last_was_result)
    rule_break(s, "arm with a card write as the last access");
  ++s->st.arms;
  s->armed = 1;
  s->arm_to_isa = to_isa;
  s->arm_off = off;
  s->arm_count = count;
  s->since_arm_ok = 1;
  return 0;
}

/* RAM->ISA from buffer offset 0 for the PicoGUS */
static int fs_arm_start(void *c, unsigned ch, uint32_t count, uint64_t deadline)
{
  fs_ctx *s = (fs_ctx *)c;
  (void)deadline;
  if (s->st.stopped) {
    ++s->st.accesses_after_stop;
    return -1;
  }
  if (ch != 1u || !s->dram || count == 0 || count > FS_BUF)
    return -1;
  if (s->armed || s->armed1)
    rule_break(s, "arm while armed");
  if (!s->last_was_read)
    rule_break(s, "channel 1 arm with a card write as the last access");
  ++s->st.gus_uploads;
  s->armed1 = 1;
  s->arm1_count = count;
  return 0;
}

static int fs_finish(void *c, int *gone)
{
  fs_ctx *s = (fs_ctx *)c;
  if (gone)
    *gone = 0;
  if (s->st.stopped) {
    ++s->st.accesses_after_stop;
    return -1;
  }
  if (s->armed && !s->last_was_result)
    rule_break(s, "finish with a card write as the last access");
  ++s->st.finishes;
  s->armed = 0;
  s->armed1 = 0;
  return 0;
}

static void fs_stop_all(void *c)
{
  fs_ctx *s = (fs_ctx *)c;
  s->st.stopped = 1;
  s->armed = 0;
  s->armed1 = 0;
}

/* ---- public ---- */

int isa8888_fdc_sim_open(isa8888_backend *be, const isa8888_fdc_sim_opts *o, char *err, size_t errlen)
{
  fs_ctx *s;
  unsigned i;
  if (!be || !o) {
    snprintf(err, errlen, "fdc sim: no options");
    return -1;
  }
  s = (fs_ctx *)calloc(1, sizeof(*s));
  if (!s) {
    snprintf(err, errlen, "fdc sim: out of memory");
    return -1;
  }
  s->o = *o;
  s->o.image = NULL; /* the caller's strings are not kept */
  s->o.data = NULL;
  s->o.geometry = NULL;
  s->o.faults = NULL;
  s->base = o->base ? o->base : 0x87F0u;
  s->t0 = real_us();
  if (load_disk(s, o->image, o->data, o->data_len, o->geometry, err, errlen)) {
    free(s);
    return -1;
  }
  if (o->gus_base)
    s->dram = (uint8_t *)calloc(1, FS_DRAM);
  if (o->gus_base && !s->dram) {
    snprintf(err, errlen, "fdc sim: out of memory");
    free(s->img);
    free(s);
    return -1;
  }
  s->nfaults = o->nfaults < FS_MAXFAULT ? o->nfaults : FS_MAXFAULT;
  for (i = 0; i < s->nfaults; ++i)
    s->faults[i] = o->faults[i];
  memset(be, 0, sizeof(*be));
  be->ctx = s;
  be->port_read = fs_port_read;
  be->port_write = fs_port_write;
  be->dma_buf_size = fs_buf_size;
  be->dma_write = fs_dma_write;
  be->dma_read = fs_dma_read;
  be->dma_isa_offset = fs_isa_offset;
  be->ddma_arm_read = fs_arm_read;
  be->ddma_arm_write = fs_arm_write;
  if (s->dram)
    be->ddma_arm_start = fs_arm_start;
  be->ddma_finish = fs_finish;
  be->now_us = fs_now;
  be->sleep_ms = fs_sleep;
  be->stop_all = fs_stop_all;
  return 0;
}

void isa8888_fdc_sim_close(isa8888_backend *be)
{
  fs_ctx *s = be ? (fs_ctx *)be->ctx : NULL;
  if (!s)
    return;
  free(s->img);
  free(s->dram);
  free(s);
  be->ctx = NULL;
}

void isa8888_fdc_sim_get_stats(const isa8888_backend *be, isa8888_fdc_sim_stats *st)
{
  const fs_ctx *s = be ? (const fs_ctx *)be->ctx : NULL;
  if (s && st)
    *st = s->st;
}

const uint8_t *isa8888_fdc_sim_disk(const isa8888_backend *be, uint32_t *len)
{
  const fs_ctx *s = be ? (const fs_ctx *)be->ctx : NULL;
  if (!s || !s->img)
    return NULL;
  if (len)
    *len = isa8888_fdc_total_sectors(s->g) * 512u;
  return s->img;
}

int isa8888_fdc_sim_change_disk(isa8888_backend *be, const char *image, const uint8_t *data, uint32_t len,
                                const char *geometry)
{
  fs_ctx *s = be ? (fs_ctx *)be->ctx : NULL;
  char err[128];
  if (!s)
    return -1;
  if (load_disk(s, image, data, len, geometry, err, sizeof(err)))
    return -1;
  s->nfaults = 0;
  memset(s->fault_hits, 0, sizeof(s->fault_hits));
  s->ejected = 0;
  return 0;
}

void isa8888_fdc_sim_eject(isa8888_backend *be) { ((fs_ctx *)be->ctx)->ejected = 1; }
