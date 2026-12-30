/* SPDX-License-Identifier: MIT */
/* Simulated VGA card (see the header).  Compiled into isa8888_backend_sim.c. */
#include "isa8888_vga_sim.h"
#include "isa8888_crt.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <time.h>
#endif

typedef struct vga_sim {
  isa8888_vga_sim_dump r;
  int old;               /* 0 = VGA, else as pad[0] in the dump */
  int full_decode, stopped, attr_data, dac_pos;
  uint8_t seq_i, gc_i, crtc_i, attr_i, dac_i, dac_r;
  uint8_t latch[4];
  uint8_t plane[4][65536];
  uint8_t rom[65536];
  uint32_t rom_len;
  char dump[1024];
} vga_sim;

static uint64_t v_now(void *c)
{
  (void)c;
#ifdef _WIN32
  {
    LARGE_INTEGER f, q;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&q);
    return (uint64_t)((double)q.QuadPart * 1e6 / (double)f.QuadPart);
  }
#else
  {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u;
  }
#endif
}

static void v_sleep(void *c, uint32_t ms)
{
  uint64_t t = v_now(c);
  while (v_now(c) - t < (uint64_t)ms * 1000u) { }
}

static void v_stop(void *c) { ((vga_sim *)c)->stopped = 1; }

/* ---- the cards with no BIOS: CGA, Hercules, MDA, Tandy ---- */

static uint8_t o_in(vga_sim *v, unsigned p)
{
  const int mono = v->old == 2 || v->old == 3;
  const unsigned base = mono ? 0x3B0u : 0x3D0u;
  const uint32_t t = (uint32_t)(v_now(v) % (mono ? 20000u : 16667u));
  if (p == base + 5u) {                     /* a 6845: only 0Eh-11h read back */
    const unsigned i = v->crtc_i & 31u;
    return i >= 14 && i <= 17 ? v->r.crtc[i] : 0;
  }
  if (p != base + 10u) return 0xFF;
  if (v->old == 4) v->attr_data = 0;
  if (!mono) return (uint8_t)(0xF0 | (t > 15000u ? 9 : (t % 64u) > 40u));
  return (uint8_t)((v->old == 2 && t > 18500u ? 0x70 : 0xF0) | ((t % 54u) > 40u)); /* Hercules: bit 7 low in the retrace */
}

static void o_out(vga_sim *v, unsigned p, uint8_t b)
{
  const unsigned base = v->old == 2 || v->old == 3 ? 0x3B0u : 0x3D0u;
  if (p == base + 4u) v->crtc_i = b;
  else if (p == base + 5u) v->r.crtc[v->crtc_i & 31] = b;
  else if (p == base + 8u) v->r.misc = b;
  else if (p == 0x3D9 && base == 0x3D0u) v->r.gc[0] = b;
  else if (p == 0x3BF && v->old == 2) v->r.gc[1] = b;
  else if (p == 0x3DA && v->old == 4) v->attr_i = b;
  else if (p == 0x3DE && v->old == 4) v->r.attr[v->attr_i & 31] = b;
}

/* The offset in its memory, -1 = not its address. */
static int32_t o_off(const vga_sim *v, uint32_t a)
{
  if (v->old == 1 || v->old == 4) return a >= 0xB8000u && a < 0xC0000u ? (int32_t)(a & (v->old == 1 ? 0x3FFFu : 0x7FFFu)) : -1;
  if (a < 0xB0000u || a >= 0xC0000u) return -1;
  if (v->old == 3) return a < 0xB8000u ? (int32_t)(a & 0xFFFu) : -1;
  return a < 0xB8000u || (v->r.gc[1] & 2) ? (int32_t)(a & 0xFFFFu) : -1; /* page 1 only when 3BFh allows it */
}

/* The CRTC and the status port are at 3Bx in mono modes, 3Dx in color. */
static int v_crtc_at(const vga_sim *v, unsigned p) { return (p & 0x3F0u) == ((v->r.misc & 1) ? 0x3D0u : 0x3B0u); }

static uint8_t v_in(vga_sim *v, unsigned p)
{
  uint8_t b;
  if (v->old) return o_in(v, p);
  switch (p) {
  case 0x3C0: return v->attr_i;
  case 0x3C1: return v->r.attr[v->attr_i & 31];
  case 0x3C4: return v->seq_i;
  case 0x3C5: return v->r.seq[v->seq_i & 7];
  case 0x3C6: return 0xFF;
  case 0x3C8: return v->dac_i;
  case 0x3C9:
    b = v->r.dac[v->dac_r * 3 + v->dac_pos];
    if (++v->dac_pos == 3) { v->dac_pos = 0; v->dac_r++; }
    return b;
  case 0x3CC: return v->r.misc;
  case 0x3CE: return v->gc_i;
  case 0x3CF: return v->r.gc[v->gc_i & 15];
  case 0x3B4: case 0x3D4: return v_crtc_at(v, p) ? v->crtc_i : 0xFF;
  case 0x3B5: case 0x3D5: return v_crtc_at(v, p) ? v->r.crtc[v->crtc_i & 31] : 0xFF;
  case 0x3BA: case 0x3DA:
    if (!v_crtc_at(v, p))
      return 0xFF;
    v->attr_data = 0;
    { /* 70 frames a second, retrace in the last 1.5 ms */
      uint32_t t = (uint32_t)(v_now(v) % 14286u);
      return (uint8_t)(t > 12800u ? 9 : (t % 32u) > 25u);
    }
  default: return 0xFF;
  }
}

