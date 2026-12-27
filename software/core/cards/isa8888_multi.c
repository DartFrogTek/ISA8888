/* SPDX-License-Identifier: MIT */
/* Serial, parallel and game port behind the IT8888: see isa8888_multi.h. */
#include "isa8888_multi.h"
#include <string.h>

typedef struct mu_ctx { const isa8888_backend *be; uint16_t port, quiet; int failed; } mu_ctx;

static uint8_t mu_rd(mu_ctx *c, int reg)
{
  uint8_t v = 0xFF;
  if (!c->failed && c->be->port_read(c->be->ctx, (uint16_t)(c->port + reg), &v) != 0) c->failed = 1;
  return c->failed ? 0xFF : v;
}
/* a write, then a read of a register that does not mind (`quiet`) */
static void mu_wr(mu_ctx *c, int reg, uint8_t v)
{
  if (!c->failed && c->be->port_write(c->be->ctx, (uint16_t)(c->port + reg), v) != 0) c->failed = 1;
  (void)mu_rd(c, c->quiet);
}
static uint64_t mu_now(mu_ctx *c) { return c->be->now_us ? c->be->now_us(c->be->ctx) : 0; }
static void mu_begin(mu_ctx *c, const isa8888_backend *be, uint16_t port, uint16_t quiet)
{
  c->be = be; c->port = port; c->quiet = quiet; c->failed = 0;
}

/* ---- serial ---- */
#define UA_IER 1
#define UA_IIR 2
#define UA_LCR 3
#define UA_MCR 4
#define UA_LSR 5
#define UA_MSR 6
#define UA_SCR 7
#define UA_LOOP 0x10

const char *isa8888_uart_name(int kind)
{
  static const char *const n[4] = { "8250", "16450", "16550 (its buffer does not work)", "16550A" };
  return kind >= 0 && kind < 4 ? n[kind] : "?";
}
/* one byte round the loop; 1 = it came back as it was */
static int ua_byte(mu_ctx *c, uint8_t v)
{
  uint64_t end = mu_now(c) + 50000ul;
  uint32_t n = 0;
  mu_wr(c, 0, v);
  while (!(mu_rd(c, UA_LSR) & 1u)) {
    if (c->failed || (c->be->now_us ? mu_now(c) > end : ++n > 50000ul)) return 0;
  }
  return mu_rd(c, 0) == v && !c->failed;
}
static void ua_speed(mu_ctx *c, unsigned div)
{
  mu_wr(c, UA_LCR, 0x83);
  mu_wr(c, 0, (uint8_t)(div & 0xFFu));
  mu_wr(c, 1, (uint8_t)(div >> 8));
  mu_wr(c, UA_LCR, 0x03);                    /* 8 bits, no parity */
}

int isa8888_uart_test(const isa8888_backend *be, uint16_t port, isa8888_uart *u)
{
  static const uint8_t line[4][2] = { { 0x01, 0x20 }, { 0x02, 0x10 }, { 0x04, 0x40 }, { 0x08, 0x80 } };   /* control bit, status bit */
  mu_ctx c;
  uint8_t ier, lcr, mcr, dl, dm, v;
  unsigned i;
  uint64_t t;
  memset(u, 0, sizeof(*u));
  mu_begin(&c, be, port, UA_LCR);
  ier = mu_rd(&c, UA_IER);
  lcr = mu_rd(&c, UA_LCR);
  mcr = mu_rd(&c, UA_MCR);
  if (c.failed) return -1;
  /* bits that every one of these chips reads as 0 */
  if ((ier & 0xF0) || (mcr & 0xC0) || (mu_rd(&c, UA_IIR) & 0x30)) return c.failed ? -1 : 1;
  mu_wr(&c, UA_LCR, 0x1B);
  v = mu_rd(&c, UA_LCR);
  mu_wr(&c, UA_LCR, 0x03);
  if (c.failed) return -1;
  if (v != 0x1B || mu_rd(&c, UA_LCR) != 0x03) { mu_wr(&c, UA_LCR, lcr); return c.failed ? -1 : 1; }
  mu_wr(&c, UA_IER, 0);
  mu_wr(&c, UA_LCR, 0x83);
  dl = mu_rd(&c, 0);
  dm = mu_rd(&c, 1);
  mu_wr(&c, UA_LCR, 0x03);

  mu_wr(&c, UA_SCR, 0x5A); i = mu_rd(&c, UA_SCR) == 0x5A;
  mu_wr(&c, UA_SCR, 0xA5); i = i && mu_rd(&c, UA_SCR) == 0xA5;
  mu_wr(&c, UA_IIR, 0x01);                   /* FIFO on */
  v = (uint8_t)(mu_rd(&c, UA_IIR) >> 6);
  mu_wr(&c, UA_IIR, 0x00);
  u->kind = v == 3 ? ISA8888_UART_16550A : v == 2 ? ISA8888_UART_16550 : i ? ISA8888_UART_16450 : ISA8888_UART_8250;

  mu_wr(&c, UA_MCR, UA_LOOP);                /* the pins stay quiet from here on */
  for (i = 0; i < 4; ++i) {
    mu_wr(&c, UA_MCR, (uint8_t)(UA_LOOP | line[i][0]));
    v = (uint8_t)(mu_rd(&c, UA_MSR) & 0xF0);
    u->lines_bad |= (unsigned)(v ^ line[i][1]);
  }
  mu_wr(&c, UA_MCR, UA_LOOP);
  for (i = 0; i < 16 && (mu_rd(&c, UA_LSR) & 1u); ++i) (void)mu_rd(&c, 0);
  ua_speed(&c, 12);
  for (i = 0; i < 8 && !c.failed; ++i) {
    t = mu_now(&c);
    ++u->sent;
    if (!ua_byte(&c, (uint8_t)(0x55 + i * 0x37))) { ++u->wrong; break; }
    t = mu_now(&c) - t;
    if (!u->byte_us || t < u->byte_us) u->byte_us = (uint32_t)t;     /* the fastest: the PC may have been busy at others */
  }
  ua_speed(&c, 1);
  for (i = 0; i < 256 && !c.failed && u->wrong < 4; ++i) { ++u->sent; if (!ua_byte(&c, (uint8_t)i)) ++u->wrong; }

  mu_wr(&c, UA_LCR, 0x83);
  mu_wr(&c, 0, dl);
  mu_wr(&c, 1, dm);
  mu_wr(&c, UA_LCR, lcr);
  mu_wr(&c, UA_MCR, (uint8_t)(mcr & 0x1F));
  mu_wr(&c, UA_IER, ier);
  return c.failed ? -1 : 0;
}

