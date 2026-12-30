/* SPDX-License-Identifier: MIT */
/* Host tests for core/hw/service_hw: the service contract on a mock
   platform.  Each case checks the exact bus cycles against the Windows path
   (backends/win32 plus it8888vdma.sys) for the same call. */
#include <stdio.h>
#include <string.h>
#include "../include/isa8888/service_hw.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

/* ---- mock platform: a log of bus cycles and a small IT8888 model ---- */

#define K_IOR 1
#define K_IOW 2
#define K_CFR 3
#define K_CFW 4
#define K_SLEEP 5

typedef struct ev {
  uint8_t kind;
  uint8_t width;
  uint16_t addr;
  uint32_t val;
} ev;

#define LOG_MAX 160
static ev lg[LOG_MAX];
static unsigned nlg;
static uint32_t clk;          /* microseconds */
static uint32_t cost = 5;     /* per access */
static uint32_t slow_next;    /* the next access takes this long */
static uint32_t cfg[64];      /* config dwords */
static int cfg04_gone;        /* 04h reads all ones */
static uint8_t port_val = 0x5A;

static void put(uint8_t kind, uint8_t width, uint16_t addr, uint32_t val)
{
  if (nlg < LOG_MAX) {
    lg[nlg].kind = kind;
    lg[nlg].width = width;
    lg[nlg].addr = addr;
    lg[nlg].val = val;
  }
  nlg++;
}

static void tick(void)
{
  clk += cost;
  if (slow_next) {
    clk += slow_next;
    slow_next = 0;
  }
}

static int m_r8(void *c, uint16_t p, uint8_t *v)
{
  (void)c;
  tick();
  *v = port_val;
  put(K_IOR, 1, p, *v);
  return 0;
}
static int m_w8(void *c, uint16_t p, uint8_t v)
{
  (void)c;
  tick();
  put(K_IOW, 1, p, v);
  return 0;
}
static int m_r16(void *c, uint16_t p, uint16_t *v)
{
  (void)c;
  tick();
  *v = 0x1234;
  put(K_IOR, 2, p, *v);
  return 0;
}
static int m_w16(void *c, uint16_t p, uint16_t v)
{
  (void)c;
  tick();
  put(K_IOW, 2, p, v);
  return 0;
}
static int m_w32(void *c, uint16_t p, uint32_t v)
{
  (void)c;
  tick();
  put(K_IOW, 4, p, v);
  return 0;
}
static int m_cfr(void *c, uint8_t off, uint8_t w, uint32_t *v)
{
  uint32_t x;
  (void)c;
  tick();
  x = cfg[(off >> 2) & 63u];
  if (off == 0x04 && cfg04_gone)
    x = 0xFFFFFFFFul;
  if (w == 2)
    x = (x >> ((off & 2u) * 8u)) & 0xFFFFu;
  else if (w == 1)
    x = (x >> ((off & 3u) * 8u)) & 0xFFu;
  *v = x;
  put(K_CFR, w, off, x);
  return 0;
}
static int m_cfw(void *c, uint8_t off, uint8_t w, uint32_t v)
{
  (void)c;
  tick();
  if (w == 4)
    cfg[(off >> 2) & 63u] = v;
  else if (w == 2) {
    uint32_t sh = (off & 2u) * 8u;
    cfg[(off >> 2) & 63u] = (uint32_t)((cfg[(off >> 2) & 63u] & ~(0xFFFFul << sh)) | ((v & 0xFFFFul) << sh));
  }
  put(K_CFW, w, off, v);
  return 0;
}
static uint32_t m_ticks(void *c)
{
  (void)c;
  return clk++;  /* a read moves the clock on, so spins end */
}
static void m_sleep(void *c, uint32_t ms)
{
  (void)c;
  clk += (uint32_t)(ms * 1000ul);
  put(K_SLEEP, 0, 0, ms);
}
static uint8_t dmabuf[1024];
static int m_dmaw(void *c, uint32_t off, const uint8_t *d, uint32_t n)
{
  (void)c;
  if (off + n <= sizeof dmabuf)
    memcpy(dmabuf + off, d, n);
  return 0;
}

