/* SPDX-License-Identifier: MIT */
/*
 * pktping.h - a small user of a packet driver, for tests: gets an address by
 * DHCP, asks for the router's card address, and pings the router with checked
 * bytes.  Real mode, for one source file.  For nettest and gusflop.
 *
 * The receiver runs inside the packet driver: build with -s -zu.
 */
#ifndef PKTPING_H
#define PKTPING_H

#define PK_MAX 1514u
#define PK_IP  34u                    /* behind the Ethernet and IP headers */

typedef struct pk_net {
  u8 vec;                             /* the packet interrupt, 0 = no driver */
  u8 mac[6], router_mac[6];
  u8 ip[4], router[4], server[4], mask[4];
  volatile u8 have_offer, have_ack, have_router;
  volatile u16 replies, bad, sent, refused, arps;
  u16 bytes;                          /* of data in a ping */
  int h_ip, h_arp;
} pk_net;
static pk_net pk;

static u8 pk_in[PK_MAX + 8u], pk_out[PK_MAX + 8u], pk_arp[60];
static volatile u8 pk_full;
static unsigned pk_got;

typedef struct pk_regs { u16 ax, bx, cx, dx, si, di, ds, es, cf; } pk_regs;

static void pk_call(pk_regs *r) {
  union REGS i, o;
  struct SREGS s;
  memset(&i, 0, sizeof i);
  memset(&s, 0, sizeof s);
  i.x.ax = r->ax; i.x.bx = r->bx; i.x.cx = r->cx; i.x.dx = r->dx; i.x.si = r->si; i.x.di = r->di;
  s.ds = r->ds; s.es = r->es;
  int86x(pk.vec, &i, &o, &s);
  r->ax = o.x.ax; r->bx = o.x.bx; r->cx = o.x.cx; r->dx = o.x.dx; r->si = o.x.si; r->di = o.x.di;
  r->ds = s.ds; r->es = s.es; r->cf = o.x.cflag != 0;
}

/* 0 = sent, else the driver's error number */
static int pk_send(const void FAR *b, unsigned n) {
  pk_regs r;
  memset(&r, 0, sizeof r);
  r.ax = 0x0400;
  r.cx = n;
  r.ds = FP_SEG(b);
  r.si = FP_OFF(b);
  pk_call(&r);
  return r.cf ? r.dx >> 8 : 0;
}

static u16 pk_sum(const u8 *b, unsigned n) {
  u32 s = 0;
  unsigned i;
  for (i = 0; i + 1u < n; i += 2u)
    s += (u32)b[i] << 8 | b[i + 1u];
  if (n & 1u)
    s += (u32)b[n - 1u] << 8;
  while (s >> 16)
    s = (s & 0xFFFFul) + (s >> 16);
  return (u16)~s;
}
static void pk_be(u8 *b, u16 v) { b[0] = (u8)(v >> 8); b[1] = (u8)v; }

static u8 pk_byte(u16 seq, unsigned i) { return (u8)(i * 7u + seq * 13u + (i >> 8)); }

/* an answer to who has our address, or a question for the router's */
static void pk_send_arp(int answer) {
  u8 *a = pk_arp;
  memset(a, 0, sizeof pk_arp);
  memset(a, 0xFF, 6);
  memcpy(a + 6, pk.mac, 6);
  pk_be(a + 12, 0x0806);
  pk_be(a + 14, 1);
  pk_be(a + 16, 0x0800);
  a[18] = 6;
  a[19] = 4;
  pk_be(a + 20, (u16)(answer ? 2u : 1u));
  memcpy(a + 22, pk.mac, 6);
  memcpy(a + 28, pk.ip, 4);
  if (answer) {
    memcpy(a, pk_in + 22, 6);
    memcpy(a + 32, pk_in + 22, 10);
    pk.arps++;
  } else {
    memcpy(a + 38, pk.router, 4);
  }
  (void)pk_send(a, sizeof pk_arp);
}

static void pk_dhcp_in(const u8 *b, unsigned n) {
  const u8 *o = b + 240;
  unsigned kind = 0;
  if (n < 244u || b[0] != 2 || memcmp(b + 28, pk.mac, 6))
    return;
  while (o < b + n && *o != 255) {
    if (*o == 0) {
      ++o;
      continue;
    }
    if (*o == 53) kind = o[2];
    if (*o == 1) memcpy(pk.mask, o + 2, 4);
    if (*o == 3) memcpy(pk.router, o + 2, 4);
    if (*o == 54) memcpy(pk.server, o + 2, 4);
    o += 2u + o[1];
  }
  if (kind == 2u && !pk.have_offer) {
    memcpy(pk.ip, b + 16, 4);
    pk.have_offer = 1;
  } else if (kind == 5u) {
    pk.have_ack = 1;
  }
}

