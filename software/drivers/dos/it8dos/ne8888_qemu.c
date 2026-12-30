/* SPDX-License-Identifier: MIT */
/*
 * NE_QEMU: a card for ne8888q.exe in QEMU, included by it8tsr.h.  QEMU's PCI
 * NE2000 (-device ne2k_pci) is put at 8300h, where the ISA8888 has an ISA one.
 * It pairs with gus8888q.exe and fd8888q.exe.  NE_QEMU=8: taken for a card in an
 * 8-bit slot.  NE_QEMU=n with n > 8: the access after n of them takes 50 ms, as a card that hangs.
 */
#define IT8TSR_NO_PCI
#define IT8TSR_NO_CFG
u16 it8_alias = 0x8000u;
#define hw_in8 qe_in8
#define hw_out8(p, v) ((void)outp((p), (v)))
#define hw_in16(p) ((u16)inpw(p))
#define hw_out16(p, v) ((void)outpw((p), (v)))
extern u32 hw_in32(unsigned port);
#pragma aux hw_in32 = ".386" "in eax,dx" "mov edx,eax" "shr edx,16" parm [dx] value [dx ax];
extern void hw_out32(unsigned port, u32 v);
#pragma aux hw_out32 = ".386" "shl ecx,16" "mov cx,ax" "mov eax,ecx" "out dx,eax" parm [dx] [cx ax] modify [ax cx];
static u8 qe_in8(u16 p) {
  static u8 hung;
  if (NE_QEMU > 8 && !hung && st.accesses >= NE_QEMU) {
    u32 t = now32();
    hung = 1;
    while (now32() - t < 50000ul) {
    }
  }
  return (u8)inp(p);
}
static void ne_qemu(void) {
  u32 d;
  for (d = 0; d < 32u; ++d) {
    u32 a = 0x80000000ul | (d << 11);
    hw_out32(0xCF8, a);
    if (hw_in32(0xCFC) != 0x802910ECul)
      continue;
    hw_out32(0xCF8, a | 0x10u);
    hw_out32(0xCFC, 0x8300ul);
    hw_out32(0xCF8, a | 4u);
    hw_out16(0xCFC, 1);
  }
}
