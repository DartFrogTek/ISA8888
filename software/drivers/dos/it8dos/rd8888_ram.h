/* SPDX-License-Identifier: MIT */
/* rd8888_ram.h - the disk of rd8888.c: sectors in a block of extended memory (XMS). */
#define DISK ram_disk
#define DISK_MAX 64u
#define HD_NAME "RD8888"
#define HD_ME "rd8888"
#define HD_KIND "RAM"
#define HD_LOOK 0u
#define RAM_KB 24576u

typedef struct ram_disk {
  char name[16];
  u32 total, n_read, n_written;
  u16 handle;
  u8 key, gone;
  const char *why;
} ram_disk;

#pragma pack(push, 1)
typedef struct xms_move {
  u32 len;
  u16 from;                  /* 0 = `from_at` is segment:offset */
  u32 from_at;
  u16 to;
  u32 to_at;
} xms_move;
#pragma pack(pop)
static u32 xms;              /* the driver's entry point */

/* AX = 1 and DX as the driver leaves them: DX:AX */
extern u32 xms_call(u32 entry, u8 fn, u16 dx, void __far *si);
#pragma aux xms_call = \
  "push ds" \
  "push bp" \
  "push cx" \
  "push di" \
  "mov bp,sp" \
  "push es" \
  "pop ds" \
  "call dword ptr [bp]" \
  "mov sp,bp" \
  "add sp,4" \
  "pop bp" \
  "pop ds" \
  parm [cx di] [ah] [dx] [es si] \
  value [dx ax] \
  modify [bx cx si di es];
static xms_move mv;

static int ram_move(ram_disk *d, u32 lba, unsigned n, u32 mem, int wr) {
  if (lba >= d->total || n > d->total - lba)
    return 1;
  mv.len = n * 512ul;
  mv.from = wr ? 0 : d->handle;
  mv.from_at = wr ? mem : lba * 512ul;
  mv.to = wr ? d->handle : 0;
  mv.to_at = wr ? lba * 512ul : mem;
  if ((u16)xms_call(xms, 0x0B, 0, &mv) != 1u) {
    d->why = "the memory driver refuses";
    return 1;
  }
  if (wr)
    d->n_written += n;
  else
    d->n_read += n;
  return 0;
}
static int disk_read(ram_disk *d, u32 lba, unsigned n, u8 IT8_FAR *to) { return ram_move(d, lba, n, (u32)to, 0); }
static int disk_write(ram_disk *d, u32 lba, unsigned n, const u8 IT8_FAR *from) { return ram_move(d, lba, n, (u32)from, 1); }