static void reset_model(void)
{
  memset(cfg, 0, sizeof cfg);
  cfg[0] = 0x88881283ul;         /* vendor/device */
  cfg[1] = 0x02000000ul;         /* status/command */
  cfg[0x40 >> 2] = 0x83918381ul; /* the default init's windows */
  cfg[0x44 >> 2] = 0x83B183A1ul;
  cfg[0x48 >> 2] = 0x83D30000ul;
  cfg[0x4C >> 2] = 0x83F383E3ul;
  cfg[0x54 >> 2] = 0x8C003F3Ful;
  cfg04_gone = 0;
  slow_next = 0;
  cost = 5;
  nlg = 0;
}

static void platform(isa8888_platform *p)
{
  memset(p, 0, sizeof(*p));
  p->io_read8 = m_r8;
  p->io_write8 = m_w8;
  p->io_read16 = m_r16;
  p->io_write16 = m_w16;
  p->io_write32 = m_w32;
  p->cfg_read = m_cfr;
  p->cfg_write = m_cfw;
  p->ticks_us = m_ticks;
  p->sleep_ms = m_sleep;
  p->dma_size = 0x10000ul;
  p->dma_phys = 0x00120000ul;
  p->dma_write = m_dmaw;
}

/* ---- expected sequences ---- */

static unsigned pos;
static int at(uint8_t kind, uint16_t addr, uint32_t val)
{
  int ok = pos < nlg && pos < LOG_MAX && lg[pos].kind == kind && lg[pos].addr == addr &&
           lg[pos].val == val;
  if (!ok) {
    if (pos < nlg && pos < LOG_MAX)
      printf("  at %u: got kind %u addr %04X val %08lX, want kind %u addr %04X val %08lX\n", pos,
             lg[pos].kind, lg[pos].addr, (unsigned long)lg[pos].val, kind, addr, (unsigned long)val);
    else
      printf("  at %u: log ends (%u entries), want kind %u addr %04X\n", pos, nlg, kind, addr);
  }
  pos++;
  return ok;
}
#define AT(k, a, v) CHECK(at((k), (a), (v)))
#define SETTLE() AT(K_CFR, 0x00, 0x88881283ul)

static void expect_start(void) { pos = 0; }
static void expect_end(void)
{
  if (pos != nlg)
    printf("  %u bus cycles, want %u\n", nlg, pos);
  CHECK(pos == nlg);
}

/* The arm writes for channel 1, 4096 bytes at 120000h. */
static void expect_arm_writes(uint8_t mode, int unmask)
{
  AT(K_IOW, 0x839D, 0x00);   /* master clear */
  AT(K_IOW, 0x8390, 0x00);   /* address */
  AT(K_IOW, 0x8391, 0x00);
  AT(K_IOW, 0x8392, 0x12);
  AT(K_IOW, 0x8393, 0x00);
  AT(K_IOW, 0x8394, 0xFF);   /* count - 1 */
  AT(K_IOW, 0x8395, 0x0F);
  AT(K_IOW, 0x8398, 0x00);   /* command */
  AT(K_IOW, 0x839B, mode);
  if (unmask)
    AT(K_IOW, 0x839F, 0x00);
}

static void expect_finish_answered(void)
{
  SETTLE();                       /* DdmaSettle */
  AT(K_IOW, 0x839F, 0x04);        /* mask (04h, as the driver) */
  AT(K_IOW, 0x839D, 0x00);        /* master clear */
  SETTLE();
  AT(K_CFR, 0x04, 0x02000000ul);  /* answers */
  SETTLE();
  AT(K_CFR, 0x54, cfg[0x54 >> 2]);
}

/* ---- tests ---- */

static isa8888_svc S;
static isa8888_backend B;

static void open_plain(uint16_t guard)
{
  isa8888_platform p;
  isa8888_svc_opts o;
  platform(&p);
  memset(&o, 0, sizeof o);
  o.guard_port = guard;
  reset_model();
  CHECK(isa8888_svc_open(&S, &p, &o) == ISA8888_SVC_OK);
  isa8888_svc_backend(&S, &B);
  nlg = 0;
}

