/* SPDX-License-Identifier: MIT */
/*
 * GUS_SIM: a card for gus8888s.exe in DOSBox-X, included by gus8888.c.
 *
 * DOSBox-X has a GUS of its own.  With `gusbase=260 gusdma=3 gusirq=7` it is
 * not where a game looks, so it can be the real card: ports 8240h and 8340h
 * lead to 260h and 360h, and the IT8888's DMA window of channel 1 to the
 * emulated 8237's channel 3.  What a game plays through gus8888 is then heard
 * (and can be recorded) from a complete GF1.
 *
 * GUS_QEMU: the same in QEMU (`-device gus,iobase=0x260,irq=11,dma=3`), which
 * has the DOS extender's, the interrupt controller's and the clock chip's ways
 * of a real PC.  Its GUS shows the end of an upload only together with an
 * interrupt; the bridge asks for none, so the DMA chip is asked here instead.
 * With SET PGMODE=1 to 4 it is a PicoGUS in that mode, from the core tests, and
 * what it is told goes to QEMU's debug port 402h: port (low, high), value.
 * PGMODE=5 is a PicoGUS as a Sound Blaster and PGMODE=6 a Sound Blaster 16 alone
 * (core backends/sim), PGMODE=7 that one next to QEMU's GUS: gus8888 /s compares each byte it played with the one the
 * game's DMA chip was at.
 */
static u32 uncaught(u16 port, u32 out, u32 val);

#ifdef GUS_QEMU
static u8 sim_reg;                     /* the GF1 register that is selected */

#include "../../../core/tests/pgus_card.h"
static const char *env_get(const char *name);
static pgus_card pgc;
static u8 pg_mode, pg_sel, pg_at;

