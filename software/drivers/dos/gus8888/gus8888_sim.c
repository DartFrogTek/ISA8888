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
 */
static u32 uncaught(u16 port, u32 out, u32 val);

#ifdef GUS_QEMU
static u8 sim_reg;                     /* the GF1 register that is selected */
#endif
static u32 sim_port(u32 p)
{
  p &= 0x3FFu;
  return (p >= 0x240u && p <= 0x24Fu) || (p >= 0x340u && p <= 0x34Fu) ? p + 0x20u : p;
}
static void sim_ddma(unsigned off, u8 v)
{
  static u8 lo8;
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
  if ((p & 0x3FFu) == 0x343u)
    sim_reg = v;
#endif
  if (ISA8888_IS_DDMA_REG(p))
    sim_ddma(p & 15u, v);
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
  }
  return 0;
}
static void cfg_wr(u8 off, u8 w, u32 v) { (void)off; (void)w; (void)v; }