static void test_open(void)
{
  isa8888_platform p;
  isa8888_svc_opts o;
  uint8_t ch;
  printf("open: window bases, default init\n");
  platform(&p);
  memset(&o, 0, sizeof o);
  reset_model();
  CHECK(isa8888_svc_open(&S, &p, &o) == ISA8888_SVC_OK);
  expect_start();
  for (ch = 0; ch < 8; ch = (uint8_t)(ch + 2)) {
    SETTLE();
    AT(K_CFR, (uint16_t)(0x40 + 2 * ch), cfg[(0x40 + 2 * ch) >> 2]);
  }
  expect_end();
  CHECK(S.ddma_base[0] == 0x8380 && S.ddma_base[1] == 0x8390 && S.ddma_base[3] == 0x83B0);
  CHECK(S.ddma_base[4] == 0 && S.ddma_base[7] == 0x83F0);

  /* default init: command bits, then the six writes, each 40h-4Ch write
     followed by a base refresh, then a last refresh (It8888ApplyDefaultInit) */
  reset_model();
  cfg[0x40 >> 2] = cfg[0x44 >> 2] = cfg[0x48 >> 2] = cfg[0x4C >> 2] = 0;
  o.default_init = 1;
  CHECK(isa8888_svc_open(&S, &p, &o) == ISA8888_SVC_OK);
  expect_start();
  SETTLE();
  AT(K_CFR, 0x04, 0x0000);
  SETTLE();
  AT(K_CFW, 0x04, 0x0007);
  SETTLE();
  AT(K_CFW, 0x40, 0x83918381ul);
  CHECK(nlg == 4 + 6 * 2 + 4 * 8 + 8);  /* command, six writes, four refreshes, last refresh */
  CHECK(S.ddma_base[1] == 0x8390 && S.ddma_base[5] == 0x83D0 && S.ddma_base[4] == 0);
  CHECK(cfg[0x50 >> 2] == 0x01FFF023ul && cfg[0x54 >> 2] == 0x8C003F3Ful);

  /* never write all ones back */
  reset_model();
  cfg04_gone = 1;
  CHECK(isa8888_svc_open(&S, &p, &o) == ISA8888_SVC_NO_ANSWER);
  CHECK(nlg == 2);

  /* a buffer above 16 MiB, or a missing function, is refused */
  p.dma_phys = 0x00FF8000ul;
  o.default_init = 0;
  CHECK(isa8888_svc_open(&S, &p, &o) == ISA8888_SVC_BAD_ARG);
  platform(&p);
  p.cfg_read = 0;
  CHECK(isa8888_svc_open(&S, &p, &o) == ISA8888_SVC_BAD_ARG);
}

static void test_gus_upload(void)
{
  int gone = 7;
  uint32_t r, c54, cs;
  printf("GUS upload: arm, start, finish (no guard port)\n");
  open_plain(0);
  CHECK(B.dma_buf_size(B.ctx) == 0x10000ul);
  CHECK(B.dma_write(B.ctx, 0, (const uint8_t *)"abc", 3) == 0 && dmabuf[1] == 'b');
  CHECK(B.ddma_arm_start(B.ctx, 1, 0x1000, 0) == 0);
  expect_start();
  SETTLE();                           /* DDMA_ARM: settle, no gate */
  expect_arm_writes(0x49, 1);         /* single, read, channel 1 */
  SETTLE();                           /* DDMA_START: settle, unmask */
  AT(K_IOW, 0x839F, 0x00);
  expect_end();
  CHECK(S.armed && S.st.arms == 1 && S.st.starts == 1);

  nlg = 0;
  CHECK(B.ddma_finish(B.ctx, &gone) == 0 && gone == 0);
  expect_start();
  expect_finish_answered();
  expect_end();
  B.finish_info(B.ctx, &r, &c54, &cs);
  CHECK(r == 0 && c54 == 0x8C003F3Ful && cs == 0x02000000ul);
  CHECK(!S.armed);

  /* overflow bits in 54h are written back (write-1-to-clear) */
  nlg = 0;
  cfg[0x54 >> 2] = 0x8C007F7Ful;
  CHECK(B.ddma_finish(B.ctx, &gone) == 0 && gone == 0);
  expect_start();
  expect_finish_answered();
  SETTLE();
  AT(K_CFW, 0x54, 0x8C007F7Ful);
  expect_end();

  /* not answering: 20 reads of 04h, 10 ms apart, then gone */
  nlg = 0;
  cfg04_gone = 1;
  CHECK(B.ddma_finish(B.ctx, &gone) == 0 && gone == 1);
  CHECK(nlg == 3 + 20 * 3);
  B.finish_info(B.ctx, &r, &c54, &cs);
  CHECK(r == 20 && cs == 0xFFFFFFFFul && c54 == 0);
}

