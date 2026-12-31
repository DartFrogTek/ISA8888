/* SPDX-License-Identifier: MIT */
/*
 * id8888_int13.h - the part of id8888 and hd8888 that stays in memory after their `/boot`:
 * the IDE or SCSI disk as the PC's first hard disk.  The BIOS's own hard disks move up by
 * one (80h answers as 81h), diskettes stay.
 *
 * It runs in a copy of the program at the end of the memory below 640 KB, which the
 * DOS that starts from the disk never gets (id8888_boot.h).
 *
 * AX = 8813h, BX = 4449h, DL = 80h: is it there?  Then BX = 8813h, ES:DX = its hd_block,
 * CX = 1 for an IDE disk, 2 for a SCSI disk, SI = the port block of its ISA8888.
 * With CX:SI = a block of it8share.h the disk takes its turns with the other drivers
 * from then on; the first of them to load does this (share_open).
 */
static void (__interrupt __far *bt_old)();
static u32 bt_total;
static u16 bt_heads = 255, bt_secs = 63;
static u8 bt_last;                    /* INT 13h function 01h */
static u16 bt_kb;                     /* the memory below 640 KB that DOS is told */
static struct { u16 ax, bx, cx, dx, si, di, ds, es, fl; } rg;

/* INT 13h of the BIOS with the registers in rg. */
extern void bt_bios(u32 old, void IT8_FAR *regs);
#pragma aux bt_bios = \
  ".386" \
  "pushad" \
  "push es" \
  "push ds" \
  "push es" \
  "pop ds" \
  "push si" \
  "push dx" \
  "push ax" \
  "mov bp,sp" \
  "mov ax,[si]" \
  "mov bx,[si+2]" \
  "mov cx,[si+4]" \
  "mov dx,[si+6]" \
  "mov di,[si+10]" \
  "mov es,[si+14]" \
  "push word ptr [si+12]" \
  "mov si,[si+8]" \
  "pop ds" \
  "pushf" \
  "call dword ptr [bp]" \
  "pushf" \
  "push ds" \
  "push si" \
  "mov ds,[bp+8]" \
  "mov si,[bp+4]" \
  "mov [si],ax" \
  "mov [si+2],bx" \
  "mov [si+4],cx" \
  "mov [si+6],dx" \
  "mov [si+10],di" \
  "mov [si+14],es" \
  "pop word ptr [si+8]" \
  "pop word ptr [si+12]" \
  "pop word ptr [si+16]" \
  "mov sp,bp" \
  "add sp,6" \
  "pop ds" \
  "pop es" \
  "popad" \
  parm [dx ax] [es si];

extern void bt_tty(u8 ch);
#pragma aux bt_tty = "push bp" "mov ah,14" "mov bx,7" "int 10h" "pop bp" parm [al] modify [ax bx];
static void bt_say(const char __far *m) {
  while (*m)
    bt_tty((u8)*m++);
}
static void bt_num(u32 n) {
  char t[12];
  int i = 11;
  t[11] = 0;
  do
    t[--i] = (char)('0' + (int)(n % 10u));
  while (n /= 10u);
  bt_say(t + i);
}
/* DOS only says "General failure", and nothing can be loaded any more to ask: say
   it once, if the screen shows text. */
static void bt_why(void) {
  static u8 said;
  u8 mode = *(volatile u8 IT8_FAR *)MK_FP(0x40, 0x49);
  if (said || (mode > 3u && mode != 7u))
    return;
  said = 1;
  bt_say("\r\n" HD_ME ": ");
  bt_say(hd.disk.why ? hd.disk.why : "the disk failed");
  if (st.slow_us) {
    bt_say(", one took ");
    bt_num(st.slow_us);
    bt_say(" us at port ");
    bt_num(st.slow_port);
  } else if (st.stopped) {
    bt_say(", a sound upload did not end in 2 s");
  } else if (stopped) {
    bt_say(", another driver stopped the ISA8888");
  }
  bt_say(". Switch the PC off at the wall for 30 s.\r\n");
}

