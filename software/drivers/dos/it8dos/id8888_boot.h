/* SPDX-License-Identifier: MIT */
/*
 * id8888_boot.h - `id8888 /boot` and `hd8888 /boot`: end DOS and start the PC from the IDE or
 * SCSI disk; `/sys` makes the disk ready for it.  Part of hd8888.c, in the segment TRANS_TEXT; what stays in memory is id8888_int13.h.
 *
 * The PC's BIOS cannot start from a card behind an ISA8888: it knows neither the bridge nor
 * the port.  So a stick with DOS starts first, `it8dos setup` sets the bridge up, and this
 * puts the PC back to where the BIOS was right before it started DOS, with one hard disk more:
 *
 *   - the interrupts that DOS took from the BIOS are the BIOS's again (DOS keeps them at
 *     0070:0100, for INT 19h), and all others of DOS do nothing;
 *   - the BIOS's own data area, which FreeDOS moves down to gain memory, goes back to its place;
 *   - a copy of the part of this program that stays goes to the end of the memory below 640 KB;
 *   - the disk's first sector is loaded and started, as the BIOS does.
 *
 * A driver in DOS's memory that took a hardware or BIOS interrupt would be called after it is
 * gone, so then nothing is done.  The same with a memory manager like JEMMEX.
 */
extern u16 bt_msw(void);
#pragma aux bt_msw = ".286" "smsw ax" value [ax];

#define IVT(n) (*(u32 IT8_FAR *)MK_FP(0, (n) * 4u))
#define BDA16(o) (*(u16 IT8_FAR *)MK_FP(0x40, (o)))
#define BT_KEPT 5u

/* `/boot` of this program started this DOS: its block, or NULL.  The other program's is another disk. */
static hd_block IT8_FAR *bt_here(void) {
  union REGS q;
  struct SREGS s;
  hd_block IT8_FAR *b;
  memset(&s, 0, sizeof s);
  q.x.ax = 0x8813;
  q.x.bx = 0x4449;
  q.x.cx = 0;
  q.x.dx = 0x80;
  int86x(0x13, &q, &q, &s);
  if (q.x.bx != 0x8813u || q.x.cx != BT_KIND)
    return NULL;
  b = (hd_block IT8_FAR *)MK_FP(s.es, q.x.dx);
  return b->version == HD_VERSION ? b : NULL;
}

/* An address in the memory that DOS has now? */
static int bt_in_dos(u32 v, u16 top) {
  u32 a = ((v >> 16) << 4) + (v & 0xFFFFul);
  return a >= 0x600ul && a < (u32)top * 1024u;
}

/* The handler before DOS's own: with STACKS= in CONFIG.SYS DOS puts one of its own in front
   of each hardware interrupt.  Those have a head as IBM's sharing rules want it (EBh 10h, the
   old address, "KB"), or in FreeDOS a call and behind it the old address. */
static u32 bt_before(u32 v, u16 top) {
  int n;
  for (n = 0; n < 8 && bt_in_dos(v, top); ++n) {
    const u8 IT8_FAR *b = (const u8 IT8_FAR *)v;
    if (b[0] == 0xEBu && b[1] == 0x10u && *(const u16 IT8_FAR *)(b + 6) == 0x424Bu)
      v = *(const u32 IT8_FAR *)(b + 2);
    else if ((v >> 16) == 0x70ul && b[0] == 0xE8u)
      v = *(const u32 IT8_FAR *)(b + 3);
    else
      break;
  }
  return v;
}

static int bt_seek(int f, u16 at) {
  union REGS q;
  q.x.ax = 0x4200;
  q.x.bx = f;
  q.x.cx = 0;
  q.x.dx = at;
  int86(0x21, &q, &q);
  return q.x.cflag != 0;
}

/* The disk's first sector: does the PC start from it?  hd.first, hd.size: that partition. */
static int bt_look(void) {
  u8 *b = hd.stk;
  int i;
  if (disk_read(&hd.disk, 0, 1, b) != 0) {
    say("The disk's first sector cannot be read.\r\n");
    return 0;
  }
  for (i = 446; i < 510 && b[i] != 0x80u; i += 16) {
  }
  if (b[510] != 0x55u || b[511] != 0xAAu || i >= 510) {
    say("The disk has no partition to start from. " HD_ME " /sys makes its DOS partition one.\r\n");
    return 0;
  }
  hd.first = *(u32 *)(b + i + 8);
  hd.size = *(u32 *)(b + i + 12);
  if (hd.first >= hd.disk.total || disk_read(&hd.disk, hd.first, 1, b) != 0 || b[510] != 0x55u || b[511] != 0xAAu) {
    say("The partition does not start with a boot sector.\r\n");
    return 0;
  }
  /* heads and sectors as the partition was made for */
  if (*(u16 *)(b + 11) == 512u && *(u16 *)(b + 24) && *(u16 *)(b + 24) <= 63u && *(u16 *)(b + 26) && *(u16 *)(b + 26) <= 255u) {
    bt_secs = *(u16 *)(b + 24);
    bt_heads = *(u16 *)(b + 26);
  }
  return 1;
}

