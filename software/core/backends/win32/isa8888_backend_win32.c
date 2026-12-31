/* SPDX-License-Identifier: MIT */
/*
 * Real-hardware backend: DeviceIoControl on \\.\IT8888VDMA (it8888vdma.sys).
 *
 * It uses only IOCTLs the driver already has, in exactly the order
 * it8888ctl's gus-ddma-tone-test uses them:
 *   DMA_WRITE -> DDMA_ARM (MASTER_CLEAR | UNMASK | NO_CFG_INIT, RAM->ISA)
 *   -> DDMA_START -> ... -> DDMA_FINISH
 *
 * One extra piece: a watchdog thread.  The core finishes transfers from the
 * emulator's tick, and an emulator can stall (pause, menu, debugger, a slow
 * disk).  A channel left unmasked past its terminal count is the documented
 * freeze hazard, so if the core misses its deadline the watchdog issues the
 * finish itself.  The driver's queue is sequential, so this is safe against
 * the emulator thread's own IOCTLs.
 */
#include "isa8888_backend_win32.h"

/* ISA8888_NO_DRIVER: the simulator-only DOSBox-X build.  None of the driver
   code below is compiled: no device name, no CreateFile, no IOCTL. */
#if defined(_WIN32) && !defined(ISA8888_NO_DRIVER)

#include "it8888_public.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct win32_ctx {
  HANDLE dev;
  uint32_t mem_first, mem_last;          /* the ISA memory that is open */
  CRITICAL_SECTION lock; /* armed / deadline, and arm+finish ordering */
  HANDLE wd_thread;
  HANDLE wd_stop;
  int armed;
  uint64_t deadline_us;
  volatile LONG wd_fired;
  LARGE_INTEGER qpf;
  uint32_t buf_size;
  uint64_t buf_phys;                     /* logical (bus) address of the DMA buffer */
  int read_armed;                        /* the armed transfer is ISA->RAM (floppy) */
  IT8888_DMA_WRITE *wr;
  IT8888_DDMA_FINISH_RESULT last_finish; /* what the driver saw at the last finish */
  uint8_t *batch;                        /* IOCTL_IT8888_PORT_BATCH buffer */
  uint16_t ddma_base[8];                 /* DDMA slave window per channel (GET_INFO) */
  int no_config;                         /* isa8888_win32_open_no_config: never a config cycle */
  /* Rule 6 (SB, 2026-12-12): no IOCTL that makes the driver do a config cycle
     or a DDMA-window access may be the next bus cycle after a card write.
     The bridge core already reads base+0Ch before its own DDMA calls; this
     catches the watchdog's and close's finishes, and anything else. */
  CRITICAL_SECTION io_lock;              /* guard read + IOCTL as one unit */
  uint16_t g_port;                       /* guard read port (host), 0 = off (GUS) */
  int g_wpend;                           /* the last card access was a write */
  int g_block;                           /* a guard read failed or was slow */
  volatile LONG g_gates;
  volatile LONG g_reads, g_blocks;
  int64_t slow_base;                     /* the driver's count of slow accesses at the open, -1 = none */
  int ring_via_driver;                   /* isa8888_win32_set_ring_via_driver, default 0 */
  int ring_last;                         /* last ring arm: 0 none, 1 port path, 2 driver flag */
  IT8888_VERSION ver;                    /* what the driver reported at open */
  isa8888_card_id card;                  /* which card this is */
  unsigned ch16;                         /* w_dma16_open: the 16-bit channel, 0 = none */
  uint32_t ch16_off, ch16_len;           /* ... its buffer offset for the ring, the ring's bytes */
  uint32_t ch16_mask;                    /* ... the driver's allowed channels before */
  int ch16_undo;
} win32_ctx;

static BOOL raw_ioctl(win32_ctx *c, DWORD code, void *in, DWORD inb, void *out,
                      DWORD outb) {
  DWORD r = 0;
  return DeviceIoControl(c->dev, code, in, inb, out, outb, &r, NULL);
}

static double qpc_ms(win32_ctx *c, LARGE_INTEGER a, LARGE_INTEGER b) {
  return (double)(b.QuadPart - a.QuadPart) * 1000.0 / (double)c->qpf.QuadPart;
}

/* The driver's own count of slow accesses (GET_SAFETY, no bus cycle).  It times
   each access where nothing can interrupt it, so a call that took long here
   while the count stands still means that Windows paused this program.
   -1 = this driver does not time them. */
static int64_t drv_slow_count(win32_ctx *c, int at_open) {
  IT8888_SAFETY s;
  DWORD r = 0;
  memset(&s, 0, sizeof(s));
  if (!DeviceIoControl(c->dev, IOCTL_IT8888_GET_SAFETY, NULL, 0, &s, sizeof(s), &r, NULL) ||
      r < sizeof(s) || s.Version != IT8888_SAFETY_VERSION || (!s.Accesses && !at_open) || s.SlowUs > 20000u ||
      (s.Flags & IT8888_SAFETY_F_LATCHED))
    return -1;
  return (int64_t)s.SlowCount + s.GateStops;
}
static int w_was_slow(void *ctx) {
  win32_ctx *c = (win32_ctx *)ctx;
  int64_t n = drv_slow_count(c, 0);
  return n < 0 || n != c->slow_base;
}
static int too_slow(win32_ctx *c, LARGE_INTEGER t0, LARGE_INTEGER t1) {
  return qpc_ms(c, t0, t1) >= 20.0 && w_was_slow(c);
}

static BOOL dev_ioctl(win32_ctx *c, DWORD code, void *in, DWORD inb, void *out,
                      DWORD outb) {
  BOOL ok;
  LARGE_INTEGER t0, t1;
  if (!c->g_port) {
    /* stop_all refuses every later driver call, guard port or not
       (2026-12-16: the floppy reader has no guard port) */
    if (c->g_block) {
      SetLastError(ERROR_IO_DEVICE);
      return FALSE;
    }
    return raw_ioctl(c, code, in, inb, out, outb);
  }
  EnterCriticalSection(&c->io_lock);
  if (c->g_block) {
    LeaveCriticalSection(&c->io_lock);
    SetLastError(ERROR_IO_DEVICE);
    return FALSE;
  }
  switch (code) {
  case IOCTL_IT8888_PORT_WRITE:
  case IOCTL_IT8888_PORT_BATCH:
  case IOCTL_IT8888_MEM_WRITE:
    ok = raw_ioctl(c, code, in, inb, out, outb);
    /* A write to the IT8888's own DDMA registers (the ring arm's 839Bh mode
       write) is not a card write: stage 7 (21:16) wrote 839Bh and sent
       DDMA_START 4.5 ms later with no guard read between. */
    if (!(code == IOCTL_IT8888_PORT_WRITE && in && inb >= sizeof(IT8888_PORT_ACCESS) &&
          ISA8888_IS_DDMA_REG(((const IT8888_PORT_ACCESS *)in)->Port)))
      c->g_wpend = 1;
    break;
  case IOCTL_IT8888_PORT_READ:
  case IOCTL_IT8888_MEM_READ:
    QueryPerformanceCounter(&t0);
    ok = raw_ioctl(c, code, in, inb, out, outb);
    QueryPerformanceCounter(&t1);
    if (c->g_wpend && (!ok || too_slow(c, t0, t1))) {
      c->g_block = 1;
      InterlockedIncrement(&c->g_blocks);
    } else if (ok) {
      c->g_wpend = 0;
    }
    break;
  case IOCTL_IT8888_DMA_ALLOC: case IOCTL_IT8888_DMA_FREE: case IOCTL_IT8888_DMA_INFO:
  case IOCTL_IT8888_DMA_FILL: case IOCTL_IT8888_DMA_DUMP: case IOCTL_IT8888_DMA_WRITE:
  case IOCTL_IT8888_DMA_CHECK: case IOCTL_IT8888_IRQ_STATUS: case IOCTL_IT8888_WAIT_IRQ:
  case IOCTL_IT8888_TRACE_GET: case IOCTL_IT8888_TRACE_CLEAR: case IOCTL_IT8888_GET_FEATURES:
  case IOCTL_IT8888_GET_VERSION:
    ok = raw_ioctl(c, code, in, inb, out, outb); /* host memory / driver state only */
    break;
  default:
    /* No guard read before a FINISH (rule 2: nothing between a block end and
       its finish); the gate below still runs. */
    if (c->g_wpend && code != IOCTL_IT8888_DDMA_FINISH) {
      IT8888_PORT_ACCESS a;
      BOOL gok;
      memset(&a, 0, sizeof(a));
      a.Port = c->g_port;
      a.Width = 1;
      QueryPerformanceCounter(&t0);
      gok = raw_ioctl(c, IOCTL_IT8888_PORT_READ, &a, sizeof(a), &a, sizeof(a));
      QueryPerformanceCounter(&t1);
      InterlockedIncrement(&c->g_reads);
      if (!gok || too_slow(c, t0, t1)) {
        c->g_block = 1;
        InterlockedIncrement(&c->g_blocks);
        LeaveCriticalSection(&c->io_lock);
        SetLastError(ERROR_IO_DEVICE);
        return FALSE;
      }
      c->g_wpend = 0;
      /* 2026-12-13: a config cycle 4.5 ms after the guard read still wedged;
         every clean case had 12-20 ms.  Stay off the bus 10 ms. */
      {
        LARGE_INTEGER t2;
        do { QueryPerformanceCounter(&t2); } while (qpc_ms(c, t1, t2) < 10.0);
      }
    }
    if (code == IOCTL_IT8888_DDMA_ARM || code == IOCTL_IT8888_DDMA_FINISH) {
      /* Finish/arm gate (2026-12-12 19:51 froze in a FINISH): one timed raw
         config read first.  A slow or refused one means the IT8888 is wedged,
         and the driver's ARM/FINISH chain (settle read, window writes, config
         retries) is what freezes the PC: refuse it and every later IOCTL. */
      IT8888_CFG_ACCESS ca;
      BOOL gok;
      memset(&ca, 0, sizeof(ca));
      ca.Offset = 0;
      ca.Width = 4;
      ca.Reserved = IT8888_CFG_FLAG_RAW;
      QueryPerformanceCounter(&t0);
      gok = raw_ioctl(c, IOCTL_IT8888_CFG_READ, &ca, sizeof(ca), &ca, sizeof(ca));
      QueryPerformanceCounter(&t1);
      InterlockedIncrement(&c->g_gates);
      if (!gok || too_slow(c, t0, t1)) {
        c->g_block = 1;
        InterlockedIncrement(&c->g_blocks);
        LeaveCriticalSection(&c->io_lock);
        SetLastError(ERROR_IO_DEVICE);
        return FALSE;
      }
      c->g_wpend = 0; /* a config cycle answered since the last write */
    }
    ok = raw_ioctl(c, code, in, inb, out, outb);
    break;
  }
  LeaveCriticalSection(&c->io_lock);
  return ok;
}