#define ISA8888_SIM_CLOCK() f_us(NULL)
#define ISA8888_SIM_WAIT(us) ((void)(us))
#define ISA8888_SIM_CARD_ONLY
#include "../../../core/backends/sim/isa8888_backend_sim.c"
static isa8888_backend sbe;            /* the card alone: its bytes come from `dma` */
static u16 sd_count;
static int sb_oracle(void *c, uint64_t k, uint32_t slot)
{
  int64_t off;
  uint64_t view;
  (void)c;
  return front ? isa8888_sb_ring_tap_slot(isa8888_dosfront_bridge(front), k, slot, &off, &view) : -1;
}
static u32 bad_16;                    /* DMA 5 set up wrong */
static void sim_note(char *to, unsigned n)
{
  isa8888_sim_stats t;
  if (!sbe.ctx)
    return;
  isa8888_sim_get_stats(&sbe, &t);
  if (bad_16) {
    snprintf(to, n, "SIM DMA 5 was set up WRONG %u times", bad_16);
    return;
  }
  snprintf(to, n, "SIM %u bytes, %u compared, %u WRONG, %u asked in vain, %u ends", (u32)t.played, (u32)t.compared,
           (u32)t.mismatched, (u32)(t.stalled + t.finish_asking), t.irqs);
}
static int pg_on(u32 p)
{
  static u8 asked;
  if (!asked) {
    const char *e = env_get("PGMODE");
    asked = 1;
    pg_mode = e ? (u8)(*e - '0') : 0;
    pgc.has = isa8888_pgus_has(pg_mode);
    pgc.mpu = 0x330;
    pgc.tandy = 0x2C0;
    pgc.cms = 0x220;
    pgc.opl = 0x388;
    pgc.pad = 1;
    if (pg_mode >= 5u) {
      static isa8888_sim_opts so;
      so.sb16 = pg_mode >= 6u;
      so.ppm = -932;
      so.oracle = sb_oracle;
      isa8888_sim_open(&sbe, &so);
    }
  }
  p &= 0x3FFu;                         /* in GUS mode the GF1 is QEMU's */
  if (pg_mode == 6u)
    return 1;
  if (pg_mode == 7u)
    return (p & 0x3F0u) == 0x220u;
  return pg_mode > 1u || (pg_mode && (p == 0x201u || (p >= 0x1D0u && p <= 0x1D2u) || p == 0x330u || p == 0x331u));
}
static u8 pg_in(u32 p)
{
  static const char *const fw[8] = { "", "picogus-gus v4", "picogus-adlib v4", "picogus-mpu401 v4", "picogus-psg v4", "picogus-sb v4", "picogus-usb v4", "" };
  u16 w = pg_sel == 5 ? pgc.opl : pg_sel == 7 ? pgc.mpu : pg_sel == 8 ? pgc.tandy : pg_sel == 9 ? pgc.cms : 0;
  u8 v = 0xFF;
  if (sbe.ctx && (p & 0x3F0u) == 0x220u) {
    (void)sbe.port_read(sbe.ctx, (u16)p, &v);
    return v;
  }
  if (pg_mode == 6u)
    return v;
  if (p == 0x1D0u)
    return pg_sel;
  if (p == 0x1D1u)
    return (u8)w;
  if (p == 0x1D2u)
    return pg_sel == 1 ? 4 : pg_sel == 2 ? (u8)fw[pg_mode][pg_at++] : pg_sel == 3 ? pg_mode : (u8)(w >> 8);
  (void)pc_rd(&pgc, (u16)p, &v, f_us(NULL));
  return v;
}
static void pg_out(u32 p, u8 v)
{
  if (sbe.ctx && (p & 0x3F0u) == 0x220u) {
    (void)sbe.port_write(sbe.ctx, (u16)p, v);
    return;
  }
  if (pg_mode == 6u)
    return;
  if (p == 0x1D0u) {
    pg_sel = v;
    pg_at = 0;
  } else if (p == 0x1D2u) {
    if (pg_sel == 0x0F)
      pgc.joy = v;
  } else if (p != 0x1D1u) {
    out8(0x402, (u8)p);
    out8(0x402, (u8)(p >> 8));
    out8(0x402, v);
    (void)pc_wr(&pgc, (u16)p, v, f_us(NULL));
  }
}
#endif
static u32 sim_port(u32 p)
{
  if ((p & 0xFFE0u) == 0x8300u)
    return p;                         /* ne8888q.exe has its card there */
  p &= 0x3FFu;
  return (p >= 0x240u && p <= 0x24Fu) || (p >= 0x340u && p <= 0x34Fu) ? p + 0x20u : p;
}
static void sim_ddma(unsigned ch, unsigned off, u8 v)
{
  static u8 lo8;
#ifdef GUS_QEMU
  if (sbe.ctx && (pg_mode != 7u || ch == 3u)) {
    static u8 ff_mode, at[3];
    int gone;
    if (ch == 5u && off < 3u)
      at[off] = v;
    ((sim_ctx *)sbe.ctx)->hbuf = dma;
    switch (off) {
    case 4: sd_count = v; break;
    case 5: sd_count |= (u16)(v << 8); break;
    case 0xB: ff_mode = v; break;
    case 0xD: (void)sbe.ddma_finish(sbe.ctx, &gone); break;
    case 0xF:
      if (v)
        (void)sbe.ddma_finish(sbe.ctx, &gone);
      else if (ch == 5u) {
        /* words, and an address like the PC's second DMA chip: nothing is played from another place */
        char err[8];
        u32 a = ((u32)(at[2] & 0xFEu) << 16) + ((u32)(at[0] | at[1] << 8) << 1), n = 2u * ((u32)sd_count + 1u);
        if (a == dma_phys && (ff_mode & 0x10u) && !sbe.dma16_open(sbe.ctx, 5, n, err, sizeof err))
          (void)sbe.ddma_arm_ring(sbe.ctx, 5, n);
        else
          bad_16++;
      } else if (ff_mode & 0x10u)
        (void)sbe.ddma_arm_ring(sbe.ctx, 1, (u32)sd_count + 1u);
      else
        (void)sbe.ddma_arm_start(sbe.ctx, 1, (u32)sd_count + 1u, 0);
      break;
    }
    return;
  }
#endif
  switch (off) {
  case 0: lo8 = v; break;
  case 1: uncaught(0x0C, 1, 0); uncaught(0x06, 1, lo8); uncaught(0x06, 1, v); break;
  case 2: uncaught(0x82, 1, v); break;
  case 4: lo8 = v; break;
  case 5: uncaught(0x0C, 1, 0); uncaught(0x07, 1, lo8); uncaught(0x07, 1, v); break;
  case 0xB: uncaught(0x0B, 1, (v & 0xFCu) | 3u); break;
  case 0xD: uncaught(0x0A, 1, 7); break;
  case 0xF: uncaught(0x0A, 1, v ? 7 : 3); break;
  }
}
static u8 hw_in8(u32 p)
{
  u8 v;
  if (ISA8888_IS_DDMA_REG(p))
    return 0xFFu;
#ifdef GUS_QEMU
  if (pg_on(p) && (p & 0xFFE0u) != 0x8300u)
    return pg_in(p & 0x3FFu);
#endif
  v = in8(sim_port(p));
#ifdef GUS_QEMU
  if ((p & 0x3FFu) == 0x345u && sim_reg == 0x41u && (uncaught(0x08, 0, 0) & 8u))
    v |= 0x40u;
#endif
  return v;
}
static u16 hw_in16(u32 p) { return (u16)(hw_in8(p) | (hw_in8(p + 1u) << 8)); } /* an 8-bit card: the bridge splits */
static void hw_out8(u32 p, u8 v)
{
#ifdef GUS_QEMU
  if (pg_on(p) && !ISA8888_IS_DDMA_REG(p) && (p & 0xFFE0u) != 0x8300u) {
    pg_out(p & 0x3FFu, v);
    return;
  }
  if ((p & 0x3FFu) == 0x343u)
    sim_reg = v;
#endif
  if (ISA8888_IS_DDMA_REG(p))
    sim_ddma((p >> 4) & 7u, p & 15u, v);
  else
    out8(sim_port(p), v);
}
static void hw_out16(u32 p, u16 v) { hw_out8(p, (u8)v); hw_out8(p + 1u, (u8)(v >> 8)); }
static void hw_out32(u32 p, u32 v) { hw_out16(p, (u16)v); hw_out16(p + 2u, (u16)(v >> 16)); }

static u32 cfg_rd32(u8 b, u8 d, u8 f, u8 off)
{
  (void)b; (void)d; (void)f;
  switch (off & 0xFCu) {
  case 0x00: return 0x88881283u;
  case 0x04: return 0x02000007u;
  case 0x40: return 0x83918381u;
  case 0x44: return 0x83B183A1u;
  case 0x48: return 0x83D30000u;
  }
  return 0;
}
static void cfg_wr(u8 off, u8 w, u32 v) { (void)off; (void)w; (void)v; }