/* `/sys`: the start code of ISAIDE /FORMAT and ISASCSI /FORMAT on a disk that has a DOS
   partition already.  Files and tables stay; KERNEL.SYS is for the user to copy. */
static int bt_sys(void) {
  u8 *b = hd.stk;
  int i;
  if (!find_partition())
    return 1;
  if (hd.type != 4 && hd.type != 6 && hd.type != 0x0E) {
    say("Only a FAT16 partition can start.\r\n");
    return 1;
  }
  if (disk_read(&hd.disk, hd.first, 1, b) != 0 || memcmp(b + 54, "FAT16", 5) || b[38] != 0x29u) {
    say("The partition is not FAT16.\r\n");
    return 1;
  }
  b[0] = 0xEB;
  b[1] = 0x3C;
  b[2] = 0x90;
  *(u32 *)(b + 28) = hd.first;
  b[36] = 0x80;
  memset(b + 62, 0, 448);
  memcpy(b + 62, fat16_boot, sizeof fat16_boot);
  if (disk_write(&hd.disk, hd.first, 1, b) != 0 || disk_read(&hd.disk, 0, 1, b) != 0)
    goto bad;
  memset(b, 0, 440);
  memcpy(b, fat16_mbr, sizeof fat16_mbr);
  for (i = 446; i < 510; i += 16)
    b[i] = (u8)(*(u32 *)(b + i + 8) == hd.first && b[i + 4] == hd.type ? 0x80 : 0);
  if (disk_write(&hd.disk, 0, 1, b) != 0)
    goto bad;
  say("The disk can start DOS now, once KERNEL.SYS and COMMAND.COM are on it.\r\n");
  return 0;
bad:
  say("The disk's first sectors cannot be written.\r\n");
  return 1;
}

/* This program's file: where the values stand that depend on where it is loaded.  Those in the
   first `len` bytes, in hd.stk as offset and segment; how many, or -1. */
static int bt_fixups(u32 len) {
  unsigned seg = *(u16 IT8_FAR *)MK_FP(_psp, 0x2C), n, got, k = 0;
  const char __far *e = (const char __far *)MK_FP(seg, 0);
  u16 h[14], r[2];
  u16 *to = (u16 *)hd.stk;
  int f;
  if (!seg)
    return -1;
  while (*e)
    e += _fstrlen(e) + 1u;
  if (_dos_open(e + 3, 0, &f))        /* behind the variables: a count, then the name */
    return -1;
  if (_dos_read(f, h, sizeof h, &got) || got != sizeof h || h[0] != 0x5A4Du || bt_seek(f, h[12]))
    k = 0xFFFFu;
  for (n = 0; k != 0xFFFFu && n < h[3]; ++n) {
    if (_dos_read(f, r, 4, &got) || got != 4u || k >= HD_STACK / 4u) {
      k = 0xFFFFu;
      break;
    }
    if (((u32)r[1] << 4) + r[0] >= len)
      continue;
    to[2 * k] = r[0];
    to[2 * k + 1] = r[1];
    ++k;
  }
  _dos_close(f);
  return (int)k;
}