static uint64_t w_now_us(void *ctx) {
  win32_ctx *c = (win32_ctx *)ctx;
  LARGE_INTEGER t;
  QueryPerformanceCounter(&t);
  return (uint64_t)((t.QuadPart / c->qpf.QuadPart) * 1000000ll +
                    ((t.QuadPart % c->qpf.QuadPart) * 1000000ll) /
                        c->qpf.QuadPart);
}

/* Exact sleep: Sleep() alone can overshoot by a whole scheduler tick, and the
   GUS upload timing (time from TC to finish) depends on it.  Sleep most of
   it, spin the rest on the performance counter. */
static void w_sleep_ms(void *ctx, uint32_t ms) {
  uint64_t end = w_now_us(ctx) + (uint64_t)ms * 1000u;
  if (ms >= 3)
    Sleep(ms - 2);
  while (w_now_us(ctx) < end)
    YieldProcessor();
}

static void w_spin_us(void *ctx, uint32_t us) {
  uint64_t end = w_now_us(ctx) + us;
  while (w_now_us(ctx) < end)
    YieldProcessor();
}

/* n port writes in one IOCTL_IT8888_PORT_BATCH call (writes only, no delays). */
static int w_port_batch(void *ctx, const isa8888_port_op *ops, unsigned n) {
  win32_ctx *c = (win32_ctx *)ctx;
  IT8888_PORT_BATCH_HEADER *h = (IT8888_PORT_BATCH_HEADER *)c->batch;
  IT8888_PORT_BATCH_OP *o = (IT8888_PORT_BATCH_OP *)(h + 1);
  unsigned i;
  if (n > ISA8888_BATCH_MAX || n > IT8888_BATCH_MAX_OPS)
    return -1;
  memset(h, 0, sizeof(*h));
  h->Version = IT8888_BATCH_VERSION;
  h->Count = n;
  for (i = 0; i < n; ++i) {
    memset(&o[i], 0, sizeof(o[i]));
    o[i].Port = ops[i].port;
    o[i].Width = ops[i].width;
    o[i].Flags = IT8888_BATCH_OP_WRITE;
    o[i].Value = ops[i].value;
  }
  return dev_ioctl(c, IOCTL_IT8888_PORT_BATCH, h,
                   (DWORD)(sizeof(*h) + n * sizeof(*o)), NULL, 0) ? 0 : -1;
}

static int w_port_read(void *ctx, uint16_t port, uint8_t *val) {
  win32_ctx *c = (win32_ctx *)ctx;
  IT8888_PORT_ACCESS in, out;
  memset(&in, 0, sizeof(in));
  memset(&out, 0, sizeof(out));
  in.Port = port;
  in.Width = 1;
  if (!dev_ioctl(c, IOCTL_IT8888_PORT_READ, &in, sizeof(in), &out, sizeof(out)))
    return -1;
  *val = (uint8_t)out.Value;
  return 0;
}

static int w_port_write(void *ctx, uint16_t port, uint8_t val) {
  win32_ctx *c = (win32_ctx *)ctx;
  IT8888_PORT_ACCESS in;
  memset(&in, 0, sizeof(in));
  in.Port = port;
  in.Width = 1;
  in.Value = val;
  return dev_ioctl(c, IOCTL_IT8888_PORT_WRITE, &in, sizeof(in), NULL, 0) ? 0
                                                                          : -1;
}

static int w_port_read16(void *ctx, uint16_t port, uint16_t *val) {
  win32_ctx *c = (win32_ctx *)ctx;
  IT8888_PORT_ACCESS in, out;
  memset(&in, 0, sizeof(in));
  memset(&out, 0, sizeof(out));
  in.Port = port;
  in.Width = 2;
  if (!dev_ioctl(c, IOCTL_IT8888_PORT_READ, &in, sizeof(in), &out, sizeof(out)))
    return -1;
  *val = (uint16_t)out.Value;
  return 0;
}

static int w_port_write16(void *ctx, uint16_t port, uint16_t val) {
  win32_ctx *c = (win32_ctx *)ctx;
  IT8888_PORT_ACCESS in;
  memset(&in, 0, sizeof(in));
  in.Port = port;
  in.Width = 2;
  in.Value = val;
  return dev_ioctl(c, IOCTL_IT8888_PORT_WRITE, &in, sizeof(in), NULL, 0) ? 0
                                                                          : -1;
}

static int w_port_write32(void *ctx, uint16_t port, uint32_t val) {
  win32_ctx *c = (win32_ctx *)ctx;
  IT8888_PORT_ACCESS in;
  memset(&in, 0, sizeof(in));
  in.Port = port;
  in.Width = 4;
  in.Value = val;
  return dev_ioctl(c, IOCTL_IT8888_PORT_WRITE, &in, sizeof(in), NULL, 0) ? 0
                                                                          : -1;
}

/* ISA memory (contract 4): one driver call per IT8888_MEM_MAX bytes.  After
   `mem-open low` (contract 8) only a part is open: a read that is not all
   inside it gives FFh, as an empty bus does, and a write is refused. */
static int w_mem_inside(const win32_ctx *c, uint32_t addr, uint32_t n) {
  return addr >= c->mem_first && addr <= c->mem_last && n && n - 1u <= c->mem_last - addr;
}
static int w_mem_read(void *ctx, uint32_t addr, unsigned width, uint8_t *data, uint32_t n) {
  win32_ctx *c = (win32_ctx *)ctx;
  uint32_t buf[(sizeof(IT8888_MEM_ACCESS) + 3) / 4];
  IT8888_MEM_ACCESS *a = (IT8888_MEM_ACCESS *)buf;
  if (!w_mem_inside(c, addr, n)) { memset(data, 0xFF, n); return 0; }
  while (n) {
    memset(a, 0, sizeof(*a));
    a->Address = addr;
    a->Count = n < IT8888_MEM_MAX ? n : IT8888_MEM_MAX;
    a->Width = (uint8_t)width;
    {
      uint32_t k = a->Count;
      if (!dev_ioctl(c, IOCTL_IT8888_MEM_READ, a, sizeof(*a), data, k))
        return -1;
      addr += k; data += k; n -= k;
    }
  }
  return 0;
}