static void pk_look(unsigned n) {
  const u8 *b = pk_in;
  unsigned i;
  if (b[12] == 8 && b[13] == 6) {
    if (b[21] == 1 && !memcmp(b + 38, pk.ip, 4) && pk.have_ack)
      pk_send_arp(1);
    if (b[21] == 2 && !memcmp(b + 28, pk.router, 4)) {
      memcpy(pk.router_mac, b + 22, 6);
      pk.have_router = 1;
    }
    return;
  }
  if (b[12] != 8 || b[13] != 0 || b[14] != 0x45)
    return;
  if (b[23] == 17 && b[37] == 68)
    pk_dhcp_in(b + 42, n - 42u);
  if (b[23] == 1 && b[34] == 0 && b[38] == 0x88) {
    u16 seq = (u16)(b[40] << 8 | b[41]);
    unsigned size = (b[16] << 8 | b[17]) - 28u;
    if (size != pk.bytes || size + 42u > n) {
      pk.bad++;
      return;
    }
    for (i = 0; i < size; ++i)
      if (b[42u + i] != pk_byte(seq, i)) {
        pk.bad++;
        return;
      }
    pk.replies++;
  }
}

/* The driver calls: AX = 0, CX = length: where to? then AX = 1: it is there. */
#pragma aux pk_receiver parm [ax] [bx] [cx] value [es di] modify exact [ax bx cx dx si di es];
static u8 FAR * __far __loadds pk_receiver(u16 what, u16 h, u16 n) {
  (void)h;
  if (what == 0) {
    if (n > PK_MAX || pk_full)
      return (u8 FAR *)0;
    pk_full = 1;
    pk_got = n;
    return pk_in;
  }
  pk_look(pk_got);
  pk_full = 0;
  return pk_in;
}

static int pk_type(u16 type) {
  static u8 t[2];
  pk_regs r;
  pk_be(t, type);
  memset(&r, 0, sizeof r);
  r.ax = 0x0201;
  r.bx = 0xFFFF;
  r.cx = 2;
  r.ds = FP_SEG(t);
  r.si = FP_OFF(t);
  r.es = FP_SEG((void FAR *)pk_receiver);
  r.di = FP_OFF((void FAR *)pk_receiver);
  pk_call(&r);
  return r.cf ? -(int)(r.dx >> 8) : (int)r.ax;
}

static void pk_close(void) {
  pk_regs r;
  int k;
  for (k = 0; k < 2; ++k) {
    int *h = k ? &pk.h_arp : &pk.h_ip;
    if (*h > 0) {
      memset(&r, 0, sizeof r);
      r.ax = 0x0300;
      r.bx = (u16)*h;
      pk_call(&r);
    }
    *h = 0;
  }
}

/* Finds the driver and asks it for IP and ARP packets.  NULL = done, else why not. */
static const char *pk_open(void) {
  unsigned v;
  pk_regs r;
  memset(&pk, 0, sizeof pk);
  for (v = 0x60; v <= 0x80u && !pk.vec; ++v) {
    const char FAR *e = *(const char FAR * FAR *)MK_FP(0, v * 4u);
    if (e && !_fmemcmp(e + 3, "PKT DRVR", 9))
      pk.vec = (u8)v;
  }
  if (!pk.vec)
    return "no packet driver (ne8888)";
  if ((pk.h_ip = pk_type(0x0800)) <= 0 || (pk.h_arp = pk_type(0x0806)) <= 0) {
    pk_close();
    return "the packet driver gives no IP packets (another program has them?)";
  }
  memset(&r, 0, sizeof r);
  r.ax = 0x0600;
  r.bx = (u16)pk.h_ip;
  r.cx = 6;
  r.es = FP_SEG(pk.mac);
  r.di = FP_OFF(pk.mac);
  pk_call(&r);
  return r.cf ? "the packet driver does not tell the card's address" : 0;
}

