#include <stdio.h>
#include <stdlib.h>
#if defined(__WATCOMC__)
#include <malloc.h>
#endif
#include "dos_it8888.h"
#include "it8dma.h"
#include <dos.h>
#include <i86.h>
#include <string.h>

static u32 far_phys(void IT8_FAR *p) {
#if defined(__WATCOMC__)
  return ((u32)FP_SEG(p) << 4) + (u32)FP_OFF(p);
#else
  return 0;
#endif
}

IT8_STATUS it8_dma_alloc(IT8_CONTEXT *ctx, u32 size) {
#if defined(__WATCOMC__)
  void IT8_FAR *p;
  if (!ctx || size == 0 || size > 0x10000ul)
    return IT8_BAD_PARAM;
  it8_dma_free(ctx);
  p = _fmalloc((size_t)size);
  if (!p)
    return IT8_NO_MEMORY;
  _fmemset(p, 0, (size_t)size);
  ctx->dma.ptr = p;
  ctx->dma.phys = far_phys(p);
  ctx->dma.size = size;
  if (ctx->dma.phys >= 0x01000000ul) {
    it8_dma_free(ctx);
    return IT8_RANGE;
  }
  return IT8_OK;
#else
  (void)ctx;
  (void)size;
  return IT8_NO_MEMORY;
#endif
}

void it8_dma_free(IT8_CONTEXT *ctx) {
#if defined(__WATCOMC__)
  if (ctx && ctx->dma.ptr)
    _ffree(ctx->dma.ptr);
#endif
  if (ctx)
    memset(&ctx->dma, 0, sizeof(ctx->dma));
}

void it8_dma_fill(IT8_CONTEXT *ctx, u32 off, u32 count, u8 val) {
#if defined(__WATCOMC__)
  if (!ctx || !ctx->dma.ptr || off > ctx->dma.size ||
      count > ctx->dma.size - off)
    return;
  _fmemset((u8 IT8_FAR *)ctx->dma.ptr + off, val, (size_t)count);
#else
  (void)ctx;
  (void)off;
  (void)count;
  (void)val;
#endif
}

void it8_dma_write_bytes(IT8_CONTEXT *ctx, u32 off, const u8 *data, u32 count) {
#if defined(__WATCOMC__)
  if (!ctx || !ctx->dma.ptr || !data || off > ctx->dma.size ||
      count > ctx->dma.size - off)
    return;
  _fmemcpy((u8 IT8_FAR *)ctx->dma.ptr + off, data, (size_t)count);
#else
  (void)ctx;
  (void)off;
  (void)data;
  (void)count;
#endif
}

void it8_dma_dump(IT8_CONTEXT *ctx, u32 off, u32 count) {
#if defined(__WATCOMC__)
  u32 i;
  u8 IT8_FAR *p;
  if (!ctx || !ctx->dma.ptr || off > ctx->dma.size ||
      count > ctx->dma.size - off)
    return;
  p = (u8 IT8_FAR *)ctx->dma.ptr + off;
  for (i = 0; i < count; ++i) {
    if ((i & 15) == 0)
      printf("\n%05lX: ", off + i);
    printf("%02X ", p[i]);
  }
  printf("\n");
#else
  (void)ctx;
  (void)off;
  (void)count;
#endif
}

/* ---- it8dos dma: memory below 16 MB for gus8888 (it8dma.h) ---- */

#pragma pack(push, 1)
typedef struct { u32 len; u16 from; u32 from_at; u16 to; u32 to_at; } xms_move;
typedef struct { u8 flag, locks; u32 base_kb, size_kb; } xms_handle;
typedef struct { u8 sig, size; u16 count; xms_handle __far *first; } xms_list;
#pragma pack(pop)

static u16 x_ax, x_bx, x_dx;
static u32 x_edx;
static void (__far *x_entry)(void);
static xms_move x_mv;
static char x_name[16];

static int xms_call(u16 ax, u32 edx) {
  x_ax = ax;
  x_edx = edx;
  _asm {                                /* the compiler moves DS about: DGROUP is where SS is */
    push ds
    push si
    push di
    mov ax, ss
    mov ds, ax
    mov ax, x_ax
    mov edx, x_edx
    mov si, offset x_mv
    call dword ptr x_entry
    mov x_ax, ax
    mov x_bx, bx
    mov x_dx, dx
    pop di
    pop si
    pop ds
  }
  return x_ax == 1;
}

/* the block's name: 1 = read or written */
static int xms_name(u16 handle, int write) {
  x_mv.len = sizeof x_name;
  x_mv.from = write ? 0 : handle;
  x_mv.from_at = write ? (u32)(void __far *)x_name : IT8DMA_NAME_AT;
  x_mv.to = write ? handle : 0;
  x_mv.to_at = write ? IT8DMA_NAME_AT : (u32)(void __far *)x_name;
  return xms_call(0x0B00, 0);
}