static int w_mem_write(void *ctx, uint32_t addr, unsigned width, const uint8_t *data, uint32_t n) {
  win32_ctx *c = (win32_ctx *)ctx;
  uint8_t buf[sizeof(IT8888_MEM_ACCESS) + IT8888_MEM_MAX];
  if (!w_mem_inside(c, addr, n)) return -1;
  while (n) {
    IT8888_MEM_ACCESS a;
    memset(&a, 0, sizeof(a));
    a.Address = addr;
    a.Count = n < IT8888_MEM_MAX ? n : IT8888_MEM_MAX;
    a.Width = (uint8_t)width;
    memcpy(buf, &a, sizeof(a));
    memcpy(buf + sizeof(a), data, a.Count);
    if (!dev_ioctl(c, IOCTL_IT8888_MEM_WRITE, buf, (DWORD)(sizeof(a) + a.Count), NULL, 0))
      return -1;
    addr += a.Count; data += a.Count; n -= a.Count;
  }
  return 0;
}

/* The IT8888 can only reach the first 16 MB (24-bit ISA DMA addresses). */
static uint32_t w_dma_buf_size(void *ctx) {
  win32_ctx *c = (win32_ctx *)ctx;
  IT8888_DMA_INFO info;
  if (c->buf_size)
    return c->buf_size;
  memset(&info, 0, sizeof(info));
  if (!dev_ioctl(c, IOCTL_IT8888_DMA_INFO, NULL, 0, &info, sizeof(info)) ||
      info.Size < ISA8888_DMA_MAX || info.LogicalAddress == 0 ||
      info.LogicalAddress + info.Size > 0x01000000ull) {
    IT8888_DMA_ALLOC_REQUEST req;
    /* Same as `it8888ctl dma-free` + `dma-alloc-low 65536`. */
    dev_ioctl(c, IOCTL_IT8888_DMA_FREE, NULL, 0, NULL, 0);
    req.Size = ISA8888_DMA_MAX;
    req.Reserved = IT8888_DMA_ALLOC_FLAG_BELOW_16M;
    memset(&info, 0, sizeof(info));
    if (!dev_ioctl(c, IOCTL_IT8888_DMA_ALLOC, &req, sizeof(req), &info,
                   sizeof(info)))
      return 0;
  }
  if (info.LogicalAddress == 0 ||
      info.LogicalAddress + info.Size > 0x01000000ull)
    return 0;
  c->buf_size = info.Size;
  c->buf_phys = info.LogicalAddress;
  return c->buf_size;
}

/* ---- ISA->RAM (2026-12-16, isa8888_floppy: it8888ctl fdc-image's sequence) ---- */

static int w_dma_read(void *ctx, uint32_t off, uint8_t *data, uint32_t n) {
  win32_ctx *c = (win32_ctx *)ctx;
  IT8888_DMA_DUMP dd;
  uint32_t done = 0;
  if (!c->buf_size || off > c->buf_size || n > c->buf_size - off)
    return -1;
  while (done < n) {
    uint32_t k = n - done > IT8888_DMA_DUMP_MAX ? IT8888_DMA_DUMP_MAX : n - done;
    memset(&dd, 0, sizeof(dd));
    dd.Offset = off + done;
    dd.Count = k;
    if (!dev_ioctl(c, IOCTL_IT8888_DMA_DUMP, &dd, sizeof(dd), &dd, sizeof(dd)))
      return -1;
    memcpy(data + done, dd.Data, k);
    done += k;
  }
  return 0;
}

/* An offset where count bytes stay inside one 64 KB physical page. */
static uint32_t w_dma_isa_offset(void *ctx, uint32_t count) {
  win32_ctx *c = (win32_ctx *)ctx;
  uint32_t lo, off = 0;
  if (!c->buf_size || count == 0 || count > 0x10000u)
    return 0xFFFFFFFFu;
  lo = (uint32_t)(c->buf_phys & 0xFFFFu);
  if (lo + count > 0x10000u)
    off = 0x10000u - lo;
  return off + count <= c->buf_size ? off : 0xFFFFFFFFu;
}

static void w_stop_all(void *ctx);
static int finish_locked(win32_ctx *c, int *gone);

/* A timed raw config read of 00h: the gate before any DDMA call (it8888ctl
   sbst_arm_gate) and the throw-away read before a window write or the
   finish.  0 = answered in time. */
static int w_cfg_gate(win32_ctx *c) {
  IT8888_CFG_ACCESS ca;
  uint64_t t0 = w_now_us(c);
  BOOL ok;
  memset(&ca, 0, sizeof(ca));
  ca.Offset = 0;
  ca.Width = 4;
  ca.Reserved = IT8888_CFG_FLAG_RAW;
  ok = raw_ioctl(c, IOCTL_IT8888_CFG_READ, &ca, sizeof(ca), &ca, sizeof(ca));
  return ok && (w_now_us(c) - t0 < 20000u || !w_was_slow(c)) ? 0 : -1;
}

/* Gate read, DDMA_ARM ISA->RAM (master clear, channel left masked), a
   throw-away config read, 8237 command register = 00h (the installed driver
   writes 04h, controller disable, for ISA->RAM; fdc-read cmdfix=1), then
   DDMA_START.  Channel 2 only. */
/* The floppy arm, both directions (it8888ctl fdc_dma_xfer / fdc_dma_out):
   gate read, DDMA_ARM masked, gate read, command register 00h (the driver
   writes 04h for ISA->RAM and 08h for RAM->ISA), DDMA_START.  read_armed
   makes the finish start with a gate read (sbst_finish). */
static int arm_fdc(win32_ctx *c, unsigned ch, int to_isa, uint32_t off, uint32_t count,
                   uint64_t deadline_us);
static int w_ddma_arm_read(void *ctx, unsigned ch, uint32_t off, uint32_t count,
                           uint64_t deadline_us) {
  return arm_fdc((win32_ctx *)ctx, ch, 0, off, count, deadline_us);
}
static int w_ddma_arm_write(void *ctx, unsigned ch, uint32_t off, uint32_t count,
                            uint64_t deadline_us) {
  return arm_fdc((win32_ctx *)ctx, ch, 1, off, count, deadline_us);
}
static int arm_fdc(win32_ctx *c, unsigned ch, int to_isa, uint32_t off, uint32_t count,
                   uint64_t deadline_us) {
  IT8888_DDMA_REQUEST q;
  IT8888_DDMA_STATUS st;
  IT8888_PORT_ACCESS pa;
  int rc = -1;
  if (ch != 2 || !ISA8888_IS_DDMA_BASE(c->ddma_base[ch]) || count == 0 ||
      w_dma_isa_offset(c, count) == 0xFFFFFFFFu || ((c->buf_phys + off) & 0xFFFFu) + count > 0x10000u)
    return -1;
  memset(&q, 0, sizeof(q));
  q.Channel = (uint8_t)ch;
  q.Direction = to_isa ? IT8888_DIR_RAM_TO_ISA : IT8888_DIR_ISA_TO_RAM;
  q.BufferOffset = off;
  q.Count = count;
  q.Flags = IT8888_DDMA_FLAG_MASTER_CLEAR | IT8888_DDMA_FLAG_NO_CFG_INIT;
  EnterCriticalSection(&c->lock);
  if (w_cfg_gate(c) != 0) {
    LeaveCriticalSection(&c->lock);
    w_stop_all(c);
    return -1;
  }
  if (dev_ioctl(c, IOCTL_IT8888_DDMA_ARM, &q, sizeof(q), &st, sizeof(st))) {
    c->armed = 1;
    c->read_armed = 1;
    c->deadline_us = deadline_us;
    if (w_cfg_gate(c) != 0) {
      /* armed but masked: no window write, no finish chain (it8888ctl stops here) */
      LeaveCriticalSection(&c->lock);
      w_stop_all(c);
      return -1;
    }
    memset(&pa, 0, sizeof(pa));
    pa.Port = (uint16_t)(c->ddma_base[ch] + 0x08);
    pa.Width = 1;
    pa.Value = 0x00;
    if (dev_ioctl(c, IOCTL_IT8888_PORT_WRITE, &pa, sizeof(pa), NULL, 0) &&
        dev_ioctl(c, IOCTL_IT8888_DDMA_START, NULL, 0, &st, sizeof(st)))
      rc = 0;
    else
      finish_locked(c, NULL);
  }
  LeaveCriticalSection(&c->lock);
  return rc;
}