static void test_refused(void)
{
  uint8_t v;
  printf("refusals before any bus cycle\n");
  open_plain(0);
  CHECK(B.ddma_arm_start(B.ctx, 0, 16, 0) != 0);     /* no DREQ0 source */
  CHECK(B.ddma_arm_start(B.ctx, 2, 16, 0) != 0);
  CHECK(B.ddma_arm_ring(B.ctx, 5, 16) != 0);
  CHECK(nlg == 0);
  CHECK(B.ddma_arm_start(B.ctx, 1, 0, 0) != 0);      /* count 0: after the settle-free checks */
  CHECK(B.ddma_arm_start(B.ctx, 1, 0x10001ul, 0) != 0);
  CHECK(nlg == 0);
  S.o.channel_allow = 0x08;                          /* only channel 3 */
  CHECK(B.ddma_arm_start(B.ctx, 1, 16, 0) != 0);
  CHECK(nlg == 0);
  S.o.channel_allow = 0;
  CHECK(B.port_read(B.ctx, 0x0100, &v) != 0);        /* outside the driver's allowlist */
  CHECK(B.port_write(B.ctx, 0x0020, 0x20) != 0);     /* the PIC */
  CHECK(nlg == 0);
  CHECK(B.port_read(B.ctx, 0x8246, &v) == 0 && v == 0x5A);
  CHECK(B.port_write(B.ctx, 0x0388, 1) == 0);
  CHECK(nlg == 2);
}

static void test_sb_guard(void)
{
  uint32_t t0;
  int gone;
  uint8_t v;
  printf("SB: rule 6 guard read and gate\n");
  open_plain(0x822C);
  CHECK(B.port_write(B.ctx, 0x822C, 0x40) == 0);     /* a card write */
  CHECK(S.wpend == 1);
  t0 = clk;
  CHECK(B.ddma_arm_start(B.ctx, 1, 0x1000, 0) == 0);
  expect_start();
  AT(K_IOW, 0x822C, 0x40);
  AT(K_IOR, 0x822C, 0x5A);           /* guard read */
  SETTLE();                          /* the gate (raw read, timed) */
  SETTLE();                          /* the driver's settle */
  expect_arm_writes(0x49, 1);
  SETTLE();
  AT(K_IOW, 0x839F, 0x00);
  expect_end();
  CHECK(clk - t0 >= 10000ul);        /* 10 ms off the bus after the guard read */
  CHECK(S.st.guard_reads == 1 && S.st.gates == 1 && S.wpend == 0);

  /* a card read clears the pending write: no guard read before the finish's
     gate, and never one before a finish */
  nlg = 0;
  CHECK(B.port_write(B.ctx, 0x822C, 0xD0) == 0);
  CHECK(B.ddma_finish(B.ctx, &gone) == 0 && gone == 0);
  expect_start();
  AT(K_IOW, 0x822C, 0xD0);
  SETTLE();                          /* gate */
  expect_finish_answered();
  expect_end();

  /* writes to the IT8888's own DDMA registers are not card writes */
  CHECK(B.port_write(B.ctx, 0x839B, 0x59) == 0 && S.wpend == 0);

  /* a slow guard read stops everything, the host-memory calls included */
  CHECK(B.port_write(B.ctx, 0x822C, 0x14) == 0);
  slow_next = 25000;
  nlg = 0;
  CHECK(B.ddma_arm_start(B.ctx, 1, 0x1000, 0) != 0);
  CHECK(nlg == 1 && S.block && S.st.blocks == 1);
  CHECK(B.port_read(B.ctx, 0x822E, &v) != 0);
  CHECK(B.ddma_finish(B.ctx, &gone) != 0 && gone == 1);
  CHECK(B.dma_write(B.ctx, 0, (const uint8_t *)"x", 1) != 0);
  CHECK(B.dma_buf_size(B.ctx) == 0);   /* never asked before the block */
  isa8888_svc_close(&S);
  CHECK(nlg == 1);
}