/* The disk is open. */
static int bt_start(void) {
  static const u8 hw[] = { 0x05, 0x08, 0x09, 0x0A, 0x0B, 0x0C, 0x0D, 0x0E, 0x0F, 0x10, 0x11, 0x12, 0x13, 0x14, 0x15,
                           0x16, 0x17, 0x1A, 0x1C, 0x40, 0x42, 0x70, 0x71, 0x72, 0x73, 0x74, 0x75, 0x76, 0x77 };
  static const u8 kept[BT_KEPT] = { 0x10, 0x13, 0x15, 0x19, 0x1B };
  u8 IT8_FAR *save = (u8 IT8_FAR *)MK_FP(0x70, 0x100);
  static u32 was[sizeof hw];
  u32 old[BT_KEPT], len, v;
  u16 img = _psp + 0x10u, to, top, ebda = BDA16(0x0E), ebda_kb = 0, ebda_to = 0, delta;
  int i, k, n, bad = 0;
  void (__far *go)(void);
  if (bt_msw() & 1u) {
    say("A memory manager such as JEMMEX or EMM386 is loaded. Restart the stick without it.\r\n");
    return 1;
  }
  if (!bt_look())
    return 1;
  top = BDA16(0x13);
  for (i = 0; i < (int)BT_KEPT; ++i) {
    if (save[5 * i] != kept[i]) {
      say("This DOS does not keep the BIOS's interrupts. Use FreeDOS on the stick.\r\n");
      return 1;
    }
    old[i] = *(u32 IT8_FAR *)(save + 5 * i + 1);
  }
  /* FreeDOS moved the BIOS's data down?  Then it goes back to the end of the 640 KB. */
  if (ebda && ebda < 0xA000u) {
    ebda_kb = *(u8 IT8_FAR *)MK_FP(ebda, 0);
    if (ebda < (0xA000u - ebda_kb * 64u) && ebda < top * 64u) {
      ebda_to = 0xA000u - ebda_kb * 64u;
      if (!ebda_kb || ebda_kb > 64u) {
        say("The BIOS's data area is not where it should be.\r\n");
        return 1;
      }
      top = 640u - ebda_kb;
    }
  }
  for (i = 0; i < (int)sizeof hw; ++i) {
    v = bt_before(IVT(hw[i]), top);
    for (k = 0; k < (int)BT_KEPT; ++k)
      if (kept[k] == hw[i])
        v = old[k];
    was[i] = v;
    if (bt_in_dos(v, top)) {
      if (!bad++)
        say("A driver in memory has these interrupts:");
      say_n(" ", hw[i], 16);
    }
  }
  if (bad) {
    say("\r\nStart the PC from the stick again without it: F5 at the start leaves all of them out.\r\n");
    return 1;
  }
  len = (((u32)(FP_SEG(&hd) - img)) << 4) + _STACKLOW;
  bt_kb = top - (u16)((len + 1023u) / 1024u);
  to = bt_kb * 64u;
  if (to < FP_SEG((void __far *)bt_look) + 0x1000u) {
    say("Not enough memory below 640 KB.\r\n");
    return 1;
  }
  n = bt_fixups(len);
  if (n < 0) {
    say("This program's own file cannot be read.\r\n");
    return 1;
  }
  hd.version = HD_VERSION;
  hd.port = it8_alias;
  bt_total = hd.disk.total;
  bt_old = (void (__interrupt __far *)())old[1];
  busy = 0;
  delta = to - img;
  go = (void (__far *)(void))MK_FP(FP_SEG((void __far *)bt_go) + delta, FP_OFF((void __far *)bt_go));
  say("Starting from ");
  say(hd.disk.name);
  say_n(" (", hd.size / 2048u, 10);
  say(" MB) ...\r\n");
  bdos(0x0D, 0, 0);                   /* what waits in DOS's buffers goes out */

  _disable();
  if (ebda_to) {
    for (i = 0; i < (int)ebda_kb; ++i)
      _fmemcpy(MK_FP(ebda_to + i * 64u, 0), MK_FP(ebda + i * 64u, 0), 1024);
    BDA16(0x0E) = ebda_to;
  }
  for (v = 0; v < len; v += 1024u)
    _fmemcpy(MK_FP(to + (u16)(v >> 4), 0), MK_FP(img + (u16)(v >> 4), 0), 1024);
  for (i = 0; i < n; ++i)
    *(u16 IT8_FAR *)MK_FP(to + ((u16 *)hd.stk)[2 * i + 1], ((u16 *)hd.stk)[2 * i]) += delta;
  /* the diskette's timings: DOS has its own copy of them */
  if (bt_in_dos(IVT(0x1E), top)) {
    _fmemcpy(MK_FP(0, 0x522), (void IT8_FAR *)IVT(0x1E), 11);
    IVT(0x1E) = 0x00000522ul;
  }
  for (i = 0; i < (int)sizeof hw; ++i)
    IVT(hw[i]) = was[i];
  for (i = 0; i < (int)BT_KEPT; ++i)
    IVT(kept[i]) = old[i];
  /* what is left of DOS's: an IRET that is not in its memory */
  *(u8 IT8_FAR *)MK_FP(0, 0x52F) = 0xCF;
  for (i = 0; i < 256; ++i)
    if (bt_in_dos(IVT(i), top) || (i >= 0x20 && i < 0x40))
      IVT(i) = i < 0x60 || i >= 0x70 ? 0x0000052Ful : 0;
  (*go)();
  return 1;
}
