/* SPDX-License-Identifier: MIT */
/*
 * HD_QEMU: a card for hd8888q.exe in QEMU, included by it8tsr.h.  QEMU has no
 * 5380, so the UDS-IS11 is core/tests/scsi_card.h, asleep as after power-on, on
 * an ISA8888 at 9000h, or at HDQ_ALIAS: 0x8000u is the one of the other drivers.  Its disk is QEMU's second hard disk (BIOS drive 81h)
 * from sector HDQ_AT on, so that DOS sees no partition table there itself.
 * HDQ_LOSE=n: the chip falls off the bus after n accesses; HDQ_LOST: for good.
 * HDQ_DRIVE: another BIOS drive than 81h.
 * HDQ_GUS: a GUS answers at 246h.
 * HDQ_OPEN: what the setup opened, ISA8888_OPEN_SCSI_280 = port 280h too.
 * HD_IDE: core/tests/ide_card.h at 1E8h in its place, with the same disk.
 * HD_QEMU=n with n > 1: the access after n of them takes 50 ms, as a card that hangs.
 */
#define IT8TSR_NO_PCI
#define IT8TSR_NO_CFG
#define HDQ_AT 64ul
#ifndef HDQ_ALIAS
#define HDQ_ALIAS 0x9000u
#endif
#ifndef HDQ_OPEN
#define HDQ_OPEN 0
#endif
#define HDQ_CARD (HDQ_ALIAS + hq.base)     /* where its key put it */
#ifndef HDQ_DRIVE
#define HDQ_DRIVE 0x81u
#endif
u16 it8_alias = HDQ_ALIAS;
static void say(const char *m);

#pragma pack(push, 1)
static struct { u8 len, zero; u16 n; u16 off, seg; u32 lba, high; } hq_ask = { 16, 0, 1, 0, 0, 0, 0 };
#pragma pack(pop)
/* QEMU is slow at data in the 4 KB page of code that runs, so there is a page between them */
u8 hq_apart[4096] = { 1 };
u8 hq_front[8192 + sizeof(hd_front)] = { 1 };
#define front (*(hd_front *)(hq_front + 4096))
static u8 hq_sec[512];
static u32 hq_lba = 0xFFFFFFFFul;
static u8 hq_dirty;
static u32 hq_lost[2];                /* the CPU's counts the PC's own disk took: not the card's */
static u32 hq_old;                    /* the BIOS's INT 13h, when id8888 /boot has taken it */
extern int hq_int13_at(unsigned fn, void IT8_FAR *ask, u32 old, unsigned drive);
#pragma aux hq_int13_at = ".386" "push ds" "push es" "pop ds" "pushad" "push cx" "push di" "mov bp,sp" "pushf" "call dword ptr [bp]" \
  "lea sp,[bp+4]" "popad" "pop ds" "mov ax,0" "adc ax,0" parm [ax] [es si] [cx di] [dx] value [ax];
#define hq_int13(fn, ask) hq_int13_at((fn), (ask), hq_old ? hq_old : *(u32 IT8_FAR *)MK_FP(0, 0x13 * 4), HDQ_DRIVE)

static void hq_io(int wr) {
  u32 a[2], b[2];
  rdtsc_to(a);
  hq_ask.off = FP_OFF(hq_sec);
  hq_ask.seg = FP_SEG(hq_sec);
  hq_ask.lba = hq_lba + HDQ_AT;
  hq_int13(wr ? 0x4300u : 0x4200u, &hq_ask);
  rdtsc_to(b);
  hq_lost[0] += b[0] - a[0];
}
static u8 *hq_at(u32 lba, u32 at) {
  lba += at >> 9;
  if (lba != hq_lba) {
    if (hq_dirty)
      hq_io(1);
    hq_dirty = 0;
    hq_lba = lba;
    hq_io(0);
  }
  return hq_sec + ((unsigned)at & 511u);
}
static void hq_put(u32 lba, u32 at, u8 v) {
  *hq_at(lba, at) = v;
  hq_dirty = 1;
  if (((unsigned)at & 511u) == 511u) {
    hq_io(1);
    hq_dirty = 0;
  }
}
#ifdef HD_IDE
#undef HDQ_CARD
#define HDQ_CARD (HDQ_ALIAS + 0x5E8u)
#define IC_GET(c, lba, at) (*hq_at((lba), (at)))
#define IC_PUT(c, lba, at, v) hq_put((lba), (at), (v))
#include "../../../core/tests/ide_card.h"
static ide_card hq;
static int hq_reg(u16 p) { return p == HDQ_ALIAS + 0x7EEu ? 8 : p >= HDQ_CARD && p < HDQ_CARD + 8u ? (int)(p - HDQ_CARD) : -1; }
#else
#define SC_GET(c, lba, at) (*hq_at((lba), (at)))
#define SC_PUT(c, lba, at, v) hq_put((lba), (at), (v))
#include "../../../core/tests/scsi_card.h"
static scsi_card hq;
#endif

