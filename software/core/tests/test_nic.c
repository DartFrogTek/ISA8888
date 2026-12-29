/* SPDX-License-Identifier: MIT */
/* Host tests for cards/isa8888_nic on a model of the 8390: a ring in its own
   RAM, frames that come at any time, one frame on the wire at a time. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../cards/isa8888_nic.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); if (++fails > 20) exit(1); } } while (0)

static uint8_t ram[0x10000], cr, isr, imr, dcr, rcr, tcr, tsr, pstart, pstop, bnry, curr, tpsr, par[6], mar[8];
static unsigned rsar, rbcr, tbcr, lo_w, hi_a, accesses, fail_at, back_to_back, locked, bad_isr, bad_page, bad_width;
static int wrote, slot8, no_wire;
static uint64_t clk, tx_end;
static unsigned dropped;

/* what went out, what came in */
static uint8_t last[1600];
static unsigned last_n, sent;

static void rx_frame(const uint8_t *d, unsigned n)
{
  unsigned pages = (n + 8u + 255u) >> 8, i, at, next;
  int room;
  if ((cr & 1u) || (rcr & 0x20u) || (tcr & 6u)) { dropped++; return; }
  room = (int)bnry - (int)curr;
  if (room <= 0) room += pstop - pstart;
  if ((unsigned)room <= pages) { isr |= 0x10; dropped++; return; }
  next = curr + pages;
  if (next >= pstop) next -= (unsigned)(pstop - pstart);
  at = (unsigned)curr << 8;
  ram[at] = 1; ram[at + 1] = (uint8_t)next; ram[at + 2] = (uint8_t)(n + 4); ram[at + 3] = (uint8_t)((n + 4) >> 8);
  at += 4;
  for (i = 0; i < n; ++i, ++at) {
    if (at == (unsigned)pstop << 8) at = (unsigned)pstart << 8;
    ram[at] = d[i];
  }
  curr = (uint8_t)next;
  isr |= 1;
}