static void test_ring(void)
{
  int gone;
  printf("SB ring: the proven port path\n");
  open_plain(0);
  CHECK(B.ddma_arm_ring(B.ctx, 1, 0x1000) == 0);
  expect_start();
  SETTLE();                          /* DDMA_ARM settle */
  expect_arm_writes(0x49, 0);        /* armed masked */
  SETTLE();                          /* the timed throw-away read */
  AT(K_IOW, 0x839B, 0x59);           /* mode with auto-init */
  SETTLE();                          /* DDMA_START */
  AT(K_IOW, 0x839F, 0x00);
  expect_end();
  CHECK(S.armed && S.deadline_us == 0);
  CHECK(B.ddma_finish(B.ctx, &gone) == 0 && gone == 0);
  CHECK(B.ddma_ring_path(B.ctx) != 0);
}

/* Channel 5: words, the address without its lowest bit, and only while it is open. */
static void ring16(uint32_t phys, uint8_t a1, uint8_t a2)
{
  int gone;
  isa8888_platform p;
  char err[80] = "";
  reset_model();
  platform(&p);
  p.dma_phys = phys;
  CHECK(isa8888_svc_open(&S, &p, 0) == ISA8888_SVC_OK);
  isa8888_svc_backend(&S, &B);
  nlg = 0;
  CHECK(B.dma16_open(B.ctx, 6, 0x1000, err, sizeof err) != 0 && err[0]);
  CHECK(B.dma16_open(B.ctx, 5, 0x1001, err, sizeof err) != 0);
  CHECK(B.dma16_open(B.ctx, 5, 0x1000, err, 0) == 0);
  CHECK(B.ddma_arm_ring(B.ctx, 5, 0x2000) != 0);   /* longer than was asked for */
  CHECK(nlg == 0);
  CHECK(B.ddma_arm_ring(B.ctx, 5, 0x1000) == 0);
  expect_start();
  SETTLE();
  AT(K_IOW, 0x83DD, 0x00);
  AT(K_IOW, 0x83D0, 0x00);
  AT(K_IOW, 0x83D1, a1);
  AT(K_IOW, 0x83D2, a2);
  AT(K_IOW, 0x83D3, 0x00);
  AT(K_IOW, 0x83D4, 0xFF);                         /* 2048 words */
  AT(K_IOW, 0x83D5, 0x07);
  AT(K_IOW, 0x83D8, 0x00);
  AT(K_IOW, 0x83DB, 0x49);
  SETTLE();
  AT(K_IOW, 0x83DB, 0x59);
  SETTLE();
  AT(K_IOW, 0x83DF, 0x00);
  expect_end();
  CHECK(B.ddma_finish(B.ctx, &gone) == 0 && gone == 0);
  CHECK(B.ddma_arm_ring(B.ctx, 1, 0x1000) == 0 && B.ddma_finish(B.ctx, &gone) == 0);
  CHECK(B.dma16_open(B.ctx, 0, 0, 0, 0) == 0);
  nlg = 0;
  CHECK(B.ddma_arm_ring(B.ctx, 5, 0x1000) != 0 && nlg == 0);
}
static void test_ring16(void)
{
  printf("SB ring on channel 5\n");
  ring16(0x00120000ul, 0x00, 0x12);
  ring16(0x00FF0000ul, 0x80, 0xFF);                /* what passed on the card: buffer offset 8000h */
  ring16(0x00080000ul, 0x00, 0x08);
}

static void test_watchdog(void)
{
  uint64_t now;
  printf("watchdog and the 64-bit clock\n");
  open_plain(0);
  now = B.now_us(B.ctx);
  CHECK(B.ddma_arm_start(B.ctx, 3, 0x100, now + 5000) == 0);
  nlg = 0;
  isa8888_svc_poll(&S);
  CHECK(nlg == 0 && S.armed);
  B.sleep_ms(B.ctx, 6);
  nlg = 0;
  isa8888_svc_poll(&S);
  CHECK(!S.armed && S.st.watchdog == 1 && nlg == 1 + 2 + 4);
  CHECK(lg[1].kind == K_IOW && lg[1].addr == 0x83BF && lg[1].val == 0x04);

  /* close finishes a transfer still armed */
  CHECK(B.ddma_arm_start(B.ctx, 3, 0x100, 0) == 0);
  nlg = 0;
  isa8888_svc_close(&S);
  CHECK(!S.armed && nlg == 1 + 2 + 4);

  /* the 32-bit clock wraps; now_us goes on */
  clk = 0xFFFFFF00ul;
  now = B.now_us(B.ctx);
  clk = 0x00000100ul;
  CHECK(B.now_us(B.ctx) > now && B.now_us(B.ctx) > 0xFFFFFFFFull);

  /* a clock that steps back one DOS tick (55 ms) is held, not wrapped */
  clk = 0x00100000ul;
  now = B.now_us(B.ctx);
  clk = 0x00100000ul - 54925ul;
  CHECK(B.now_us(B.ctx) == now);
  clk = 0x00100000ul + 10ul;
  CHECK(B.now_us(B.ctx) == now + 10u);
}