static int w_dma_write(void *ctx, uint32_t off, const uint8_t *data,
                       uint32_t n) {
  win32_ctx *c = (win32_ctx *)ctx;
  if (n == 0 || n > IT8888_DMA_WRITE_MAX)
    return -1;
  c->wr->Offset = off;
  c->wr->Count = n;
  memcpy(c->wr->Data, data, n);
  return dev_ioctl(c, IOCTL_IT8888_DMA_WRITE, c->wr, sizeof(*c->wr), NULL, 0)
             ? 0
             : -1;
}

static int finish_locked(win32_ctx *c, int *gone) {
  IT8888_DDMA_FINISH_RESULT res;
  memset(&res, 0, sizeof(res));
  if (c->read_armed) {
    /* it8888ctl sbst_finish: after the FDC result reads the window is slow
       until a config cycle; a slow or refused throw-away read means no
       FINISH chain at all (it is what freezes the PC). */
    c->read_armed = 0;
    if (w_cfg_gate(c) != 0) {
      c->armed = 0;
      if (gone)
        *gone = 1;
      return -1;
    }
  }
  c->armed = 0;
  /* The IOCTL always completes with a filled result; cfg04 == FFFFFFFF after
     the driver's retries means the IT8888 is still not answering. */
  if (!dev_ioctl(c, IOCTL_IT8888_DDMA_FINISH, NULL, 0, &res, sizeof(res))) {
    if (gone)
      *gone = 1;
    return -1;
  }
  c->last_finish = res;
  if (gone)
    *gone = (res.CfgCmdStatus == 0xFFFFFFFFu);
  return 0;
}

static int w_ddma_arm_start(void *ctx, unsigned ch, uint32_t count,
                            uint64_t deadline_us) {
  win32_ctx *c = (win32_ctx *)ctx;
  IT8888_DDMA_REQUEST q;
  IT8888_DDMA_STATUS st;
  int rc = -1;

  /* Belt and braces for the channel-0 freeze: nothing drives DREQ0/2. */
  if (ch != 1 && ch != 3)
    return -1;
  memset(&q, 0, sizeof(q));
  q.Channel = (uint8_t)ch;
  q.Direction = IT8888_DIR_RAM_TO_ISA;
  q.BufferOffset = 0;
  q.Count = count;
  q.Flags = IT8888_DDMA_FLAG_MASTER_CLEAR | IT8888_DDMA_FLAG_UNMASK |
            IT8888_DDMA_FLAG_NO_CFG_INIT;

  EnterCriticalSection(&c->lock);
  if (dev_ioctl(c, IOCTL_IT8888_DDMA_ARM, &q, sizeof(q), &st, sizeof(st))) {
    c->armed = 1;
    c->deadline_us = deadline_us;
    if (dev_ioctl(c, IOCTL_IT8888_DDMA_START, NULL, 0, &st, sizeof(st)))
      rc = 0;
    else
      finish_locked(c, NULL);
  }
  LeaveCriticalSection(&c->lock);
  return rc;
}

/* 8237 auto-init ring (sb ring).  Only when asked (sb arm via driver = true,
   2026-12-14) and the driver has the auto-init flag (feature 08h) does
   DDMA_ARM program mode bit 4 itself.  Otherwise (the default, proven), as
   `sb-step-test 7 mode=autoinit via=port`: DDMA_ARM leaves the channel
   masked, one throw-away config read settles the bus, one write of the 8237
   mode register (+0Bh) adds bit 4, and DDMA_START unmasks.  No deadline. */
static int w_ddma_arm_ring(void *ctx, unsigned ch, uint32_t count) {
  win32_ctx *c = (win32_ctx *)ctx;
  IT8888_DDMA_REQUEST q;
  IT8888_DDMA_STATUS st;
  ULONG f = 0;
  int via_driver, rc = -1;
  const int w16 = c->ch16 && ch == c->ch16;

  if (ch != 1 && ch != 3 && !(w16 && count <= c->ch16_len))
    return -1;
  via_driver = c->ring_via_driver && !w16 &&
               dev_ioctl(c, IOCTL_IT8888_GET_FEATURES, NULL, 0, &f, sizeof(f)) &&
               (f & IT8888_FEATURE_DDMA_AUTOINIT);
  c->ring_last = via_driver ? 2 : 1;
  if (!via_driver && !ISA8888_IS_DDMA_BASE(c->ddma_base[ch]))
    return -1;
  memset(&q, 0, sizeof(q));
  q.Channel = (uint8_t)ch;
  q.Direction = IT8888_DIR_RAM_TO_ISA;
  q.BufferOffset = w16 ? c->ch16_off : 0;
  q.Count = w16 ? count / 2u : count;
  q.Flags = IT8888_DDMA_FLAG_MASTER_CLEAR | IT8888_DDMA_FLAG_NO_CFG_INIT |
            (via_driver ? IT8888_DDMA_FLAG_AUTOINIT : 0u);

  EnterCriticalSection(&c->lock);
  if (dev_ioctl(c, IOCTL_IT8888_DDMA_ARM, &q, sizeof(q), &st, sizeof(st))) {
    int ok = 1;
    c->armed = 1;
    c->deadline_us = 0;
    if (!via_driver) {
      IT8888_CFG_ACCESS ca;
      IT8888_PORT_ACCESS pa;
      uint64_t t0 = w_now_us(c);
      memset(&ca, 0, sizeof(ca));
      ca.Offset = 0;
      ca.Width = 4;
      ca.Reserved = IT8888_CFG_FLAG_RAW;
      ok = dev_ioctl(c, IOCTL_IT8888_CFG_READ, &ca, sizeof(ca), &ca, sizeof(ca)) &&
           (w_now_us(c) - t0 < 20000u || !w_was_slow(c));
      if (ok) {
        memset(&pa, 0, sizeof(pa));
        pa.Port = (uint16_t)(c->ddma_base[ch] + 0x0B);
        pa.Width = 1;
        pa.Value = 0x40u | 0x10u | 0x08u | (ch & 3u); /* single, auto-init, read */
        ok = dev_ioctl(c, IOCTL_IT8888_PORT_WRITE, &pa, sizeof(pa), NULL, 0);
      }
    }
    if (ok && dev_ioctl(c, IOCTL_IT8888_DDMA_START, NULL, 0, &st, sizeof(st)))
      rc = 0;
    else
      finish_locked(c, NULL);
  }
  LeaveCriticalSection(&c->lock);
  return rc;
}

/* The 16-bit channel (2026-12-29).  Measured with `it8888ctl dma16-test`: the
   IT8888's channel 5 counts words and takes address bits A16-A1, like the second
   8237 of an AT, with page bit 0 unused.  The driver writes the plain byte
   address and count-1, so it gets the buffer offset whose byte address reads as
   the ring's word address, and the count in words.  Asks for one more allowed
   channel in the driver; w_close and ch = 0 take that back.  No bus cycle. */
static int w_dma16_open(void *ctx, unsigned ch, uint32_t len, char *err, size_t errlen) {
  win32_ctx *c = (win32_ctx *)ctx;
  IT8888_CHANNELS k;
  uint32_t p = (uint32_t)c->buf_phys, a;
  if (!ch) {
    if (c->ch16_undo) {
      memset(&k, 0, sizeof(k));
      k.Mask = c->ch16_mask;
      (void)raw_ioctl(c, IOCTL_IT8888_SET_CHANNELS, &k, sizeof(k), &k, sizeof(k));
    }
    c->ch16 = 0;
    c->ch16_undo = 0;
    return 0;
  }
  if (ch != 5 || !ISA8888_IS_DDMA_BASE(c->ddma_base[ch])) {
    snprintf(err, errlen, "the IT8888 has no registers for DMA %u", ch);
    return -1;
  }
  a = (p & 0xFFFE0000u) | ((p >> 1) & 0xFFFFu);
  if (a < p)
    a += 0x10000u; /* page bit 0 does not count */
  if (c->buf_phys >= 0x1000000u || (p & 1u) || (len & 1u) || (p & 0x1FFFFu) + len > 0x20000u || a < p ||
      a - p + len / 2u > c->buf_size || (a & 0xFFFFu) + len / 2u > 0x10000u) {
    snprintf(err, errlen, "the driver's buffer at %08X has no place for it", (unsigned)p);
    return -1;
  }
  memset(&k, 0, sizeof(k));
  if (!c->ch16_undo) {
    IT8888_STATE st;
    memset(&st, 0, sizeof(st));
    if (!raw_ioctl(c, IOCTL_IT8888_GET_STATE, NULL, 0, &st, sizeof(st)) || st.Version != IT8888_STATE_VERSION) {
      snprintf(err, errlen, "this it8888vdma driver cannot allow another channel; install the current one");
      return -1;
    }
    k.Mask = st.ChannelAllowMask | (1u << ch);
    if (!raw_ioctl(c, IOCTL_IT8888_SET_CHANNELS, &k, sizeof(k), &k, sizeof(k))) {
      snprintf(err, errlen, "the driver refused DMA %u, error %lu", ch, (unsigned long)GetLastError());
      return -1;
    }
    c->ch16_mask = k.OldMask;
    c->ch16_undo = 1;
  }
  c->ch16 = ch;
  c->ch16_off = a - p;
  c->ch16_len = len;
  return 0;
}