/* ---- parallel ---- */
/* Control: 01h strobe, 02h line feed, 04h not reset, 08h select, 10h interrupt, 20h data lines in.
   Strobe and interrupt stay 0, reset stays off. */
int isa8888_lpt_test(const isa8888_backend *be, uint16_t port, isa8888_lpt *l)
{
  mu_ctx c;
  uint8_t data, ctl, a, b;
  unsigned i;
  memset(l, 0, sizeof(*l));
  mu_begin(&c, be, port, 1);
  data = mu_rd(&c, 0);
  ctl = mu_rd(&c, 2);
  mu_wr(&c, 2, 0x0C);
  a = (uint8_t)(mu_rd(&c, 2) & 0x1F);
  mu_wr(&c, 2, 0x0E);
  b = (uint8_t)(mu_rd(&c, 2) & 0x1F);
  if (c.failed) return -1;
  if (a != 0x0C || b != 0x0E) { mu_wr(&c, 2, (uint8_t)(ctl & 0x0E)); return c.failed ? -1 : 1; }
  mu_wr(&c, 2, 0x0C);
  for (i = 0; i < 256; ++i) {
    a = (uint8_t)(i ^ (i << 1) ^ (i & 1 ? 0xFF : 0));       /* each value once, most lines changing */
    mu_wr(&c, 0, a);
    if (mu_rd(&c, 0) != a) ++l->wrong;
  }
  l->status = mu_rd(&c, 1);
  mu_wr(&c, 2, 0x2C);
  mu_wr(&c, 0, 0x55); a = mu_rd(&c, 0);
  mu_wr(&c, 0, 0xAA); b = mu_rd(&c, 0);
  l->bidir = a != 0x55 || b != 0xAA;          /* the cable is read, not what was written */
  mu_wr(&c, 2, (uint8_t)((ctl & 0x0E) == 0x0E ? 0x0E : 0x0C));
  mu_wr(&c, 0, data);
  return c.failed ? -1 : 0;
}

/* ---- game port ---- */
int isa8888_game_test(const isa8888_backend *be, uint16_t port, isa8888_game *g)
{
  mu_ctx c;
  uint64_t t0, t = 0;
  uint32_t n = 0;
  uint8_t v, up = 0;
  int i, any = 0;
  memset(g, 0, sizeof(*g));
  mu_begin(&c, be, port, 0);
  g->before = mu_rd(&c, 0);
  if (!c.failed && be->port_write(be->ctx, port, 0xFF) != 0) c.failed = 1;
  t0 = mu_now(&c);
  g->after = mu_rd(&c, 0);
  up = (uint8_t)(g->after & 0x0F);
  do {
    v = mu_rd(&c, 0);
    t = be->now_us ? mu_now(&c) - t0 : n;
    for (i = 0; i < 4; ++i)
      if ((up >> i & 1) && !(v >> i & 1)) { up = (uint8_t)(up & ~(1u << i)); g->us[i] = t ? (uint32_t)t : 1u; any = 1; }
    ++n;
  } while (!c.failed && up && t < 10000u);     /* 100 kOhm take 1.1 ms, some sticks more */
  return c.failed ? -1 : !any;
}
