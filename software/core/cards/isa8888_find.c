/* SPDX-License-Identifier: MIT */
/* Which cards are there: see isa8888_find.h. */
#include "isa8888_find.h"
#include "isa8888_gf1.h"
#include "../include/isa8888/setup.h"
#include <string.h>

#define FC_R(p, v) do { if (be->port_read(be->ctx, isa8888_setup_port(alias, (p)), (v)) != 0) return -1; } while (0)
#define FC_W(p, v) do { if (be->port_write(be->ctx, isa8888_setup_port(alias, (p)), (uint8_t)(v)) != 0) return -1; } while (0)

const char *isa8888_pgus_mode_name(unsigned mode)
{
  static const char *const n[8] = { "no", "GUS", "AdLib", "MPU-401", "Tandy/CMS", "Sound Blaster", "USB", "NE2000" };
  return mode < 8 ? n[mode] : "unknown";
}

static void fc_wait_us(const isa8888_backend *be, uint32_t us)
{
  uint64_t t;
  if (be->spin_us) { be->spin_us(be->ctx, us); return; }
  if (!be->now_us) return;
  t = be->now_us(be->ctx) + us;
  while (be->now_us(be->ctx) < t) { }
}

static int fc_pgus(const isa8888_backend *be, uint16_t alias, isa8888_found *f)
{
  uint16_t ctrl = isa8888_setup_port(alias, 0x1D0);
  uint8_t c = 0;
  unsigned i, n = 0;
  if (isa8888_pgus_read8(be, ctrl, 0x01, &f->pgus_protocol) != 0) return -1;
  if (f->pgus_protocol == 0xFF || f->pgus_protocol == 0) return 0;
  if (isa8888_pgus_select(be, ctrl, 0x02) != 0) return -1;
  for (i = 0; i < sizeof(f->pgus_fw) - 1u; ++i) {
    if (be->port_read(be->ctx, (uint16_t)(ctrl + 2u), &c) != 0) return -1;
    if (c == 0 || c == 0xFF) break;
    if (c < 32 || c > 126) { n = 0; break; }   /* not text: some other card */
    f->pgus_fw[n++] = (char)c;
  }
  f->pgus_fw[n] = 0;
  if (n < 4) return 0;
  f->pgus = 1;
  return isa8888_pgus_read8(be, ctrl, 0x03, &f->pgus_mode) != 0 ? -1 : 0;
}

/* a DSP: reset, wait for AAh, ask its version */
static int fc_sb(const isa8888_backend *be, uint16_t alias, isa8888_found *f)
{
  uint8_t a, b, c = 0;
  int i;
  FC_R(0x22C, &a);
  FC_R(0x22E, &b);
  if (a == 0xFF && b == 0xFF) return 0;
  FC_W(0x226, 1);
  fc_wait_us(be, 5);
  FC_R(0x22E, &b);
  FC_W(0x226, 0);
  for (i = 0; i < 100; ++i) {
    fc_wait_us(be, 10);
    FC_R(0x22E, &b);
    if (b & 0x80) { FC_R(0x22A, &c); break; }
  }
  if (c != 0xAA) return 0;
  f->sb = 1;
  for (i = 0; i < 100; ++i) { FC_R(0x22C, &a); if (!(a & 0x80)) break; fc_wait_us(be, 10); }
  FC_W(0x22C, 0xE1);
  for (i = 0; i < 100; ++i) { fc_wait_us(be, 10); FC_R(0x22E, &b); if (b & 0x80) break; }
  FC_R(0x22A, &f->sb_major);
  for (i = 0; i < 100; ++i) { fc_wait_us(be, 10); FC_R(0x22E, &b); if (b & 0x80) break; }
  FC_R(0x22A, &f->sb_minor);
  return 0;
}