/* `n` sectors; how many were done in *done */
static u8 bt_move(int wr, u32 lba, unsigned n, u16 bseg, u16 boff, u16 *done) {
  u32 t = (u32)p_now(NULL);
  int rc = 0;
  unsigned m;
  *done = 0;
  if (lba >= bt_total || n > bt_total - lba)
    return 4;                         /* not on the disk */
  if (wr && hd.readonly)
    return 3;
  while (n) {
    bseg += boff >> 4;
    boff &= 15u;
    m = n > DISK_MAX ? DISK_MAX : n;
    rc = wr ? disk_write(&hd.disk, lba, m, (const u8 IT8_FAR *)MK_FP(bseg, boff))
            : disk_read(&hd.disk, lba, m, (u8 IT8_FAR *)MK_FP(bseg, boff));
    if (rc)
      break;
    *done += m;
    lba += m;
    n -= m;
    bseg += m * 32u;
  }
  t = (u32)p_now(NULL) - t;
  if (wr)
    st.us_write += t;
  else
    st.us_read += t;
  if (!rc)
    return 0;
  if (rc < 0)
    bt_why();
  st.errors++;
  st.last_fn = (u8)(wr ? 8 : 4);
  st.last_err = (u16)(rc < 0 || hd.disk.key == 2 ? RQ_ERR(E_NOT_READY) : wr ? hd.disk.key == 7 ? RQ_ERR(E_PROTECT) : RQ_ERR(E_WRITE) : RQ_ERR(E_READ));
  return (u8)(rc < 0 || hd.disk.key == 2 ? 0xAA : wr ? hd.disk.key == 7 ? 3 : 0xCC : 0x10);
}

/* The whole answer in rg, for drive 80h. */
static void __far bt_work(void) {
  u8 fn = (u8)(rg.ax >> 8), err = 0;
  u16 done;
  u32 n;
  _enable();                  /* as a BIOS does: under a DOS extender DOS often calls with interrupts off,
                                 and a sound program's would wait for the whole read */
  st.calls++;
  switch (fn) {
  case 0x00: case 0x09: case 0x0C: case 0x0D: case 0x10: case 0x11: case 0x14: case 0x47:
    break;                            /* reset, seek, ready ... */
  case 0x01:
    err = bt_last;
    break;
  case 0x02: case 0x03: case 0x04: {
    u16 c = (u16)((rg.cx >> 8) | ((rg.cx & 0xC0u) << 2)), h = (u16)(rg.dx >> 8), s = (u16)(rg.cx & 63u), k = (u16)(rg.ax & 0xFFu);
    done = 0;
    if (!s || s > bt_secs || h >= bt_heads || !k || k > 128u)
      err = 1;
    else if (fn == 4)
      done = k;
    else
      err = bt_move(fn == 3, ((u32)c * bt_heads + h) * bt_secs + s - 1u, k, rg.es, rg.bx, &done);
    rg.ax = done;
    break;
  }
  case 0x08:
    n = bt_total / ((u32)bt_heads * bt_secs);
    if (n > 1024ul)
      n = 1024;
    --n;
    rg.cx = (u16)((((u16)n & 0xFFu) << 8) | (((u16)n >> 2) & 0xC0u) | bt_secs);
    rg.dx = (u16)(((bt_heads - 1u) << 8) | *(volatile u8 IT8_FAR *)MK_FP(0x40, 0x75));
    rg.bx &= 0xFF00u;
    rg.ax = 0;
    break;
  case 0x15:                          /* a hard disk, and its sectors */
    rg.cx = (u16)(bt_total >> 16);
    rg.dx = (u16)bt_total;
    rg.ax = 0x0300;
    rg.fl &= ~1u;
    bt_last = 0;
    return;
  case 0x41:
    if (rg.bx != 0x55AAu) {
      err = 1;
      break;
    }
    rg.bx = 0xAA55u;
    rg.cx = 1;                        /* 42h to 44h, 47h, 48h */
    rg.ax = 0x2100;
    rg.fl &= ~1u;
    bt_last = 0;
    return;
  case 0x42: case 0x43: case 0x44: {
    u16 IT8_FAR *k = (u16 IT8_FAR *)MK_FP(rg.ds, rg.si);
    done = 0;
    if ((k[0] & 0xFFu) < 16u || !k[1] || k[1] > 128u || *(u32 IT8_FAR *)(k + 2) == 0xFFFFFFFFul)
      err = 1;
    else if (*(u32 IT8_FAR *)(k + 6))
      err = 4;
    else if (fn == 0x44)
      done = k[1];
    else
      err = bt_move(fn == 0x43, *(u32 IT8_FAR *)(k + 4), k[1], k[3], k[2], &done);
    k[1] = done;
    break;
  }
  case 0x48: {
    u16 IT8_FAR *k = (u16 IT8_FAR *)MK_FP(rg.ds, rg.si);
    if (k[0] < 26u) {
      err = 1;
      break;
    }
    k[0] = 26;
    k[1] = 2;                         /* cylinders, heads and sectors are right */
    *(u32 IT8_FAR *)(k + 2) = bt_total / ((u32)bt_heads * bt_secs);
    *(u32 IT8_FAR *)(k + 4) = bt_heads;
    *(u32 IT8_FAR *)(k + 6) = bt_secs;
    *(u32 IT8_FAR *)(k + 8) = bt_total;
    *(u32 IT8_FAR *)(k + 10) = 0;
    k[12] = 512;
    break;
  }
  default:
    err = 1;
    break;
  }
  if (fn != 0x08 || err)
    rg.ax = (u16)((rg.ax & 0xFFu) | ((u16)err << 8));
  bt_last = err;
  if (err)
    rg.fl |= 1u;
  else
    rg.fl &= ~1u;
}