static void test_batch_and_stop(void)
{
  isa8888_port_op ops[3];
  uint8_t v;
  printf("batches, 16/32-bit access, stop_all\n");
  open_plain(0x822C);
  ops[0].port = 0x8344; ops[0].width = 2; ops[0].reserved = 0; ops[0].value = 0x1043;
  ops[1].port = 0x8347; ops[1].width = 1; ops[1].reserved = 0; ops[1].value = 0xAA;
  ops[2].port = 0x8344; ops[2].width = 4; ops[2].reserved = 0; ops[2].value = 0xAA001043ul;
  CHECK(B.port_batch(B.ctx, ops, 3) == 0 && nlg == 3 && S.wpend == 1);
  ops[1].port = 0x0100;                 /* one bad op: nothing is sent */
  nlg = 0;
  CHECK(B.port_batch(B.ctx, ops, 3) != 0 && nlg == 0);
  {
    uint16_t w;
    CHECK(B.port_read16(B.ctx, 0x8246, &w) == 0 && w == 0x1234 && S.wpend == 0);
  }
  CHECK(B.port_write32(B.ctx, 0x8344, 0x01020304ul) == 0 && lg[nlg - 1].width == 4);
  B.stop_all(B.ctx);
  nlg = 0;
  CHECK(B.port_read(B.ctx, 0x8246, &v) != 0);
  CHECK(B.port_write(B.ctx, 0x8246, 1) != 0);
  CHECK(B.ddma_arm_start(B.ctx, 1, 16, 0) != 0);
  CHECK(nlg == 0);

  /* without a guard port, stop_all also stops every call (the bridge makes
     none after it; on Windows the backend only stopped the guarded path) */
  open_plain(0);
  B.stop_all(B.ctx);
  CHECK(B.port_read(B.ctx, 0x8246, &v) != 0 && nlg == 0);

  /* no 16/32-bit platform access: the backend leaves those entries empty */
  {
    isa8888_platform p;
    platform(&p);
    p.io_read16 = 0;
    p.io_write32 = 0;
    p.dma_size = 0;
    CHECK(isa8888_svc_open(&S, &p, 0) == ISA8888_SVC_OK);
    isa8888_svc_backend(&S, &B);
    CHECK(B.port_read16 == 0 && B.port_write32 == 0 && B.port_write16 != 0);
    CHECK(B.ddma_arm_start == 0 && B.ddma_arm_ring == 0 && B.dma_buf_size(B.ctx) == 0);
  }
}

static int m_dmar(void *c, uint32_t off, uint8_t *d, uint32_t n)
{
  (void)c;
  memcpy(d, dmabuf + off, n);
  return 0;
}

static void open_floppy(int stop_on_slow)
{
  isa8888_platform p;
  isa8888_svc_opts o;
  platform(&p);
  p.dma_read = m_dmar;
  memset(&o, 0, sizeof o);
  o.channel_allow = 0x06;
  o.stop_on_slow = stop_on_slow;
  reset_model();
  CHECK(isa8888_svc_open(&S, &p, &o) == ISA8888_SVC_OK);
  isa8888_svc_backend(&S, &B);
  nlg = 0;
}

/* backends/win32 arm_fdc: gate, arm masked, gate, command 00h, start; the
   finish begins with a gate read */
static void expect_fdc_arm(uint8_t mode)
{
  SETTLE();                 /* gate */
  SETTLE();                 /* DDMA_ARM: settle */
  AT(K_IOW, 0x83AD, 0x00);
  AT(K_IOW, 0x83A0, 0x00);  /* 120200h */
  AT(K_IOW, 0x83A1, 0x02);
  AT(K_IOW, 0x83A2, 0x12);
  AT(K_IOW, 0x83A3, 0x00);
  AT(K_IOW, 0x83A4, 0xFF);
  AT(K_IOW, 0x83A5, 0x11);
  AT(K_IOW, 0x83A8, 0x00);
  AT(K_IOW, 0x83AB, mode);
  SETTLE();                 /* gate */
  AT(K_IOW, 0x83A8, 0x00);  /* command 00h */
  SETTLE();                 /* DDMA_START */
  AT(K_IOW, 0x83AF, 0x00);
}

