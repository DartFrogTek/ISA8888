/* SPDX-License-Identifier: MIT */
/*
 * FD_QEMU: a card for fd8888q.exe in QEMU, included by fd8888.c.  QEMU's own
 * floppy controller (3F0h, DMA channel 2) is the card: ports 87F0h lead there,
 * and the IT8888's DMA window of channel 2 to the emulated 8237.  It pairs with
 * gus8888q.exe (GUS_QEMU).  A real track takes 32 us a byte, QEMU's none: the
 * controller says "busy" until that time is over, and the sound runs on
 * meanwhile as it does on the PC.  And QEMU has no answer to the four SENSE
 * INTERRUPT commands after a reset, so they are answered here.
 * FD_QEMU=n with n > 1: access n takes 50 ms, as a card that hangs.
 */
#define IT8TSR_CFG
#define IT8TSR_NO_PCI
u16 it8_alias = 0x8000u;
static u32 sim_t, sim_us;             /* the transfer: since when, how long */
static u16 sim_n;
static u8 sim_dor, sim_sense, sim_res;  /* senses since the reset, result bytes left of one */
static u16 sim_port(u16 p) { return (p & 0xFFF0u) == 0x87F0u ? (u16)(p - 0x8400u) : p; }

static u8 hw_in8(u16 p) {
  u8 v;
  if (FD_QEMU > 1 && st.accesses == FD_QEMU) {
    u32 t = now32();
    while (now32() - t < 50000ul) {
    }
  }
  if (sim_res && p == 0x87F4u)
    return 0xD0;
  if (sim_res && p == 0x87F5u)
    return --sim_res ? (u8)(0xC0u + 3u - sim_sense) : 0;
  v = (u8)inp(sim_port(p));
  if (p == 0x87F4u && sim_us && (v & 0xC0u) == 0xC0u) {
    if (now32() - sim_t < sim_us)
      return 0x10;
    sim_us = 0;
  }
  return v;
}
static void hw_out8(u16 p, u8 v) {
  static u8 lo8;
  outp(0x21, inp(0x21) | 0x40);      /* the card's IRQ 6 does not get to the PC's BIOS */
  if (p == 0x87F2u) {
    if ((v & 4u) && !(sim_dor & 4u))
      sim_sense = 4;
    sim_dor = v;
  }
  if (p == 0x87F5u && v == 0x08 && sim_sense) {
    sim_sense--;
    sim_res = 2;
    return;
  }
  if (!ISA8888_IS_DDMA_REG(p)) {
    outp(sim_port(p), v);
    return;
  }
  switch (p & 15u) {
  case 0: lo8 = v; break;
  case 1: outp(0x0C, 0); outp(0x04, lo8); outp(0x04, v); break;
  case 2: outp(0x81, v); break;
  case 4: lo8 = v; break;
  case 5: outp(0x0C, 0); outp(0x05, lo8); outp(0x05, v); sim_n = lo8 | (u16)v << 8; break;
  case 0xB: outp(0x0B, (v & 0xFCu) | 2u); break;
  case 0xD: outp(0x0A, 6); break;
  case 0xF:
    outp(0x0A, v ? 6 : 2);
    sim_us = v ? 0 : ((u32)sim_n + 1u) * 32u;
    sim_t = now32();
    break;
  }
}
static void hw_out16(u16 p, u16 v) { (void)p; (void)v; }
static void hw_out32(u16 p, u32 v) { (void)p; (void)v; }
static u32 hw_cfg(u8 off) {
  switch (off & 0xFCu) {
  case 0x00: return 0x88881283ul;
  case 0x04: return 0x02000007ul;
  case 0x40: return 0x83918381ul;
  case 0x44: return 0x83B183A1ul;
  }
  return 0;
}
static u32 cfg_rd32(u8 b, u8 d, u8 fun, u8 off) { (void)b; (void)d; (void)fun; return hw_cfg(off); }
#define hw_in32(p) 0ul