static void tick(unsigned us)
{
  clk += us;
  if (tx_end && clk >= tx_end && !no_wire) {
    memcpy(last, ram + (unsigned)tpsr * 256u, tbcr);
    last_n = tbcr;
    sent++;
    tx_end = 0;
    cr &= (uint8_t)~4u;
    isr |= 2;
    tsr = 1;
  }
}
static void (*between)(void);
static int step(int write)
{
  tick(1);
  if (++accesses == fail_at) return -1;
  if (write && wrote) back_to_back++;
  wrote = write;
  if (between) between();
  return 0;
}
static uint8_t data_r(void)
{
  uint8_t v = ram[rsar];
  rsar++;
  if (rsar == (unsigned)pstop << 8) rsar = (unsigned)pstart << 8;
  if (rbcr && --rbcr == 0) isr |= 0x40;
  return v;
}
static void data_w(uint8_t v)
{
  if (rsar >= 0x4000u && rsar < hi_a) ram[rsar] = v; else bad_page++;
  rsar++;
  if (rbcr && --rbcr == 0) isr |= 0x40;
}
static int rd_(void *c, uint16_t p, uint8_t *v)
{
  unsigned page = cr >> 6;
  (void)c;
  if (step(0)) return -1;
  p = (uint16_t)(p - 0x8300);
  if (p == 0x10) { if (!slot8) bad_width++; *v = data_r(); return 0; }
  *v = 0;
  if (p == 0) *v = cr;
  else if (page == 0 && p == 4) *v = tsr;
  else if (page == 0 && p == 7) *v = isr;
  else if (page == 1 && p == 7) { *v = curr; if (!locked) bad_isr++; }
  return 0;
}
static int wr_(void *c, uint16_t p, uint8_t v)
{
  unsigned page = cr >> 6;
  (void)c;
  if (step(1)) return -1;
  p = (uint16_t)(p - 0x8300);
  if (p == 0x10) { if (!slot8) bad_width++; data_w(v); return 0; }
  if (p == 0) {
    uint8_t s = (uint8_t)(cr & 3u);
    if (v & 3u) s = (uint8_t)(v & 3u);
    if ((v & 4u) && !(s & 1u)) { cr |= 4; tx_end = clk + tbcr * 8u / 10u + 20u; }
    cr = (uint8_t)((v & 0xF8u) | (cr & 4u) | s);
    if (s & 1u) { cr &= (uint8_t)~4u; tx_end = 0; isr |= 0x80; } else isr &= 0x7F;
    if (((v >> 6) != 0) && !locked) bad_page++;
    return 0;
  }
  if (page == 1) {
    if (p < 7) par[p - 1] = v; else if (p == 7) curr = v; else if (p < 16) mar[p - 8] = v;
    return 0;
  }
  switch (p) {
  case 1: pstart = v; break;
  case 2: pstop = v; break;
  case 3: bnry = v; break;
  case 4: tpsr = v; break;
  case 5: lo_w = v; break;
  case 6: tbcr = lo_w | (unsigned)v << 8; break;
  case 7: isr &= (uint8_t)~(v & 0x7Fu); break;
  case 8: rsar = (rsar & 0xFF00u) | v; break;
  case 9: rsar = (rsar & 0xFFu) | (unsigned)v << 8; break;
  case 10: rbcr = (rbcr & 0xFF00u) | v; break;
  case 11: rbcr = (rbcr & 0xFFu) | (unsigned)v << 8; break;
  case 12: rcr = v; break;
  case 13: tcr = v; break;
  case 14: dcr = v; break;
  case 15: imr = v; break;
  }
  return 0;
}
static int rd16(void *c, uint16_t p, uint16_t *v)
{
  uint8_t a, b;
  (void)c; (void)p;
  if (step(0)) return -1;
  if (slot8 || !(dcr & 1)) bad_width++;
  a = data_r(); b = data_r();
  *v = (uint16_t)(a | (uint16_t)b << 8);
  return 0;
}
static int wr16(void *c, uint16_t p, uint16_t v)
{
  (void)c; (void)p;
  if (step(1)) return -1;
  if (slot8 || !(dcr & 1)) bad_width++;
  data_w((uint8_t)v); data_w((uint8_t)(v >> 8));
  return 0;
}
static isa8888_backend B;
static isa8888_nic N;
static uint64_t now_(void *c) { (void)c; tick(1); return clk; }
static void lk(void *c) { (void)c; CHECK(!locked); locked = 1; }
static void ul(void *c) { (void)c; CHECK(locked); locked = 0; CHECK(!(cr & 0xC0) || N.broken); }

static const uint8_t mac[6] = { 0, 0, 0xB4, 1, 2, 3 };
static uint32_t rnd_s = 1;
static unsigned rnd(void) { rnd_s = rnd_s * 1103515245u + 12345u; return (rnd_s >> 16) & 0x7FFFu; }

static int fresh(int s8)
{
  isa8888_ne2k f;
  memset(&f, 0, sizeof f);
  memcpy(f.mac, mac, 6);
  f.slot8 = slot8 = s8;
  hi_a = s8 ? 0x6000u : 0x8000u;
  memset(&B, 0, sizeof B);
  B.port_read = rd_; B.port_write = wr_; B.port_read16 = rd16; B.port_write16 = wr16; B.now_us = now_;
  cr = 0x23; isr = imr = 0; accesses = 0; wrote = locked = no_wire = 0; tx_end = 0; sent = dropped = 0;
  fail_at = 0; between = NULL;
  memset(&N, 0, sizeof N);
  N.lock = lk; N.unlock = ul;
  return isa8888_nic_open(&N, &B, 0x8300, &f, ISA8888_NIC_BCAST);
}
static void clean(void) { CHECK(!wrote && !back_to_back && !bad_isr && !bad_page && !bad_width && !locked); back_to_back = bad_isr = bad_page = bad_width = 0; }