/* For the bridge's "SB ring: armed" line. */
static const char *w_ring_path(void *ctx) {
  const win32_ctx *c = (const win32_ctx *)ctx;
  if (c->ring_last == 2)
    return "arm path: the driver's auto-init flag (feature 08h, mode 59h in DDMA_ARM; sb arm via driver = true)";
  if (c->ring_last == 1)
    return "arm path: proven (DDMA_ARM masked, config read, mode 59h at base+0Bh, DDMA_START)";
  return "arm path: none yet";
}

static int w_ddma_finish(void *ctx, int *gone) {
  win32_ctx *c = (win32_ctx *)ctx;
  int rc;
  EnterCriticalSection(&c->lock);
  rc = finish_locked(c, gone);
  LeaveCriticalSection(&c->lock);
  return rc;
}

static void w_finish_info(void *ctx, uint32_t *retries, uint32_t *cfg54,
                          uint32_t *cmdstat) {
  win32_ctx *c = (win32_ctx *)ctx;
  *retries = c->last_finish.ReadRetries;
  *cfg54 = c->last_finish.Cfg54Before;
  *cmdstat = c->last_finish.CfgCmdStatus;
}

static DWORD WINAPI watchdog_main(LPVOID arg) {
  win32_ctx *c = (win32_ctx *)arg;
  while (WaitForSingleObject(c->wd_stop, 5) == WAIT_TIMEOUT) {
    EnterCriticalSection(&c->lock);
    if (c->armed && c->deadline_us && w_now_us(c) > c->deadline_us) {
      finish_locked(c, NULL);
      InterlockedIncrement(&c->wd_fired);
    }
    LeaveCriticalSection(&c->lock);
  }
  return 0;
}

static void w_stop_all(void *ctx);

/* ---- which card (2026-12-23): \\.\IT8888VDMA, \\.\IT8888VDMA2, ... ---- */
static HANDLE card_open(unsigned number, isa8888_card_id *id) {
  char name[32];
  IT8888_CARD k;
  DWORD r = 0;
  HANDLE h;
  if (number == 1)
    snprintf(name, sizeof(name), "%s", IT8888_DEVICE_DOS_NAME);
  else
    snprintf(name, sizeof(name), "%s%u", IT8888_DEVICE_DOS_NAME, number);
  h = CreateFileA(name, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
                  FILE_ATTRIBUTE_NORMAL, NULL);
  if (h == INVALID_HANDLE_VALUE)
    return h;
  memset(id, 0, sizeof(*id));
  id->number = number;
  memset(&k, 0, sizeof(k));
  if (DeviceIoControl(h, IOCTL_IT8888_GET_CARD, NULL, 0, &k, sizeof(k), &r, NULL) && r >= sizeof(k)) {
    id->have_root = (k.Flags & IT8888_CARD_F_ROOT_PORT) != 0;
    id->have_bridge = (k.Flags & IT8888_CARD_F_BRIDGE) != 0;
    id->bus = k.Bus; id->dev = k.Device; id->fn = k.Function;
    id->root_bus = k.RootBus; id->root_dev = k.RootDevice; id->root_fn = k.RootFunction;
    id->bridge_vendor = k.BridgeVendorId; id->bridge_device = k.BridgeDeviceId;
    id->alias = k.Alias; id->channels = k.ChannelAllowMask;
  }   /* a driver before contract 3 runs one card only: the number is all there is */
  return h;
}

int isa8888_win32_cards(isa8888_card_id *out, int max) {
  unsigned i;
  int n = 0;
  for (i = 1; i <= IT8888_MAX_CARDS; ++i) {
    isa8888_card_id id;
    HANDLE h = card_open(i, &id);
    if (h == INVALID_HANDLE_VALUE)
      continue;
    CloseHandle(h);
    if (n < max)
      out[n] = id;
    ++n;
  }
  return n;
}

int isa8888_win32_open_card(const char *sel, void **handle, isa8888_card_id *id, char *err, size_t errlen) {
  HANDLE pick = INVALID_HANDLE_VALUE;
  DWORD e = 0;
  unsigned i, cards = 0, hits = 0;
  char list[256];
  size_t at = 0;
  list[0] = 0;
  for (i = 1; i <= IT8888_MAX_CARDS; ++i) {
    isa8888_card_id c;
    HANDLE h = card_open(i, &c);
    if (h == INVALID_HANDLE_VALUE) {
      if (i == 1)
        e = GetLastError();
      continue;
    }
    ++cards;
    if (at < sizeof(list) - 1) {
      int w = c.have_root ? snprintf(list + at, sizeof(list) - at, "%s%u (slot %u.%u)", cards > 1 ? ", " : "", c.number, c.root_dev, c.root_fn)
                          : snprintf(list + at, sizeof(list) - at, "%s%u", cards > 1 ? ", " : "", c.number);
      if (w > 0)
        at += (size_t)w;
    }
    if (sel && sel[0] && !isa8888_card_match(sel, &c)) {
      CloseHandle(h);
      continue;
    }
    if (hits++ == 0) {
      pick = h;
      *id = c;
    } else {
      CloseHandle(h);
    }
  }
  if (hits == 1) {
    *handle = pick;
    return 0;
  }
  if (pick != INVALID_HANDLE_VALUE)
    CloseHandle(pick);
  if (err) {
    if (cards == 0)
      snprintf(err, errlen, "cannot open %s (error %lu). Is it8888vdma installed, and is it8888ctl closed?",
               IT8888_DEVICE_DOS_NAME, (unsigned long)e);
    else if (!sel || !sel[0])
      snprintf(err, errlen, "there are %u ISA8888 cards: %s. Say which one with a number, a slot such as 28.3, asm1083 or it8893: "
               "IT8888_CARD, it8888ctl card=, or slot in DOSBox-X's [isa8888] (`it8888ctl cards` lists them)", cards, list);
    else
      snprintf(err, errlen, "'%.40s' names %s of the ISA8888 cards here: %s (`it8888ctl cards` lists them)", sel,
               hits ? "more than one" : "none", list);
  }
  if (cards == 0)
    SetLastError(e);
  return cards == 0 ? -1 : 1;
}

/* the caller's selector, else IT8888_CARD, else "" */
static const char *card_selector(const char *sel, char *buf, DWORD size) {
  DWORD len;
  if (sel && sel[0])
    return sel;
  len = GetEnvironmentVariableA("IT8888_CARD", buf, size);
  if (len == 0 || len >= size)
    buf[0] = 0;
  return buf;
}

int isa8888_win32_find_card(const char *selector, isa8888_card_id *id, char *err, size_t errlen) {
  char buf[64];
  void *h = NULL;
  int rc = isa8888_win32_open_card(card_selector(selector, buf, sizeof(buf)), &h, id, err, errlen);
  if (rc == 0)
    CloseHandle((HANDLE)h);
  return rc;
}

void isa8888_win32_thread_high(void) {
  SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
}

int isa8888_win32_open(isa8888_backend *be, char *err, size_t errlen) {
  return isa8888_win32_open_named(be, NULL, 0, err, errlen);
}

/* NE2000 (2026-12-14): two whole-PC freezes, each at the first IT8888 config
   cycle (GET_INFO in this open) after NE2000 port I/O, though the last card
   access was a read; 14 minutes of NE2000 I/O with no config cycle were
   clean.  This open does no config cycle (no GET_INFO, no DDMA, cfg reads
   refused); the boot's setup is checked by the launcher's marker instead. */