#ifndef HD_IDE
/* As the DTC436: whoever reads the 53C400's status right behind a write, while the buffer
   runs, has the chip off the bus until its next key.  A look behind a write comes before that
   write is counted (it8bus.h). */
static u32 hq_then;
static int hq_on(u16 p) { return !hq.asleep && p >= HDQ_CARD && p <= HDQ_CARD + 15u; }
#endif
static void hq_hang(void) {
  static u8 hung;
  if (HD_QEMU > 1 && !hung && st.accesses >= HD_QEMU) {
    u32 t = now32();
    hung = 1;
    while (now32() - t < 50000ul) {
    }
  }
}
#ifdef HD_IDE
static u8 hw_in8(u16 p) { hq_hang(); return (u8)(hq_reg(p) < 0 ? 0xFF : ide_rd(&hq, hq_reg(p))); }
static u16 hw_in16(u16 p) { return p == HDQ_CARD ? ide_rd16(&hq) : 0xFFFF; }
static void hw_out8(u16 p, u8 v) { if (hq_reg(p) >= 0) ide_wr(&hq, hq_reg(p), v); }
static void hw_out16(u16 p, u16 v) { if (p == HDQ_CARD) ide_wr16(&hq, v); }
#else
static u8 hw_in8(u16 p) {
  u8 v;
  hq_hang();
#ifdef HDQ_LOSE
  {
    static u8 lost;
    if (!lost && st.accesses >= HDQ_LOSE && !hq.run)
      lost = hq.asleep = 1;
  }
#endif
#ifdef HDQ_GUS
  if (p == HDQ_ALIAS + 0x246u)
    return 0;
#endif
  if (p == HDQ_CARD + 9u && hq.run && st.accesses == hq_then)
    hq.asleep = 1;
  v = hq_on(p) ? sc_read(&hq, (int)(p - HDQ_CARD)) : 0xFF;
  return v;
}
static u16 hw_in16(u16 p) { return hq_on(p) ? sc_read16(&hq, (int)(p - HDQ_CARD)) : 0xFFFF; }
static void hw_out8(u16 p, u8 v) {
#ifdef HDQ_LOST
  if (st.accesses < HDQ_LOSE)
#endif
    sc_key(&hq, (u16)(p & 0x7FFu), v);
  hq_then = st.accesses;
  if (hq_on(p))
    sc_write(&hq, (int)(p - HDQ_CARD), v);
}
static void hw_out16(u16 p, u16 v) {
  hq_then = st.accesses;
  if (hq_on(p))
    sc_write16(&hq, (int)(p - HDQ_CARD), v);
}
#endif

static int hd_qemu(void) {
  static u8 par[0x42];
  par[0] = 0x1A;
  if (hq_int13(0x4800u, par)) {
    say("QEMU has no second hard disk.\r\n");
    return 0;
  }
  memset(&hq, 0, sizeof hq);
#ifdef HD_IDE
  hq.kind[0] = 1;
  hq.spin = 1;
  hq.status = 0x50;
#ifdef HDQ_FLIP
  hq.flip = HDQ_FLIP;
#endif
#else
  hq.drives = 1u << 2;
  hq.asleep = hq.wide = hq.drops = hq.early_irq = hq.attention = 1;
  hq.refuse = 50;
#endif
  hq.disk = hq_sec;
  hq.blocks = *(u32 *)(par + 16) - HDQ_AT;
  return 1;
}
