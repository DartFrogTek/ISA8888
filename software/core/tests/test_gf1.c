/* SPDX-License-Identifier: MIT */
/* Host tests for cards/isa8888_gf1.c: the port sequences on a recording
   backend, and the DDMA upload's paths (TC, no TC, slow read, arm and kick
   failures, a watchdog that finished first). */
#include <stdio.h>
#include <string.h>
#include "../cards/isa8888_gf1.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static char lg[8192];
static size_t lp;
static uint64_t clk;
static int arm_rc, fail_write_at, nwrites, tc_at, slow_at, polls, fin_gone;
static void say(const char *s) { size_t n = strlen(s); if (lp + n < sizeof lg) { memcpy(lg + lp, s, n + 1); lp += n; } }
static int m_w(void *c, uint16_t p, uint8_t v) {
  char b[24]; (void)c; snprintf(b, sizeof(b), "W%04X=%02X ", p, v); say(b);
  return ++nwrites == fail_write_at ? 3 : 0;
}
static int m_r(void *c, uint16_t p, uint8_t *v) {
  char b[24]; (void)c;
  *v = 0x11;
  if (p == 0x8345) {
    ++polls;
    *v = polls == tc_at ? 0x41 : 0x01;
    if (polls == slow_at) clk += 30000;
  }
  snprintf(b, sizeof(b), "R%04X ", p); say(b);
  return 0;
}
static int m_arm(void *c, unsigned ch, uint32_t n, uint64_t dl) {
  char b[48]; (void)c; snprintf(b, sizeof(b), "ARM%u/%lu/%lu ", ch, (unsigned long)n, (unsigned long)dl); say(b);
  return arm_rc;
}
static int m_fin(void *c, int *gone) { (void)c; *gone = fin_gone; say("FIN "); return 0; }
static uint64_t m_now(void *c) { (void)c; return clk += 10; }
static void m_sleep(void *c, uint32_t ms) { char b[16]; (void)c; snprintf(b, sizeof(b), "S%lu ", (unsigned long)ms); say(b); clk += ms * 1000u; }

static isa8888_backend be;
static void reset(void) {
  lp = 0; lg[0] = 0; clk = 0; arm_rc = 0; fail_write_at = 0; nwrites = 0; tc_at = 0; slow_at = 0;
  polls = 0; fin_gone = 0;
  memset(&be, 0, sizeof be);
  be.port_write = m_w; be.port_read = m_r; be.ddma_arm_start = m_arm; be.ddma_finish = m_fin;
  be.now_us = m_now; be.sleep_ms = m_sleep;
}

static void test_regs(void) {
  uint8_t v = 0;
  uint16_t w = 0;
  reset();
  CHECK(isa8888_gf1_write16(&be, 0x8240, 0x01, 0x1234) == 0);
  CHECK(!strcmp(lg, "W8343=01 W8344=34 W8345=12 "));
  reset();
  CHECK(isa8888_gf1_dram_addr(&be, 0x8240, 0x2ABCDu) == 0); /* A23:16 in 44h's high byte */
  CHECK(!strcmp(lg, "W8343=43 W8344=CD W8345=AB W8343=44 W8344=00 W8345=02 "));
  reset();
  CHECK(isa8888_gf1_peek(&be, 0x8240, 0x10, &v) == 0 && v == 0x11);
  CHECK(!strcmp(lg, "W8343=43 W8344=10 W8345=00 W8343=44 W8344=00 W8345=00 R8347 "));
  reset();
  CHECK(isa8888_gf1_read16(&be, 0x8240, 0x8A, &w) == 0 && w == 0x0111);
  CHECK(!strcmp(lg, "W8343=8A R8344 R8345 "));
  reset();
  CHECK(isa8888_gf1_voice_stop(&be, 0x8240, 5) == 0);
  CHECK(!strcmp(lg, "W8342=05 W8343=00 W8345=03 W8343=0D W8345=03 "));
  reset();
  CHECK(isa8888_pgus_write8(&be, 0x81D0, 0x04, 0x7F) == 0);
  CHECK(!strcmp(lg, "W81D0=CC W81D0=04 W81D2=7F "));
  reset();
  fail_write_at = 2; /* a failed write stops the sequence and returns its code */
  CHECK(isa8888_gf1_poke(&be, 0x8240, 0, 0x55) == 3);
  CHECK(!strcmp(lg, "W8343=43 W8344=00 "));
  CHECK(isa8888_gf1_voice_addr(isa8888_gf1_voice_addr_hi(0xFEDCBu), isa8888_gf1_voice_addr_lo(0xFEDCBu)) == 0xFEDCBu);
  CHECK(isa8888_gf1_voice_addr_hi(0x80u) == 1 && isa8888_gf1_voice_addr_lo(0x7Fu) == 0xFE00u);
}

static int wd_at, wd_rc, wd_calls;
static int wd(void *c) { (void)c; return ++wd_calls == wd_at ? wd_rc : 0; }