static void test_floppy_calls(void)
{
  int gone = 7;
  uint8_t b[4];
  printf("floppy: both directions on channel 2, buffer reads, stop on slow\n");
  open_plain(0);
  CHECK(B.dma_read == 0 && B.ddma_arm_read == 0);   /* a platform without dma_read */
  open_floppy(0);
  CHECK(B.dma_isa_offset(B.ctx, 0x2400) == 0 && B.dma_isa_offset(B.ctx, 0x10001ul) == 0xFFFFFFFFul);
  S.p.dma_phys = 0x12F000ul;                        /* a buffer across a 64 KB line */
  CHECK(B.dma_isa_offset(B.ctx, 0x1000) == 0 && B.dma_isa_offset(B.ctx, 0x1001) == 0x1000ul);
  CHECK(B.ddma_arm_read(B.ctx, 2, 0, 0x1001, 0) != 0 && nlg == 0);
  S.p.dma_phys = 0x120000ul;
  dmabuf[0x202] = 0x77;
  CHECK(B.dma_read(B.ctx, 0x200, b, 4) == 0 && b[2] == 0x77);
  CHECK(B.dma_read(B.ctx, 0xFFFE, b, 4) != 0);

  CHECK(B.ddma_arm_read(B.ctx, 1, 0x200, 0x1200, 0) != 0 && nlg == 0);
  CHECK(B.ddma_arm_read(B.ctx, 2, 0x200, 0x1200, 0) == 0);
  expect_start();
  expect_fdc_arm(0x46);     /* single, write to memory, channel 2 */
  expect_end();
  nlg = 0;
  CHECK(B.ddma_finish(B.ctx, &gone) == 0 && gone == 0);
  expect_start();
  SETTLE();                 /* gate */
  SETTLE();
  AT(K_IOW, 0x83AF, 0x04);
  AT(K_IOW, 0x83AD, 0x00);
  CHECK(nlg == 8);
  nlg = 0;
  CHECK(B.ddma_arm_write(B.ctx, 2, 0x200, 0x1200, 0) == 0);
  expect_start();
  expect_fdc_arm(0x4A);
  expect_end();
  /* the gate before a finish is slow: no window writes, stopped */
  nlg = 0;
  slow_next = 25000;
  CHECK(B.ddma_finish(B.ctx, &gone) != 0 && gone == 1 && nlg == 1 && S.block);

  /* stop_on_slow: any slow access ends everything, in the middle of a call too */
  open_floppy(1);
  slow_next = 25000;
  CHECK(B.port_read(B.ctx, 0x87F4, b) == 0 && S.block && S.st.blocks == 1);
  nlg = 0;
  CHECK(B.port_read(B.ctx, 0x87F4, b) != 0 && B.port_write(B.ctx, 0x87F5, 0) != 0);
  CHECK(B.ddma_arm_start(B.ctx, 1, 16, 0) != 0 && B.ddma_arm_read(B.ctx, 2, 0, 16, 0) != 0);
  CHECK(B.ddma_finish(B.ctx, &gone) != 0 || gone == 1);
  CHECK(nlg == 0);
  open_floppy(1);
  slow_next = 25000;        /* the settle read of the arm */
  CHECK(B.ddma_arm_start(B.ctx, 1, 0x1000, 0) != 0 && nlg == 1);
  /* without it, a slow access is only counted, as before */
  open_floppy(0);
  slow_next = 25000;
  CHECK(B.port_read(B.ctx, 0x87F4, b) == 0 && !S.block && S.st.slow == 1);
}

int main(void)
{
  test_open();
  test_gus_upload();
  test_refused();
  test_sb_guard();
  test_ring();
  test_ring16();
  test_watchdog();
  test_batch_and_stop();
  test_floppy_calls();
  if (fails) {
    printf("service_hw: %d FAILED\n", fails);
    return 1;
  }
  printf("service_hw: all passed\n");
  return 0;
}