/* frames numbered in their bytes 14-17; the rest follows from the number */
static unsigned fr_make(uint8_t *b, unsigned k)
{
  unsigned n = 60u + (k * 7919u) % 1455u, i;
  for (i = 0; i < n; ++i) b[i] = (uint8_t)(k * 31u + i * 7u + (i >> 8));
  b[14] = (uint8_t)k; b[15] = (uint8_t)(k >> 8);
  return n;
}
static unsigned in_k, in_every;
static void comes(void)
{
  uint8_t b[1600];
  if (rnd() % in_every) return;
  rx_frame(b, fr_make(b, in_k));
  in_k++;
}

int main(void)
{
  uint8_t b[1600], g[1600];
  unsigned len, i, k;
  int s8;
  for (s8 = 0; s8 < 2; ++s8) {
    CHECK(fresh(s8) == 0);
    clean();
    CHECK(!memcmp(par, mac, 6) && (cr & 0xDF) == 2 && tcr == 0 && rcr == 4 && imr == 0 && pstop == (s8 ? 0x60 : 0x80));
    CHECK(isa8888_nic_rx(&N, &len) == 0);
    CHECK(isa8888_nic_irq(&N, 1) == 0 && imr == ISA8888_NIC_WANTS);
    CHECK(isa8888_nic_raise(&N) == 0 && (imr & isr) == 0x40);
    CHECK(isa8888_nic_irq(&N, 0) == 0 && imr == 0);
    clean();

    /* every length out, the same and padded on the wire */
    for (i = 14; i <= 1514; ++i) {
      for (k = 0; k < i; ++k) b[k] = (uint8_t)(k * 3u + i);
      k = sent;
      CHECK(isa8888_nic_send(&N, b, i) == 0);
      tick(2000);
      CHECK(sent == k + 1 && last_n == (i < 60 ? 60 : i) && !memcmp(last, b, i));
      if (i < 60) CHECK(last[i] == 0 && last[59] == 0);
    }
    /* one after the other without a pause: all go out, in order */
    for (i = 0; i < 300; ++i) {
      len = fr_make(b, i);
      CHECK(isa8888_nic_send(&N, b, len) == 0);
      if (N.tx_slots == 2 && i) CHECK(sent >= i);
    }
    tick(2000);
    CHECK(sent == 1501 + 300 && last_n == len && !memcmp(last, b, len));
    clean();

    /* frames that come in round the ring, read in two pieces */
    for (k = 0; k < 2000; ++k) {
      unsigned n = fr_make(b, k), part = (rnd() % 30u) & ~1u;
      rx_frame(b, n);
      memset(g, 0xEE, sizeof g);
      CHECK(isa8888_nic_rx(&N, &len) == 1 && len == n);
      CHECK(isa8888_nic_rx_read(&N, 0, g, part) == 0 && isa8888_nic_rx_read(&N, part, g + part, n - part) == 0);
      CHECK(!memcmp(b, g, n) && g[n] == 0xEE);
      CHECK(isa8888_nic_rx_done(&N) == 0);
      CHECK(isa8888_nic_rx(&N, &len) == 0);
    }
    clean();
    CHECK(N.resyncs == 0 && N.overruns == 0 && dropped == 0);

    /* they come during everything, more than there is room for, and frames go
       out meanwhile: what is read is right and in order */
    {
      unsigned got = 0, lastk = 0, loops;
      in_k = 1; in_every = 700; between = comes; sent = 0;
      for (loops = 0; loops < 4000; ++loops) {
        int rc = isa8888_nic_rx(&N, &len);
        CHECK(rc >= 0);
        if (rc == 1) {
          CHECK(isa8888_nic_rx_read(&N, 0, g, len) == 0);
          k = g[14] | g[15] << 8;
          CHECK(k > lastk && fr_make(b, k) == len && !memcmp(b, g, len));
          lastk = k;
          got++;
          CHECK(isa8888_nic_rx_done(&N) == 0);
        }
        if (loops % 5u == 0) {
          len = fr_make(b, loops);
          CHECK(isa8888_nic_send(&N, b, len) == 0);
        }
        if (loops == 2000) in_every = 3000;
      }
      printf("  %s slot: %u of %u frames received, %u overruns, %u sent\n", s8 ? "8-bit" : "16-bit", got, in_k - 1, (unsigned)N.overruns, sent);
      CHECK(N.overruns > 3 && got > 500 && got + dropped + 40 > in_k && sent > 600);
      CHECK(N.resyncs == 0);
      between = NULL;
      while (isa8888_nic_rx(&N, &len) == 1) isa8888_nic_rx_done(&N);
      CHECK(tcr == 0 && !(isr & 0x10));
    }
    clean();

    /* a ring with rubbish in it: starts again, and works */
    rx_frame(b, 100);
    ram[((unsigned)N.rx_at << 8) + 1] = 0x99;
    CHECK(isa8888_nic_rx(&N, &len) == 0 && N.resyncs == 1);
    rx_frame(b, 100);
    CHECK(isa8888_nic_rx(&N, &len) == 1 && len == 100 && isa8888_nic_rx_done(&N) == 0);
    /* no cable */
    no_wire = 1;
    CHECK(isa8888_nic_send(&N, b, 100) == 0);
    CHECK(isa8888_nic_send(&N, b, 100) == 1 && N.tx_errors == 1);
    no_wire = 0;
    CHECK(isa8888_nic_send(&N, b, 100) == 0);
    clean();

    /* what it listens to */
    CHECK(isa8888_nic_mode(&N, ISA8888_NIC_ALL) == 0 && rcr == 0x1C && mar[3] == 0xFF);
    CHECK(isa8888_nic_mode(&N, ISA8888_NIC_OFF) == 0 && rcr == 0x20 && mar[3] == 0);
    {
      /* 01-00-5E-00-00-01 is bit 31, 01-00-5E-00-00-05 bit 15 or so: against the bitwise rule in Linux's ether_crc */
      static const uint8_t mc[12] = { 1, 0, 0x5E, 0, 0, 1, 1, 0, 0x5E, 0, 0, 5 };
      unsigned set = 0;
      CHECK(isa8888_nic_mode(&N, ISA8888_NIC_MCAST) == 0 && isa8888_nic_multicast(&N, mc, 2) == 0 && rcr == 0x0C);
      for (i = 0; i < 64; ++i) set += (mar[i >> 3] >> (i & 7)) & 1u;
      CHECK(set == 2);
    }
    CHECK(isa8888_nic_address(&N, (const uint8_t *)"\2\3\4\5\6\7") == 0 && par[5] == 7 && par[0] == 2);
    CHECK(isa8888_nic_close(&N) == 0 && (cr & 1) && imr == 0);
    clean();

    /* an access that fails ends it, wherever it is */
    for (i = 1;; ++i) {
      int rc = fresh(s8);
      CHECK(rc == 0);
      rx_frame(b, 70);
      accesses = 0;
      fail_at = i;
      rc = isa8888_nic_irq(&N, 1);
      if (!rc) rc = isa8888_nic_send(&N, b, 64);
      if (!rc) rc = isa8888_nic_rx(&N, &len) < 0 ? -1 : 0;
      if (!rc) rc = isa8888_nic_rx_read(&N, 0, g, 70);
      if (!rc) rc = isa8888_nic_rx_done(&N);
      if (!rc) rc = isa8888_nic_mode(&N, 6);
      if (!rc) break;
      CHECK(rc == -1 && accesses == i && N.broken);
      (void)isa8888_nic_irq(&N, 0);
      (void)isa8888_nic_send(&N, b, 64);
      CHECK(accesses == i);
      if (fails) break;
    }
    CHECK(i > 100);
    wrote = 0; back_to_back = 0; locked = 0;
  }
  printf("nic: %s\n", fails ? "FAILED" : "all passed");
  return fails != 0;
}
