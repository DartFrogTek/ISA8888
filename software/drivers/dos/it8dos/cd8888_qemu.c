/* SPDX-License-Identifier: MIT */
/*
 * CD_QEMU: a card for cd8888q.exe in QEMU, included by it8tsr.h.  QEMU has no
 * Panasonic drive, so it is the PicoGUS of core/tests/pgus_card.h at 8250h.  Its
 * disc is QEMU's second hard disk (BIOS drive 81h), an .iso file as it is, and
 * behind that two pieces of music of 60 and 5 seconds.
 * SET CDTEST=n: after n sectors another disc is reported once.
 * CD_QEMU=n with n > 1: the access after n of them takes 50 ms, as a card that hangs.
 */
#define IT8TSR_NO_PCI
#define IT8TSR_CFG
u16 it8_alias = 0x8000u;
static void say(const char *m);

#pragma pack(push, 1)
static struct { u8 len, zero; u16 n; u16 off, seg; u32 lba, high; } cq_ask = { 16, 0, 4, 0, 0, 0, 0 };
#pragma pack(pop)
static u8 cq_sec[2048];
static u32 cq_lba = 0xFFFFFFFFul, cq_lost;   /* the CPU's counts the PC's own disk took: not the card's */
static u32 cq_read, cq_change;
extern int cq_int13(unsigned fn, void *ask);
#pragma aux cq_int13 = ".386" "push ds" "pushad" "mov dl,81h" "int 13h" "popad" "pop ds" "mov ax,0" "adc ax,0" parm [ax] [si] value [ax];

static u8 cq_byte(u32 lba, int i);
#define PC_SECTOR(lba, i) cq_byte((lba), (i))
#include "../../../core/tests/pgus_card.h"
static pgus_card cq;
static u8 cq_byte(u32 lba, int i) {
  if (lba != cq_lba) {
    u32 t = tsc_low();
    cq_lba = lba;
    cq_ask.off = FP_OFF(cq_sec);
    cq_ask.seg = FP_SEG(cq_sec);
    cq_ask.lba = lba * 4ul;
    cq_int13(0x4200u, &cq_ask);
    cq_lost += tsc_low() - t;
    if (++cq_read == cq_change)
      cq.cd_err = 0x11;
  }
  return cq_sec[i];
}
#define BUS_LOST(n) ((n) -= cq_lost, cq_lost = 0)

static u8 hw_in8(u16 p) {
  static u8 hung;
  u8 v = 0xFF;
  if (CD_QEMU > 1 && !hung && st.accesses >= CD_QEMU) {
    u32 t = now32();
    hung = 1;
    while (now32() - t < 50000ul) {
    }
  }
  if ((p & 0x3FFu) == 0x250u && cq.sel)
    return pc_data(&cq);              /* quicker */
  (void)pc_rd(&cq, (u16)(p & 0x3FFu), &v, 0);   /* the time counts for commands only */
  return v;
}
static void hw_out8(u16 p, u8 v) { (void)pc_wr(&cq, (u16)(p & 0x3FFu), v, now32()); }
#define hw_in16(p) ((u16)hw_in8(p))
#define hw_out16(p, v) hw_out8((p), (u8)(v))
static u32 hw_in32(u16 p) { (void)p; return 0; }
static void hw_out32(u16 p, u32 v) { (void)p; (void)v; }
#pragma code_seg("TRANS_TEXT", "TRANS")
static int cd_qemu(void) {
  static u8 par[0x42];
  const char IT8_FAR *e = trans_env("CDTEST");
  par[0] = 0x1A;
  if (cq_int13(0x4800u, par)) {
    say("QEMU has no second hard disk.\r\n");
    return 0;
  }
  if (e)
    while (*e >= '0' && *e <= '9')
      cq_change = cq_change * 10u + (u32)(*e++ - '0');
  cq.has = 0x40;
  cq.cd = 0x250;
  cq.disc = 1;
  cq.cd_n = 3;
  cq.cd_audio = 6;
  cq.cd_start[1] = *(u32 *)(par + 16) / 4u;
  cq.cd_start[2] = cq.cd_start[1] + 60u * 75u;
  cq.cd_start[3] = cq.cd_start[2] + 5u * 75u;
  return 1;
}
#pragma code_seg()