int isa8888_win32_open_no_config(isa8888_backend *be, char *err, size_t errlen) {
  return isa8888_win32_open_named(be, NULL, 1, err, errlen);
}

int isa8888_win32_open_named(isa8888_backend *be, const char *selector, int no_config, char *err, size_t errlen) {
  win32_ctx *c;
  IT8888_INFO info;

  memset(be, 0, sizeof(*be));
  c = (win32_ctx *)calloc(1, sizeof(*c));
  if (!c)
    return -1;
  c->wr = (IT8888_DMA_WRITE *)calloc(1, sizeof(*c->wr));
  {
    void *dev = NULL;
    char sel[64];
    if (!c->wr || isa8888_win32_open_card(card_selector(selector, sel, sizeof(sel)), &dev, &c->card, err, errlen) != 0)
      dev = INVALID_HANDLE_VALUE;
    c->dev = (HANDLE)dev;
  }
  if (!c->wr || c->dev == INVALID_HANDLE_VALUE) {
    if (!c->wr && c->dev != INVALID_HANDLE_VALUE)
      CloseHandle(c->dev);
    free(c->wr);
    free(c);
    return -1;
  }
  /* The IOCTL contract (public.h, IT8888_CONTRACT_*).  No bus cycle.  This
     program and the driver must come from compatible builds: a driver that
     predates the check, or a contract outside the driver's range, is refused
     before anything reaches the card. */
  {
    DWORD r = 0;
    const char *why = NULL;
    char tmp[400];
    memset(&c->ver, 0, sizeof(c->ver));
    if (!DeviceIoControl(c->dev, IOCTL_IT8888_GET_VERSION, NULL, 0, &c->ver, sizeof(c->ver), &r, NULL) ||
        r < sizeof(c->ver) || c->ver.StructVersion != IT8888_VERSION_STRUCT) {
      snprintf(tmp, sizeof(tmp), "the installed it8888vdma driver is older than this program: it does not report "
               "its IOCTL contract (this program needs contract %u). Build and install the driver from the same "
               "ISA8888 checkout as this program. Nothing was sent to the card", (unsigned)IT8888_CONTRACT_VERSION);
      why = tmp;
    } else if (!IT8888_CONTRACT_OK(IT8888_CONTRACT_VERSION, &c->ver)) {
      snprintf(tmp, sizeof(tmp), "it8888vdma %u.%u.%u.%u speaks IOCTL contract %u (oldest it still serves: %u), but "
               "this program was built for contract %u. Build the driver and this program from the same ISA8888 "
               "checkout. Nothing was sent to the card",
               (unsigned)c->ver.Driver[0], (unsigned)c->ver.Driver[1], (unsigned)c->ver.Driver[2],
               (unsigned)c->ver.Driver[3], (unsigned)c->ver.Contract, (unsigned)c->ver.ContractOldest,
               (unsigned)IT8888_CONTRACT_VERSION);
      why = tmp;
    }
    if (why) {
      if (err)
        snprintf(err, errlen, "%s", why);
      CloseHandle(c->dev);
      free(c->wr);
      free(c);
      return -1;
    }
  }
  /* 2026-12-14: the one-owner driver (feature 10h).  GET_STATE has no bus
     cycle: say who has the driver, or that an armed channel was abandoned,
     before the first hardware call.  Older drivers fail GET_STATE: skipped. */
  {
    IT8888_STATE st;
    DWORD r = 0;
    memset(&st, 0, sizeof(st));
    if (DeviceIoControl(c->dev, IOCTL_IT8888_GET_STATE, NULL, 0, &st, sizeof(st), &r, NULL) &&
        r >= sizeof(st) && st.Version == IT8888_STATE_VERSION) {
      const char *why = NULL;
      char tmp[400];
      if ((st.Flags & IT8888_STATE_OWNED) && !(st.Flags & IT8888_STATE_CALLER_IS_OWNER)) {
        snprintf(tmp, sizeof(tmp), "the it8888vdma driver is in use by another program (pid %u): close it "
                 "(another DOSBox-X, it8888ctl, or driver_safety_check.ps1 hold) and start again. Nothing was "
                 "sent to the bus; this is not a wedge", (unsigned)st.OwnerProcessId);
        why = tmp;
      } else if (st.Flags & IT8888_STATE_SLOW_LATCHED) {
        snprintf(tmp, sizeof(tmp), "the it8888vdma driver measured a slow card access earlier and has stopped all "
                 "card access (driver feature 1000h, slow stop latched). Nothing was sent. Treat it as a wedge: power "
                 "off at the wall before using the card again (`it8888ctl safety` shows what was slow)");
        why = tmp;
      } else if (st.Flags & IT8888_STATE_ABANDONED) {
        snprintf(tmp, sizeof(tmp), "process %u exited with DMA channel %u still armed (flags %08X): the card may "
                 "still be on it. Nothing was sent. Power off at the wall before using the card again",
                 (unsigned)st.AbandonedProcessId, (unsigned)st.AbandonedChannel, (unsigned)st.AbandonedFlags);
        why = tmp;
      }
      if (why) {
        if (err)
          snprintf(err, errlen, "%s", why);
        CloseHandle(c->dev);
        free(c->wr);
        free(c);
        return -1;
      }
    }
  }
  memset(&info, 0, sizeof(info));
  c->no_config = no_config;
  c->slow_base = drv_slow_count(c, 1);
  if (!no_config && (!dev_ioctl(c, IOCTL_IT8888_GET_INFO, NULL, 0, &info, sizeof(info)) ||
      !info.Started)) {
    if (err)
      snprintf(err, errlen, GetLastError() == ERROR_SHARING_VIOLATION ?
               "the it8888vdma driver is in use by another program (error 32): close it and start again; not a wedge" :
               GetLastError() == ERROR_SEM_TIMEOUT ?
               "the it8888vdma driver stopped all card access after a slow access (error 121): power off at the wall before using the card again" :
               GetLastError() == ERROR_RETRY ?
               "the it8888vdma driver refused the first call under rule 6 (error 1237: a card write with no card read before it); nothing was sent. A program left the card mid-write: power off before the next run" :
               "it8888vdma answered but the IT8888 is not started");
    CloseHandle(c->dev);
    free(c->wr);
    free(c);
    return -1;
  }
  {
    int i;
    for (i = 0; i < 8; ++i)
      c->ddma_base[i] = (uint16_t)info.DdmaBase[i];
  }
  QueryPerformanceFrequency(&c->qpf);
  InitializeCriticalSection(&c->lock);
  InitializeCriticalSection(&c->io_lock);
  c->wd_stop = CreateEventA(NULL, TRUE, FALSE, NULL);
  c->wd_thread = CreateThread(NULL, 0, watchdog_main, c, 0, NULL);

  be->ctx = c;
  be->port_read = w_port_read;
  be->port_write = w_port_write;
  be->port_read16 = w_port_read16;
  be->port_write16 = w_port_write16;
  be->port_write32 = w_port_write32;
  be->spin_us = w_spin_us;
  /* Batched port writes, if this driver build has them: a batch of 0 ops is
     a harmless probe (an older driver answers invalid-function). */
  c->batch = (uint8_t *)calloc(1, sizeof(IT8888_PORT_BATCH_HEADER) +
                                      IT8888_BATCH_MAX_OPS * sizeof(IT8888_PORT_BATCH_OP));
  if (c->batch && w_port_batch(c, NULL, 0) == 0)
    be->port_batch = w_port_batch;
  be->dma_buf_size = w_dma_buf_size;
  be->dma_write = w_dma_write;
  be->stop_all = w_stop_all;
  be->was_slow = w_was_slow;
  be->ddma_ring_path = w_ring_path;
  be->dma16_open = w_dma16_open;
  /* DDMA uploads only with a driver that does a config read before every
     DDMA-window burst (IOCTL_IT8888_GET_FEATURES bit 2, 2026-12-12): after
     a GUS port access the window does not answer until a bus-3 config cycle
     has run, and that froze every older driver.  Without it the core falls
     back to PIO uploads. */
  {
    ULONG f = 0;
    if (!no_config && dev_ioctl(c, IOCTL_IT8888_GET_FEATURES, NULL, 0, &f, sizeof(f)) &&
        (f & IT8888_FEATURE_DDMA_CFG_SETTLE)) {
      be->ddma_arm_start = w_ddma_arm_start;
      be->ddma_arm_ring = w_ddma_arm_ring; /* used only with sb ring = true */
      be->dma_read = w_dma_read;           /* floppy (isa8888_floppy): ISA->RAM on channel 2 */
      be->dma_isa_offset = w_dma_isa_offset;
      be->ddma_arm_read = w_ddma_arm_read;
      be->ddma_arm_write = w_ddma_arm_write;
    }
  }
  /* memory on the ISA bus, once `it8888ctl mem-open` has run this boot */
  if (c->ver.Features & IT8888_FEATURE_ISA_MEMORY) {
    IT8888_MEM_MAP m;
    memset(&m, 0, sizeof(m));
    m.Version = IT8888_MEM_VERSION;   /* HostBase 0: only read back */
    if (dev_ioctl(c, IOCTL_IT8888_MEM_MAP, &m, sizeof(m), &m, sizeof(m)) &&
        (m.HostBase || (m.Flags & IT8888_MEM_LOW))) {
      c->mem_first = m.First;
      c->mem_last = m.Last;
      be->mem_read = w_mem_read;
      be->mem_write = w_mem_write;
    }
  }
  be->ddma_finish = w_ddma_finish;
  be->finish_info = w_finish_info;
  be->now_us = w_now_us;
  be->sleep_ms = w_sleep_ms;
  return 0;
}