/* index registers hold what is written, and 3CCh is not all ones: a VGA */
static int fc_vga(const isa8888_backend *be, uint16_t alias, int *yes)
{
  uint8_t m, v;
  int i;
  *yes = 1;
  FC_R(0x3CC, &m);
  for (i = 2; i <= 4; i += 2) {
    FC_W(0x3C4, i);
    FC_R(0x3C4, &v);
    if (v == 0xFF || (v & 7) != i) *yes = 0;
  }
  if (m == 0xFF) *yes = 0;
  return 0;
}

/* the cursor register of a 6845 at `index` holds two values; put back */
static int fc_crtc(const isa8888_backend *be, uint16_t alias, uint16_t index, int *yes)
{
  static const uint8_t t[2] = { 0x15, 0x2A };
  uint8_t old, v;
  int i;
  *yes = 1;
  FC_W(index, 0x0F);
  FC_R(index + 1u, &old);
  for (i = 0; i < 2; ++i) {
    FC_W(index + 1u, t[i]);
    FC_R(index + 1u, &v);
    if (v != t[i]) *yes = 0;
  }
  FC_W(index + 1u, old);
  FC_R(index + 1u, &v);
  return 0;
}

static int fc_video(const isa8888_backend *be, uint16_t alias, int fifth, isa8888_found *f)
{
  uint8_t v;
  int yes;
  if (fc_vga(be, alias, &yes) != 0) return -1;
  if (yes) { f->video = ISA8888_VIDEO_VGA; return 0; }
  if (fc_crtc(be, alias, 0x3D4, &yes) != 0) return -1;
  if (yes) { f->video = ISA8888_VIDEO_COLOR; return 0; }
  if (fc_crtc(be, alias, 0x3B4, &yes) != 0) return -1;
  if (yes) { f->video = ISA8888_VIDEO_MONO; return 0; }
  if (fifth != ISA8888_SETUP_VGA) return 0;   /* 102h is not open */
  /* switch a VGA on, as a PC BIOS does: 46E8h (2E8h in 10 bits), 102h and 3C3h */
  FC_W(0x2E8, 0x16);
  FC_W(0x102, 1);
  FC_W(0x2E8, 0x0E);
  FC_W(0x3C3, 1);
  FC_R(0x3CC, &v);
  if (fc_vga(be, alias, &yes) != 0) return -1;
  if (yes) { f->video = ISA8888_VIDEO_VGA; f->video_woken = 1; }
  return 0;
}

int isa8888_find_cards(const isa8888_backend *be, uint16_t alias, int fifth, isa8888_found *f)
{
  uint8_t v, w;
  int i;
  memset(f, 0, sizeof(*f));

  FC_R(0x3F4, &f->fdc_msr);
  f->fdc = f->fdc_msr != 0xFF;

  FC_R(0x246, &f->gus_status);
  f->gus = f->gus_status != 0xFF;

  FC_R(0x300, &f->ne2k_cr);
  f->ne2k = f->ne2k_cr != 0xFF;

  /* a PicoMEM's test port gives one more at every read */
  FC_R(0x2A3, &v);
  FC_R(0x2A3, &w);
  if (w == (uint8_t)(v + 1u)) {
    FC_R(0x2A3, &v);
    f->picomem = v == (uint8_t)(w + 1u);
  }

  if (fifth == ISA8888_SETUP_PGUS && fc_pgus(be, alias, f) != 0) return -1;
  if (f->pgus) f->sb = f->pgus_mode == ISA8888_PGUS_MODE_SB;
  else if (fc_sb(be, alias, f) != 0) return -1;

  if (fc_video(be, alias, fifth, f) != 0) return -1;

  if (be->mem_read) {
    f->n_areas = isa8888_mem_scan(be, 0xA0000ul, 0xFFFFFul, f->area, ISA8888_FOUND_AREAS);
    if (f->n_areas < 0) { f->n_areas = 0; return -1; }
    for (i = 0; i < f->n_areas; ++i)
      if (f->area[i].kind == ISA8888_MEM_ROM && f->area[i].first == 0xC0000ul) f->video_bios = 1;
  }
  return 0;
}