/* From here on every access by the rules of it8share.h. */
static void bt_share(u32 block) {
  unsigned fl = irq_off();
  sh = (it8sh_t)block;
  sh->disks |= IT8SH_BOOT;
#ifdef HD_BASE
  if (hd.disk.isa == 0x320u)
    sh->scsi320 = 1;
#endif
  if (!sh->guard)
    sh->guard = BUS_LOOK;
  be.port_read = p_r8;
  be.port_write = p_w8;
  be.port_read16 = p_r16;
  be.port_write16 = p_w16;
  hd.with = 1;
  irq_back(fl);
}

static void __interrupt __far new13(union INTPACK p) {
  u8 dl = p.h.dl, fn = p.h.ah;
  if (dl < 0x80u)
    _chain_intr(bt_old);
  if (dl == 0x80u && p.w.ax == 0x8813u && p.w.bx == 0x4449u) {
    if (p.w.cx)
      bt_share(((u32)p.w.cx << 16) | p.w.si);
    p.w.bx = 0x8813;
    p.w.cx = BT_KIND;
    p.w.si = it8_alias;
    p.w.es = FP_SEG(&hd);
    p.w.dx = FP_OFF(&hd);
    p.w.flags &= ~1u;
    return;
  }
  if (dl == 0x80u && busy) {          /* an interrupt program came in between */
    p.h.ah = 0xAA;
    p.w.flags |= 1u;
    return;
  }
  if (dl == 0x80u)
    busy = 1;
  rg.ax = p.w.ax; rg.bx = p.w.bx; rg.cx = p.w.cx; rg.dx = p.w.dx;
  rg.si = p.w.si; rg.di = p.w.di; rg.ds = p.w.ds; rg.es = p.w.es;
  rg.fl = p.w.flags;
  if (dl == 0x80u) {
    on_stack(bt_work, (unsigned)FP_OFF(hd.stk) + HD_STACK);
  } else {
    rg.dx--;
    bt_bios((u32)bt_old, &rg);
    if (fn == 0x08) {
      if (!(rg.fl & 1u))
        rg.dx = (rg.dx & 0xFF00u) | *(volatile u8 IT8_FAR *)MK_FP(0x40, 0x75);   /* how many there are */
    } else if (fn != 0x15)
      rg.dx = (rg.dx & 0xFF00u) | dl;
  }
  p.w.ax = rg.ax; p.w.bx = rg.bx; p.w.cx = rg.cx; p.w.dx = rg.dx;
  p.w.si = rg.si; p.w.di = rg.di; p.w.es = rg.es;
  if (dl != 0x80u)
    p.w.ds = rg.ds;
  p.w.flags = (p.w.flags & ~0xD5u) | (rg.fl & 0xD5u);
  if (dl == 0x80u)
    busy = 0;
}

extern void bt_jump(void);
#pragma aux bt_jump = \
  "cli" \
  "xor ax,ax" \
  "mov ds,ax" \
  "mov es,ax" \
  "mov ss,ax" \
  "mov sp,7C00h" \
  "sti" \
  "cld" \
  "xor si,si" \
  "xor di,di" \
  "xor bp,bp" \
  "xor bx,bx" \
  "xor cx,cx" \
  "mov dx,80h" \
  "push ax" \
  "push sp" \
  "retf" \
  aborts;

/* The first thing that runs in the copy: DOS is gone, interrupts are off.  What the
   program set to an address in itself while it ran is set again, now for the copy. */
static void __far __loadds bt_go(void) {
  const char __far *m = "\r\nThe disk's first sector cannot be read any more. Switch the PC off.\r\n";
  be.port_read = o_r8;
  be.port_write = o_w8;
  be.port_read16 = o_r16;
  be.port_write16 = o_w16;
  be.now_us = p_now;
  hd.disk.s.be = &be;
  hd.disk.s.why = hd.disk.why = NULL;
  hd.stats = &st;
  hd.with = 0;
  memset(hd.stk, 0xA5, sizeof hd.stk);
#ifdef HD_QEMU
  hq.disk = hq_sec;
  hq_old = (u32)bt_old;
#endif
  *(volatile u32 IT8_FAR *)MK_FP(0, 0x13 * 4) = (u32)(void (__interrupt __far *)())new13;
  *(volatile u16 IT8_FAR *)MK_FP(0x40, 0x13) = bt_kb;
  ++*(volatile u8 IT8_FAR *)MK_FP(0x40, 0x75);
  _enable();
  if (disk_read(&hd.disk, 0, 1, (u8 IT8_FAR *)MK_FP(0, 0x7C00)) == 0)
    bt_jump();
  bt_say(m);
  for (;;) {
  }
}