static void v_out(vga_sim *v, unsigned p, uint8_t b)
{
  if (v->old) { o_out(v, p, b); return; }
  switch (p) {
  case 0x3C0:
    if (v->attr_data) v->r.attr[v->attr_i & 31] = b;
    else v->attr_i = b;
    v->attr_data ^= 1;
    break;
  case 0x3C2: v->r.misc = b; break;
  case 0x3C4: v->seq_i = b; break;
  case 0x3C5: v->r.seq[v->seq_i & 7] = b; break;
  case 0x3C7: v->dac_r = b; v->dac_pos = 0; break;
  case 0x3C8: v->dac_i = b; v->dac_pos = 0; break;
  case 0x3C9:
    v->r.dac[v->dac_i * 3 + v->dac_pos] = b & 63;
    if (++v->dac_pos == 3) { v->dac_pos = 0; v->dac_i++; }
    break;
  case 0x3CE: v->gc_i = b; break;
  case 0x3CF: v->r.gc[v->gc_i & 15] = b; break;
  case 0x3B4: case 0x3D4: if (v_crtc_at(v, p)) v->crtc_i = b; break;
  case 0x3B5: case 0x3D5:
    if (v_crtc_at(v, p) && !((v->crtc_i & 31) < 8 && (v->r.crtc[17] & 0x80))) /* write protect */
      v->r.crtc[v->crtc_i & 31] = b;
    break;
  default: break;
  }
}

static int v_rd(void *c, uint16_t p, uint8_t *b)
{
  vga_sim *v = (vga_sim *)c;
  if (v->stopped) return -1;
  v->r.port_reads++;
  *b = v->full_decode ? 0xFF : v_in(v, p & 0x3FFu);
  return 0;
}
static int v_wr(void *c, uint16_t p, uint8_t b)
{
  vga_sim *v = (vga_sim *)c;
  if (v->stopped) return -1;
  v->r.port_writes++;
  if (!v->full_decode) v_out(v, p & 0x3FFu, b);
  return 0;
}
/* the IT8888 makes two byte cycles of it, the low byte first */
static int v_rd16(void *c, uint16_t p, uint16_t *w)
{
  uint8_t a, b;
  if (v_rd(c, p, &a) || v_rd(c, (uint16_t)(p + 1u), &b)) return -1;
  *w = (uint16_t)(a | b << 8);
  return 0;
}
static int v_wr16(void *c, uint16_t p, uint16_t w)
{
  return v_wr(c, p, (uint8_t)w) || v_wr(c, (uint16_t)(p + 1u), (uint8_t)(w >> 8)) ? -1 : 0;
}

/* The offset in video memory of a bus address, -1 = not in the window now. */
static int32_t v_off(const vga_sim *v, uint32_t a)
{
  static const uint32_t base[4] = { 0xA0000u, 0xA0000u, 0xB0000u, 0xB8000u };
  static const uint32_t len[4] = { 0x20000u, 0x10000u, 0x8000u, 0x8000u };
  unsigned m = (v->r.gc[6] >> 2) & 3u;
  if (!(v->r.misc & 2) || a < base[m] || a - base[m] >= len[m])
    return -1;
  return (int32_t)((a - base[m]) & 0xFFFFu);
}

static uint8_t v_vram_rd(vga_sim *v, uint32_t a)
{
  int32_t o = v->old ? o_off(v, a) : v_off(v, a);
  unsigned p = v->r.gc[4] & 3u, i, at;
  uint8_t diff = 0;
  if (o < 0) return 0xFF;
  if (v->old) return v->plane[0][o];
  at = (unsigned)o;
  if (v->r.seq[4] & 8) { p = at & 3u; at &= ~3u; }
  else if (v->r.gc[5] & 0x10) { p = (p & 2u) | (at & 1u); at &= ~1u; }
  for (i = 0; i < 4; ++i) v->latch[i] = v->plane[i][at];
  if (!(v->r.gc[5] & 8)) return v->latch[p];
  for (i = 0; i < 4; ++i)
    if (v->r.gc[7] & (1u << i))
      diff |= (uint8_t)(v->latch[i] ^ ((v->r.gc[2] >> i) & 1u ? 0xFF : 0));
  return (uint8_t)~diff;
}