int isa8888_win32_mem_range(const isa8888_backend *be, uint32_t *first, uint32_t *last) {
  const win32_ctx *c = (const win32_ctx *)be->ctx;
  if (!be->mem_read)
    return 0;
  *first = c->mem_first;
  *last = c->mem_last;
  return 1;
}

/* The bridge saw a slow card access: from now on no call reaches the driver
   (the watchdog and the close's finish and guard read included). */
static void w_stop_all(void *ctx) {
  win32_ctx *c = (win32_ctx *)ctx;
  EnterCriticalSection(&c->lock);
  EnterCriticalSection(&c->io_lock);
  c->g_block = 1;
  c->armed = 0;
  c->deadline_us = 0;
  LeaveCriticalSection(&c->io_lock);
  LeaveCriticalSection(&c->lock);
}

void isa8888_win32_close(isa8888_backend *be) {
  win32_ctx *c = (win32_ctx *)be->ctx;
  if (!c)
    return;
  if (c->wd_thread) {
    SetEvent(c->wd_stop);
    WaitForSingleObject(c->wd_thread, 2000);
    CloseHandle(c->wd_thread);
  }
  if (c->wd_stop)
    CloseHandle(c->wd_stop);
  EnterCriticalSection(&c->lock);
  if (c->armed)
    finish_locked(c, NULL);
  LeaveCriticalSection(&c->lock);
  (void)w_dma16_open(c, 0, 0, NULL, 0);
  /* Rule 6: the next process's first config read must not follow a card write. */
  if (c->g_port && c->g_wpend && !c->g_block) {
    IT8888_PORT_ACCESS a;
    memset(&a, 0, sizeof(a));
    a.Port = c->g_port;
    a.Width = 1;
    if (raw_ioctl(c, IOCTL_IT8888_PORT_READ, &a, sizeof(a), &a, sizeof(a)))
      c->g_wpend = 0;
    InterlockedIncrement(&c->g_reads);
  }
  DeleteCriticalSection(&c->lock);
  DeleteCriticalSection(&c->io_lock);
  CloseHandle(c->dev);
  free(c->wr);
  free(c->batch);
  free(c);
  memset(be, 0, sizeof(*be));
}

uint32_t isa8888_win32_watchdog_count(const isa8888_backend *be) {
  const win32_ctx *c = (const win32_ctx *)be->ctx;
  return c ? (uint32_t)c->wd_fired : 0;
}

void isa8888_win32_set_guard(isa8888_backend *be, uint16_t host_port) {
  win32_ctx *c = (win32_ctx *)be->ctx;
  if (c)
    c->g_port = host_port;
}

void isa8888_win32_set_ring_via_driver(isa8888_backend *be, int on) {
  win32_ctx *c = (win32_ctx *)be->ctx;
  if (c)
    c->ring_via_driver = on ? 1 : 0;
}

/* Part E (FIX_PLACEMENT_AUDIT.md): the driver's own rule 6 and timing
   counters, for the exit lines.  GET_SAFETY has no bus cycle; it goes past
   dev_ioctl so no guard read can come before it.  0 = filled, -1 = an older
   driver (no feature 800h/1000h). */
int isa8888_win32_driver_safety(const isa8888_backend *be, char *buf, size_t n) {
  const win32_ctx *c = (const win32_ctx *)be->ctx;
  static const char *const kinds[] = {"-", "port read", "port write", "config read", "config write",
                                      "memory read, segment", "memory write, segment"};
  static const char *const r6m[] = {"off", "count", "refuse"};
  IT8888_SAFETY s;
  DWORD r = 0;
  if (!c || !buf || !n)
    return -1;
  memset(&s, 0, sizeof(s));
  if (!DeviceIoControl(c->dev, IOCTL_IT8888_GET_SAFETY, NULL, 0, &s, sizeof(s), &r, NULL) ||
      r < sizeof(s) || s.Version != IT8888_SAFETY_VERSION)
    return -1;
  snprintf(buf, n, "rule 6 %s: checked %u, no read %u, short gap %u, refused %u, finish with a write pending %u; "
           "timing %s (slow at %u ms): %u accesses, slowest %u us (%s %04X), slow %u, slow gate %u%s",
           s.Rule6Mode < 3 ? r6m[s.Rule6Mode] : "?", (unsigned)s.Rule6Checks, (unsigned)s.Rule6NoRead,
           (unsigned)s.Rule6ShortGap, (unsigned)s.Rule6Refused, (unsigned)s.Rule6FinishPending,
           s.SlowMode == IT8888_SLOW_LATCH ? "latch" : "record", (unsigned)(s.SlowUs / 1000u),
           (unsigned)s.Accesses, (unsigned)s.MaxUs, s.MaxKind < 7 ? kinds[s.MaxKind] : "?",
           (unsigned)s.MaxWhere, (unsigned)s.SlowCount, (unsigned)s.GateStops,
           (s.Flags & IT8888_SAFETY_F_LATCHED) ? "; STOPPED (power off before the next card use)" : "");
  return 0;
}

int isa8888_win32_driver_version(const isa8888_backend *be, char *buf, size_t n) {
  const win32_ctx *c = be ? (const win32_ctx *)be->ctx : NULL;
  char where[48] = "";
  if (!c || !buf || !n)
    return -1;
  if (c->card.have_root)
    snprintf(where, sizeof(where), ", card %u in slot %u.%u", c->card.number, c->card.root_dev, c->card.root_fn);
  snprintf(buf, n, "it8888vdma %u.%u.%u.%u, IOCTL contract %u (serves %u-%u), features %08X%s",
           (unsigned)c->ver.Driver[0], (unsigned)c->ver.Driver[1], (unsigned)c->ver.Driver[2],
           (unsigned)c->ver.Driver[3], (unsigned)IT8888_CONTRACT_VERSION, (unsigned)c->ver.ContractOldest,
           (unsigned)c->ver.Contract, (unsigned)c->ver.Features, where);
  return 0;
}
uint32_t isa8888_win32_guard_count(const isa8888_backend *be, uint32_t *blocks) {
  const win32_ctx *c = (const win32_ctx *)be->ctx;
  if (blocks)
    *blocks = c ? (uint32_t)c->g_blocks : 0;
  return c ? (uint32_t)c->g_reads : 0;
}

int isa8888_win32_alias(const isa8888_backend *be, uint16_t *alias) {
  win32_ctx *c = be ? (win32_ctx *)be->ctx : NULL;
  IT8888_ALIAS a;
  if (!c || !alias)
    return -1;
  if (!(c->ver.Features & IT8888_FEATURE_ALIAS)) {
    *alias = 0x8000u;
    return 0;
  }
  memset(&a, 0, sizeof(a)); /* Base 0: query only */
  if (!dev_ioctl(c, IOCTL_IT8888_ALIAS, &a, sizeof(a), &a, sizeof(a)))
    return -1;
  *alias = (uint16_t)a.Base;
  return 0;
}