static void pk_ip(u8 *b, unsigned size, u8 kind, const u8 *to, const u8 *from) {
  static u16 id;
  memset(b + 14, 0, 20);
  pk_be(b + 12, 0x0800);
  b[14] = 0x45;
  pk_be(b + 16, (u16)(20u + size));
  pk_be(b + 18, ++id);
  b[22] = 64;
  b[23] = kind;
  memcpy(b + 26, from, 4);
  memcpy(b + 30, to, 4);
  pk_be(b + 24, pk_sum(b + 14, 20));
  memcpy(b + 6, pk.mac, 6);
}

/* 1 discover, 3 request, 7 release */
static void pk_dhcp(u8 kind) {
  static const u8 all[4] = { 255, 255, 255, 255 }, none[4] = { 0, 0, 0, 0 };
  u8 *b = pk_out, *d = b + 42, *o = d + 240;
  memset(b, 0, 14u + 28u + 300u);
  memset(b, 0xFF, 6);
  if (kind == 7u && pk.have_router && !memcmp(pk.server, pk.router, 4))
    memcpy(b, pk.router_mac, 6);
  d[0] = 1; d[1] = 1; d[2] = 6;
  memcpy(d + 4, "8888", 4);
  if (kind == 7u)
    memcpy(d + 12, pk.ip, 4);
  memcpy(d + 28, pk.mac, 6);
  d[236] = 0x63; d[237] = 0x82; d[238] = 0x53; d[239] = 0x63;
  *o++ = 53; *o++ = 1; *o++ = kind;
  if (kind != 1u) {
    *o++ = 54; *o++ = 4; memcpy(o, pk.server, 4); o += 4;
  }
  if (kind == 3u) {
    *o++ = 50; *o++ = 4; memcpy(o, pk.ip, 4); o += 4;
  }
  *o++ = 55; *o++ = 2; *o++ = 1; *o++ = 3;
  *o = 255;
  pk_be(b + 34, 68);
  pk_be(b + 36, 67);
  pk_be(b + 38, 8u + 300u);
  pk_ip(b, 308, 17, kind == 7u ? pk.server : all, kind == 7u ? pk.ip : none);
  (void)pk_send(b, 14u + 20u + 308u);
}

/* until *flag, or that many BIOS ticks */
static int pk_wait(volatile u8 *flag, unsigned ticks) {
  volatile u32 FAR *t = (volatile u32 FAR *)MK_FP(0x40, 0x6C);
  u32 t0 = *t;
  while (!*flag && *t - t0 < ticks) {
  }
  return *flag;
}

/* An address, the router, its card address.  NULL = done, else why not. */
static const char *pk_start(void) {
  unsigned i;
  for (i = 0; i < 4u && !pk.have_offer; ++i) {
    pk_dhcp(1);
    (void)pk_wait(&pk.have_offer, 40);
  }
  if (!pk.have_offer)
    return "nobody answers DHCP (is the cable in?)";
  for (i = 0; i < 4u && !pk.have_ack; ++i) {
    pk_dhcp(3);
    (void)pk_wait(&pk.have_ack, 40);
  }
  if (!pk.have_ack)
    return "the router offers an address and then does not give it";
  if (!memcmp(pk.router, "\0\0\0\0", 4))
    memcpy(pk.router, pk.server, 4);
  for (i = 0; i < 4u && !pk.have_router; ++i) {
    pk_send_arp(0);
    (void)pk_wait(&pk.have_router, 20);
  }
  return pk.have_router ? 0 : "the router does not answer ARP";
}

/* One ping to the router.  Not from two places at once.  0 = the driver could
   not send it now. */
static int pk_ping(void) {
  u8 *b = pk_out;
  u16 seq = ++pk.sent;
  unsigned i;
  memcpy(b, pk.router_mac, 6);
  b[34] = 8;
  b[35] = 0;
  b[36] = b[37] = 0;
  pk_be(b + 38, 0x8888);
  pk_be(b + 40, seq);
  for (i = 0; i < pk.bytes; ++i)
    b[42u + i] = pk_byte(seq, i);
  pk_be(b + 36, pk_sum(b + 34, 8u + pk.bytes));
  pk_ip(b, 8u + pk.bytes, 1, pk.router, pk.ip);
  if (pk_send(b, 42u + pk.bytes)) {
    pk.refused++;
    pk.sent--;
    return 0;
  }
  return 1;
}

static void pk_end(void) {
  if (pk.have_ack)
    pk_dhcp(7);
  pk_close();
}

#endif