static const xms_list __far *x_list;

static const xms_handle __far *xms_nth(u16 n) {
  return (const xms_handle __far *)((const u8 __far *)x_list->first + n * x_list->size);
}

/* the driver's list of blocks, for the log */
static void xms_note(FILE *f) {
  u16 n;
  if (!f || !x_list)
    return;
  for (n = 0; n < x_list->count; ++n) {
    const xms_handle __far *h = xms_nth(n);
    if (h->flag == 1 || h->flag == 2)
      fprintf(f, "  %s %8lu KB at %8lu KB, locked %u\n", h->flag == 1 ? "free" : "used", h->size_kb, h->base_kb, h->locks);
  }
}

/* The driver gives the first free block it has, which can be above 16 MB with one below still free.
   So fill the free ones it takes first, and give them back afterwards. */
static u16 xms_low(u32 *at) {
  u16 hog[40], n_hog = 0, handle = 0, n;
  while (xms_call(0x0900, IT8DMA_KB)) {
    u16 h = x_dx;
    if (!xms_call(0x0C00, h)) {
      xms_call(0x0A00, h);
      break;
    }
    *at = ((u32)x_dx << 16) | x_bx;
    if (*at + IT8DMA_KB * 1024ul <= IT8DMA_LIMIT_KB * 1024ul) {
      handle = h;
      break;
    }
    xms_call(0x0D00, h);
    xms_call(0x0A00, h);
    if (!x_list || n_hog == 40)
      break;
    for (n = 0; n < x_list->count; ++n) {
      const xms_handle __far *x = xms_nth(n);
      if (x->flag == 1 && x->base_kb <= *at >> 10 && (*at >> 10) - x->base_kb < x->size_kb)
        break;
    }
    if (n == x_list->count || !xms_call(0x8900, xms_nth(n)->size_kb))
      break;
    hog[n_hog++] = x_dx;
  }
  while (n_hog)
    xms_call(0x0A00, hog[--n_hog]);
  return handle;
}

/* 0 = there is a block below 16 MB, 2 = none */
int it8_cmd_dma(void) {
  union REGS r;
  struct SREGS sr;
  FILE *f;
  u32 at = 0;
  u16 handle, n;

  r.x.ax = 0x4300;
  int86(0x2F, &r, &r);
  if (r.h.al != 0x80) {
    puts("No XMS driver is loaded: run jemmex load first.");
    return 2;
  }
  segread(&sr);
  r.x.ax = 0x4310;
  int86x(0x2F, &r, &r, &sr);
  x_entry = (void (__far *)(void))MK_FP(sr.es, r.x.bx);

  segread(&sr);
  r.x.ax = 0x4309;                      /* the driver's list of blocks */
  int86x(0x2F, &r, &r, &sr);
  x_list = r.h.al == 0x43 ? (const xms_list __far *)MK_FP(sr.es, r.x.bx) : NULL;
  if (x_list && x_list->size < sizeof(xms_handle))
    x_list = NULL;
  f = fopen("IT8DOS.LOG", "a");
  if (f)
    fprintf(f, "---- it8dos dma, built %s %s\n", __DATE__, __TIME__);
  xms_note(f);
  for (n = 0; x_list && n < x_list->count; ++n) {    /* is ours there from before? */
    const xms_handle __far *x = xms_nth(n);
    if (x->flag == 2 && x->size_kb == IT8DMA_KB && x->base_kb + IT8DMA_KB <= IT8DMA_LIMIT_KB && xms_name(FP_OFF(x), 0) &&
        !memcmp(x_name, IT8DMA_NAME, 8)) {
      printf("128 KB at %lu KB are kept for the sound card's DMA already.\n", x->base_kb);
      if (f)
        fclose(f);
      return 0;
    }
  }

  handle = xms_low(&at);
  memset(x_name, 0, sizeof x_name);
  memcpy(x_name, IT8DMA_NAME, 8);
  if (handle && !xms_name(handle, 1)) {
    xms_call(0x0D00, handle);
    xms_call(0x0A00, handle);
    handle = 0;
  }
  if (f) {
    fprintf(f, handle ? "kept: 128 KB at %lu KB\n" : "nothing below 16 MB (last at %lu KB, error %02X)\n", at >> 10, x_bx & 0xFFu);
    xms_note(f);
    fclose(f);
  }
  if (!handle) {
    puts("No extended memory below 16 MB is left for the sound card's DMA: gus8888 takes 64 KB of DOS memory.");
    return 2;
  }
  printf("128 KB at %lu KB are kept for the sound card's DMA.\n", at >> 10);
  return 0;
}