int isa8888_win32_cfg_read(const isa8888_backend *be, uint16_t off, uint32_t *val) {
  win32_ctx *c = (win32_ctx *)be->ctx;
  IT8888_CFG_ACCESS a;
  if (!c || c->no_config)
    return -1;
  memset(&a, 0, sizeof(a));
  a.Offset = off;
  a.Width = 4;
  if (!dev_ioctl(c, IOCTL_IT8888_CFG_READ, &a, sizeof(a), &a, sizeof(a)))
    return -1;
  *val = (uint32_t)a.Value;
  return 0;
}

/* ---- a real interrupt (contract 7) ---- */
struct isa8888_win32_irq {
  HANDLE dev; /* not the owner's handle: that one is busy during a card access */
};

int isa8888_win32_irq_open(isa8888_backend *be, isa8888_win32_irq **irq, unsigned *number, char *err, size_t errlen) {
  win32_ctx *c = be ? (win32_ctx *)be->ctx : NULL;
  isa8888_win32_irq *q;
  isa8888_card_id id;
  IT8888_IRQ_INFO f;
  IT8888_IRQ_ARM a;
  DWORD r = 0;
  *irq = NULL;
  if (err && errlen)
    err[0] = 0;
  if (!c)
    return -1;
  if (!(c->ver.Features & IT8888_FEATURE_IRQ_GENERIC)) {
    if (err) snprintf(err, errlen, "the installed driver cannot do it");
    return -1;
  }
  memset(&f, 0, sizeof(f));
  if (!raw_ioctl(c, IOCTL_IT8888_IRQ_INFO, NULL, 0, &f, sizeof(f)) || !(f.Flags & IT8888_IRQ_F_GIVEN)) {
    if (err) snprintf(err, errlen, "Windows has given the driver no interrupt (run it8888vdma\\tests\\irq_try.ps1 -On once)");
    return -1;
  }
  q = (isa8888_win32_irq *)calloc(1, sizeof(*q));
  if (!q)
    return -1;
  q->dev = card_open(c->card.number, &id);
  if (q->dev == INVALID_HANDLE_VALUE) {
    if (err) snprintf(err, errlen, "the driver does not open a second time (error %lu)", (unsigned long)GetLastError());
    free(q);
    return -1;
  }
  memset(&a, 0, sizeof(a));
  a.Version = IT8888_IRQ_VERSION;
  a.Flags = IT8888_IRQ_GENERIC;
  if (!DeviceIoControl(c->dev, IOCTL_IT8888_IRQ_ARM, &a, sizeof(a), &a, sizeof(a), &r, NULL) ||
      a.Result != IT8888_IRQ_ARM_OK) {
    if (err) {
      if (a.Result == IT8888_IRQ_ARM_MODE)
        snprintf(err, errlen, "Windows did not set interrupt %u up as level triggered, active low", (unsigned)f.GivenGsi);
      else
        snprintf(err, errlen, "interrupt %u could not be connected (error %lu)", (unsigned)f.GivenGsi, (unsigned long)GetLastError());
    }
    CloseHandle(q->dev);
    free(q);
    return -1;
  }
  if (number)
    *number = (unsigned)f.GivenGsi;
  *irq = q;
  return 0;
}

int isa8888_win32_irq_wait(isa8888_win32_irq *q, unsigned ms) {
  IT8888_WAIT_IRQ_REQUEST w;
  IT8888_IRQ_STATUS s;
  DWORD r = 0;
  memset(&w, 0, sizeof(w));
  w.TimeoutMs = ms;
  /* a timeout is a success for DeviceIoControl, so ask what is pending */
  if (!DeviceIoControl(q->dev, IOCTL_IT8888_WAIT_IRQ, &w, sizeof(w), NULL, 0, &r, NULL))
    return -1;
  memset(&s, 0, sizeof(s));
  if (!DeviceIoControl(q->dev, IOCTL_IT8888_IRQ_STATUS, NULL, 0, &s, sizeof(s), &r, NULL))
    return -1;
  if (s.Pending)
    return 1;
  /* nothing: also clears a signal that came just as the last resume went out.
     If the card asked in between, it asks again. */
  return isa8888_win32_irq_resume(q) == 0 ? 0 : -1;
}

int isa8888_win32_irq_resume(isa8888_win32_irq *q) {
  DWORD r = 0;
  return DeviceIoControl(q->dev, IOCTL_IT8888_IRQ_RESUME, NULL, 0, NULL, 0, &r, NULL) ? 0 : -1;
}

int isa8888_win32_irq_count(isa8888_win32_irq *q, uint32_t *count, uint32_t *late) {
  IT8888_IRQ_INFO f;
  DWORD r = 0;
  if (!DeviceIoControl(q->dev, IOCTL_IT8888_IRQ_INFO, NULL, 0, &f, sizeof(f), &r, NULL))
    return -1;
  *count = f.Count;
  *late = f.StillActive;
  return 0;
}

void isa8888_win32_irq_close(isa8888_backend *be, isa8888_win32_irq *q) {
  win32_ctx *c = be ? (win32_ctx *)be->ctx : NULL;
  if (!q)
    return;
  if (c)
    raw_ioctl(c, IOCTL_IT8888_IRQ_DISARM, NULL, 0, NULL, 0); /* no bus cycle in this mode */
  CloseHandle(q->dev);
  free(q);
}

#else /* !_WIN32 or ISA8888_NO_DRIVER */

#include <stdio.h>
#include <string.h>

int isa8888_win32_open(isa8888_backend *be, char *err, size_t errlen) {
  memset(be, 0, sizeof(*be));
  if (err)
    snprintf(err, errlen, "no driver code in this build (simulator-only, or not Windows)");
  return -1;
}
int isa8888_win32_open_no_config(isa8888_backend *be, char *err, size_t errlen) {
  return isa8888_win32_open(be, err, errlen);
}
int isa8888_win32_open_named(isa8888_backend *be, const char *selector, int no_config, char *err, size_t errlen) {
  (void)selector; (void)no_config;
  return isa8888_win32_open(be, err, errlen);
}
void isa8888_win32_thread_high(void) {}
int isa8888_win32_find_card(const char *selector, isa8888_card_id *id, char *err, size_t errlen) {
  (void)selector; (void)id;
  if (err && errlen) err[0] = 0;
  return -1;
}
void isa8888_win32_close(isa8888_backend *be) { (void)be; }
uint32_t isa8888_win32_watchdog_count(const isa8888_backend *be) {
  (void)be;
  return 0;
}
int isa8888_win32_cfg_read(const isa8888_backend *be, uint16_t off, uint32_t *val) {
  (void)be; (void)off; (void)val;
  return -1;
}
void isa8888_win32_set_guard(isa8888_backend *be, uint16_t host_port) { (void)be; (void)host_port; }
void isa8888_win32_set_ring_via_driver(isa8888_backend *be, int on) { (void)be; (void)on; }
int isa8888_win32_driver_safety(const isa8888_backend *be, char *buf, size_t n) { (void)be; (void)buf; (void)n; return -1; }
int isa8888_win32_driver_version(const isa8888_backend *be, char *buf, size_t n) { (void)be; (void)buf; (void)n; return -1; }
int isa8888_win32_alias(const isa8888_backend *be, uint16_t *alias) { (void)be; (void)alias; return -1; }
int isa8888_win32_cards(isa8888_card_id *out, int max) { (void)out; (void)max; return 0; }
int isa8888_win32_irq_open(isa8888_backend *be, isa8888_win32_irq **irq, unsigned *number, char *err, size_t errlen) {
  (void)be; (void)number;
  *irq = NULL;
  if (err && errlen) snprintf(err, errlen, "no driver code in this build");
  return -1;
}
int isa8888_win32_irq_wait(isa8888_win32_irq *irq, unsigned ms) { (void)irq; (void)ms; return -1; }
int isa8888_win32_irq_resume(isa8888_win32_irq *irq) { (void)irq; return -1; }
int isa8888_win32_irq_count(isa8888_win32_irq *irq, uint32_t *count, uint32_t *late) { (void)irq; (void)count; (void)late; return -1; }
void isa8888_win32_irq_close(isa8888_backend *be, isa8888_win32_irq *irq) { (void)be; (void)irq; }
int isa8888_win32_open_card(const char *selector, void **handle, isa8888_card_id *id, char *err, size_t errlen) {
  (void)selector; (void)handle; (void)id;
  if (err && errlen) err[0] = 0;
  return -1;
}
uint32_t isa8888_win32_guard_count(const isa8888_backend *be, uint32_t *blocks) {
  (void)be;
  if (blocks)
    *blocks = 0;
  return 0;
}

#endif