static void test_upload(void) {
  isa8888_gf1_upload r;
  /* TC on the second poll: 8192 bytes at 120000/s = 68 ms before the first read */
  reset();
  tc_at = 2;
  CHECK(isa8888_gf1_ddma_upload(&be, 0x8240, 1, 0x100, 8192, 0x01, 120000, 3000, NULL, NULL, &r) == 0);
  CHECK(r.tc && !r.slow && !r.gone && r.polls == 2 && r.first_ms == 68 && r.ctrl == 0x41);
  CHECK(!strcmp(lg, "ARM1/8192/4069010 W8343=42 W8344=10 W8345=00 W8343=41 W8345=01 S68 R8345 S1 R8345 FIN "));
  /* no TC: finish, then 41h = 00 to drop DREQ */
  reset();
  CHECK(isa8888_gf1_ddma_upload(&be, 0x8240, 1, 0x100, 16, 0x01, 120000, 2, NULL, NULL, &r) == 0);
  CHECK(!r.tc && !r.slow && r.first_ms == 1);
  CHECK(strstr(lg, "FIN W8345=00 ") != NULL && lg[lp - 1] == ' ' && !strcmp(lg + lp - 13, "FIN W8345=00 "));
  /* no TC and the IT8888 gone after the finish: no more card access */
  reset();
  fin_gone = 1;
  CHECK(isa8888_gf1_ddma_upload(&be, 0x8240, 1, 0x100, 16, 0x01, 120000, 2, NULL, NULL, &r) == 0);
  CHECK(r.gone && !strcmp(lg + lp - 4, "FIN "));
  /* a slow 41h read stops the polling */
  reset();
  slow_at = 1; tc_at = 1;
  CHECK(isa8888_gf1_ddma_upload(&be, 0x8240, 1, 0x100, 16, 0x01, 120000, 3000, NULL, NULL, &r) == 0);
  CHECK(r.slow && !r.tc && r.polls == 1 && !strcmp(lg + lp - 13, "FIN W8345=00 "));
  /* arm refused: nothing on the card */
  reset();
  arm_rc = 1;
  CHECK(isa8888_gf1_ddma_upload(&be, 0x8240, 1, 0x100, 16, 0x01, 120000, 3000, NULL, NULL, &r) == 1);
  CHECK(strstr(lg, "W") == NULL);
  /* kick write fails: the channel is finished */
  reset();
  fail_write_at = 3;
  CHECK(isa8888_gf1_ddma_upload(&be, 0x8240, 1, 0x100, 16, 0x01, 120000, 3000, NULL, NULL, &r) == 2);
  CHECK(!strcmp(lg + lp - 4, "FIN ") && strstr(lg, "R8") == NULL);
  /* the watchdog finished it first: no finish of our own; card gone = no stop write */
  reset();
  wd_calls = 0; wd_at = 2; wd_rc = 2;
  CHECK(isa8888_gf1_ddma_upload(&be, 0x8240, 1, 0x100, 16, 0x01, 120000, 3000, wd, NULL, &r) == 0);
  CHECK(r.finished_elsewhere && r.gone && !r.tc && strstr(lg, "FIN") == NULL && !strcmp(lg + lp - 6, "R8345 "));
  reset();
  wd_calls = 0; wd_at = 1; wd_rc = 1;
  CHECK(isa8888_gf1_ddma_upload(&be, 0x8240, 1, 0x100, 16, 0x01, 120000, 3000, wd, NULL, &r) == 0);
  CHECK(r.finished_elsewhere && !r.gone && strstr(lg, "FIN") == NULL && !strcmp(lg + lp - 9, "W8345=00 "));
}

/* a card with its memory, one without it, and another card on its ports 34xh */
static uint8_t ck_sel, ck_reg[256], ck_mem[1024];
static int ck_kind, ck_left;
static unsigned ck_lo;
static int ck_w(void *c, uint16_t p, uint8_t v) {
  (void)c;
  if (ck_left >= 0 && ck_left-- == 0) return 1;
  CHECK(!(p == 0x8345 && ck_sel == ISA8888_GF1_REG_DMA_CTRL && v));   /* no DMA from here */
  if (p == 0x8343) ck_sel = v;
  if (p == 0x8344 && ck_sel == 0x43) ck_lo = (ck_lo & 0xFF00u) | v;
  if (p == 0x8345 && ck_sel == 0x43) ck_lo = (ck_lo & 0xFFu) | (unsigned)v << 8;
  if (p == 0x8345) ck_reg[ck_sel] = v;
  if (p == 0x8347) ck_mem[ck_lo % sizeof ck_mem] = v;
  return 0;
}
static int ck_r(void *c, uint16_t p, uint8_t *v) {
  (void)c;
  if (ck_left >= 0 && ck_left-- == 0) return 1;
  *v = ck_kind == 2 ? 0xFF : p == 0x8345 ? ck_reg[ck_sel] : p == 0x8347 && !ck_kind ? ck_mem[ck_lo % sizeof ck_mem] : 0xFF;
  return 0;
}
static void test_check(void) {
  uint8_t s[4];
  int n;
  memset(&be, 0, sizeof be);
  be.port_write = ck_w; be.port_read = ck_r;
  for (ck_kind = 0; ck_kind < 3; ++ck_kind) {
    memset(ck_reg, 0, sizeof ck_reg); ck_reg[ISA8888_GF1_REG_DMA_CTRL] = 0x40; ck_left = -1;
    CHECK(isa8888_gf1_check(&be, 0x8240, s) == ck_kind);
    CHECK(s[0] == (ck_kind == 2 ? 0xFF : 1) && s[1] == (ck_kind == 2 ? 0xFF : 0));
    CHECK(ck_kind ? s[2] == 0xFF && s[3] == 0xFF : s[2] == 0x55 && s[3] == 0xAA);
  }
  ck_kind = 0;
  for (n = 0; ; ++n) {                 /* a slow access anywhere ends it */
    int k;
    ck_left = n; k = isa8888_gf1_check(&be, 0x8240, s);
    if (k == 0) break;
    CHECK(k == -1);
  }
  CHECK(n == 36);
}

int main(void)
{
  test_regs();
  test_check();
  test_upload();
  printf(fails ? "gf1: %d FAILED\n" : "gf1: all passed\n", fails);
  return fails ? 1 : 0;
}