static void v_vram_wr(vga_sim *v, uint32_t a, uint8_t b)
{
  int32_t o = v->old ? o_off(v, a) : v_off(v, a);
  unsigned mask = v->r.seq[2] & 15u, mode = v->r.gc[5] & 3u, rot = v->r.gc[3] & 7u, fn = (v->r.gc[3] >> 3) & 3u, i, at;
  uint8_t bits = v->r.gc[8];
  if (o < 0) return;
  if (v->old) { v->plane[0][o] = b; return; }
  at = (unsigned)o;
  if (v->r.seq[4] & 8) { mask &= 1u << (at & 3u); at &= ~3u; }
  else if (!(v->r.seq[4] & 4)) { mask &= (at & 1u) ? 10u : 5u; at &= ~1u; }
  if (mode == 0 || mode == 3) b = (uint8_t)(b >> rot | b << (8 - rot));
  if (mode == 3) bits &= b;
  for (i = 0; i < 4; ++i) {
    uint8_t d;
    if (!(mask & (1u << i))) continue;
    if (mode == 1) { v->plane[i][at] = v->latch[i]; continue; }
    if (mode == 2) d = (b >> i) & 1 ? 0xFF : 0;
    else if (mode == 3 || (v->r.gc[1] & (1u << i))) d = (v->r.gc[0] >> i) & 1 ? 0xFF : 0;
    else d = b;
    if (fn == 1) d &= v->latch[i];
    else if (fn == 2) d |= v->latch[i];
    else if (fn == 3) d ^= v->latch[i];
    v->plane[i][at] = (uint8_t)((d & bits) | (v->latch[i] & ~bits));
  }
}

static int v_mem_rd(void *c, uint32_t a, unsigned w, uint8_t *d, uint32_t n)
{
  vga_sim *v = (vga_sim *)c;
  uint32_t i;
  if (v->stopped || !n || (a | n) % w) return -1;
  v->r.mem_calls++; v->r.mem_bytes += n;
  for (i = 0; i < n; ++i)
    d[i] = a + i >= 0xC0000u ? (a + i - 0xC0000u < v->rom_len ? v->rom[a + i - 0xC0000u] : 0xFF) : v_vram_rd(v, a + i);
  return 0;
}
static int v_mem_wr(void *c, uint32_t a, unsigned w, const uint8_t *d, uint32_t n)
{
  vga_sim *v = (vga_sim *)c;
  uint32_t i;
  if (v->stopped || !n || (a | n) % w) return -1;
  v->r.mem_calls++; v->r.mem_bytes += n;
  for (i = 0; i < n; ++i)
    if (a + i < 0xC0000u) v_vram_wr(v, a + i, d[i]);
  return 0;
}

int isa8888_vga_sim_open(isa8888_backend *be, const isa8888_vga_sim_opts *o)
{
  vga_sim *v = (vga_sim *)calloc(1, sizeof(*v));
  FILE *f;
  if (!v) return -1;
  memset(be, 0, sizeof(*be));
  if (o->type && *o->type)
    v->old = !strcmp(o->type, "cga") ? 1 : !strcmp(o->type, "hercules") ? 2 : !strcmp(o->type, "mda") ? 3 : !strcmp(o->type, "tandy") ? 4 : 0;
  f = !v->old && o->rom && *o->rom ? isa8888_fopen(o->rom, "rb") : NULL;
  if (f) {
    v->rom_len = (uint32_t)fread(v->rom, 1, sizeof(v->rom), f);
    fclose(f);
  }
  memcpy(v->r.magic, v->old ? "OLD1" : "VGA1", 4);
  v->r.pad[0] = (uint8_t)v->old;
  v->full_decode = o->full_decode;
  if (o->dump && strlen(o->dump) < sizeof(v->dump)) memcpy(v->dump, o->dump, strlen(o->dump) + 1u);
  be->ctx = v;
  be->port_read = v_rd;
  be->port_write = v_wr;
  be->port_read16 = v_rd16;
  be->port_write16 = v_wr16;
  be->mem_read = v_mem_rd;
  be->mem_write = v_mem_wr;
  be->now_us = v_now;
  be->sleep_ms = v_sleep;
  be->stop_all = v_stop;
  return 0;
}

void isa8888_vga_sim_close(isa8888_backend *be)
{
  vga_sim *v = be ? (vga_sim *)be->ctx : NULL;
  FILE *f;
  if (!v) return;
  if (v->dump[0] && (f = isa8888_fopen(v->dump, "wb")) != NULL) {
    fwrite(&v->r, sizeof(v->r), 1, f);
    fwrite(v->plane, sizeof(v->plane), 1, f);
    fclose(f);
  }
  free(v);
  be->ctx = NULL;
}
