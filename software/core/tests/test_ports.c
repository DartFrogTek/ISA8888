/* SPDX-License-Identifier: MIT */
/* The bridge with a card = generic on a PicoGUS's other parts: the joystick's timing in the
   guest's own time, and no note left on at exit. */
#include <stdio.h>
#include <string.h>
#include "../cards/isa8888_bridge.h"
#include "pgus_card.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static pgus_card card;
static uint64_t host_us, guest_t;
static unsigned reads, writes, last_w, pause_at;
static uint16_t isa_port(uint16_t hp) { return (uint16_t)(hp >= 0x8400 ? hp - 0x8400 : hp - 0x8000); }
static int rd(void *c, uint16_t p, uint8_t *v)
{
  (void)c;
  host_us += 3; ++reads; last_w = 0;
  if (pause_at && !--pause_at) host_us += 300;      /* Windows paused the program */
  *v = 0xFF;
  pc_rd(&card, isa_port(p), v, host_us);
  return 0;
}
static int wr(void *c, uint16_t p, uint8_t v) { (void)c; host_us += 3; ++writes; last_w = 1; pc_wr(&card, isa_port(p), v, host_us); return 0; }
static uint64_t now(void *c) { (void)c; return host_us; }
static void nap(void *c, uint32_t ms) { (void)c; host_us += 1000u * ms; }
static uint64_t guest(void *c) { (void)c; return guest_t; }
static unsigned ups, downs, up_irq; static int line;
static void raise_(void *c, unsigned i) { (void)c; ++ups; up_irq = i; CHECK(!line); line = 1; }
static void lower_(void *c, unsigned i) { (void)c; (void)i; ++downs; CHECK(line); line = 0; }
static int midi_irq = -1;
static char log_text[2000];
static void lg(void *c, int l, const char *m) { (void)c; (void)l; { const size_t n = strlen(log_text); snprintf(log_text + n, sizeof(log_text) - n, "%s\n", m); } }

static isa8888_bridge *fresh(int kind, const char *ports, unsigned has)
{
  isa8888_config cfg;
  isa8888_backend be;
  isa8888_host h;
  memset(&card, 0, sizeof card);
  card.has = has; card.mpu = 0x330; card.tandy = 0x2C0; card.cms = 0x220; card.opl = 0x388; card.joy = card.pad = 1;
  memset(&be, 0, sizeof be);
  be.port_read = rd; be.port_write = wr; be.now_us = now; be.sleep_ms = nap;
  memset(&h, 0, sizeof h);
  h.guest_us = guest; h.log = lg; h.raise_irq = raise_; h.lower_irq = lower_;
  isa8888_config_defaults(&cfg, kind);
  cfg.irq = cfg.dma = -1; cfg.midi_irq = midi_irq; ups = downs = 0; line = 0;
  CHECK(isa8888_config_parse_ports(&cfg, ports, 0x8000) == 0);
  reads = writes = 0; log_text[0] = 0; host_us += 5000000;
  return isa8888_create(&cfg, &be, &h);
}
/* a game's loop: how long, in its own time, until all four bits are 0 */
static unsigned game_axis(isa8888_bridge *br, unsigned rest)
{
  uint64_t t0;
  unsigned n = 0;
  isa8888_io_write(br, 0x201, 0);
  t0 = guest_t;
  while ((isa8888_io_read(br, 0x201) & 15) && guest_t - t0 < 5000) { guest_t += 2; if (rest && ++n == rest) host_us += 900; }
  return (unsigned)(guest_t - t0);
}

/* 16-bit and 32-bit writes to a card that takes them at any of its ports (PicoGFX) */
static struct { uint16_t port; uint32_t val; unsigned width; } wide_log[16];
static unsigned wide_n;
static int w8(void *c, uint16_t p, uint8_t v) { (void)c; wide_log[wide_n].port = p; wide_log[wide_n].val = v; wide_log[wide_n++].width = 1; return 0; }
static int w16(void *c, uint16_t p, uint16_t v) { (void)c; wide_log[wide_n].port = p; wide_log[wide_n].val = v; wide_log[wide_n++].width = 2; return 0; }
static int w32(void *c, uint16_t p, uint32_t v) { (void)c; wide_log[wide_n].port = p; wide_log[wide_n].val = v; wide_log[wide_n++].width = 4; return 0; }
static unsigned batch_n;
static int batch_rc;
static int wb(void *c, const isa8888_port_op *o, unsigned n)
{
  unsigned i;
  (void)c;
  ++batch_n;
  for (i = 0; i < n && wide_n < 16; ++i) { wide_log[wide_n].port = o[i].port; wide_log[wide_n].val = o[i].value; wide_log[wide_n++].width = o[i].width; }
  return batch_rc;
}
static void test_batch(void)
{
  static isa8888_port_op o[ISA8888_POST_MAX + 1];
  isa8888_config cfg;
  isa8888_backend be;
  isa8888_host h;
  isa8888_bridge *br;
  unsigned i, pass;
  for (pass = 0; pass < 2; ++pass) {
    memset(&be, 0, sizeof be);
    be.port_read = rd; be.port_write = w8; be.now_us = now; be.sleep_ms = nap;
    be.port_write16 = w16; be.port_write32 = w32;
    if (!pass) be.port_batch = wb;
    memset(&h, 0, sizeof h);
    h.log = lg;
    isa8888_config_defaults(&cfg, ISA8888_CARD_GENERIC);
    cfg.irq = cfg.dma = -1;
    CHECK(isa8888_config_parse_ports(&cfg, "2a0-2ab:86a0,2ac-2af:85ac,2b0-2b5:86b2", 0x8000) == 0);
    br = isa8888_create(&cfg, &be, &h);
    CHECK(br != NULL);
    memset(o, 0, sizeof o);
    for (i = 0; i <= ISA8888_POST_MAX; ++i) { o[i].port = 0x2A8; o[i].width = 4; o[i].value = i; }
    o[1].port = 0x2AE; o[1].width = 2;
    wide_n = batch_n = 0; batch_rc = 0;
    CHECK(isa8888_port_write_batch(br, o, 3) == !pass && batch_n == (pass ? 0u : 1u) && wide_n == (pass ? 0u : 3u));
    if (!pass) {
      CHECK(wide_log[0].port == 0x86A8 && wide_log[0].width == 4 && wide_log[1].port == 0x85AE && wide_log[1].width == 2);
      CHECK(wide_log[2].val == 2 && o[0].port == 0x2A8);
      CHECK(isa8888_port_write_batch(br, o, ISA8888_POST_MAX) && batch_n == 2);
      batch_rc = -1; /* it may have sent some of them: not to be sent again */
      CHECK(isa8888_port_write_batch(br, o, 3) && batch_n == 3);
      batch_rc = 0;
    }
    batch_n = 0;
    CHECK(!isa8888_port_write_batch(br, o, 0) && !isa8888_port_write_batch(br, o, ISA8888_POST_MAX + 1));
    o[2].port = 0x2B0;
    CHECK(!isa8888_port_write_batch(br, o, 3));     /* not a multiple of 4 on the bus: nothing is sent */
    o[2].port = 0x2C0;
    CHECK(!isa8888_port_write_batch(br, o, 3));
    o[2].port = 0x2A8; o[2].width = 1;
    CHECK(!isa8888_port_write_batch(br, o, 3) && batch_n == 0);
    isa8888_destroy(br);
  }
}
static void test_wide(void)
{
  isa8888_config cfg;
  isa8888_backend be;
  isa8888_host h;
  isa8888_bridge *br;
  unsigned pass;
  for (pass = 0; pass < 2; ++pass) {
    memset(&be, 0, sizeof be);
    be.port_read = rd; be.port_write = w8; be.now_us = now; be.sleep_ms = nap;
    be.port_write16 = w16;
    if (!pass) be.port_write32 = w32;
    memset(&h, 0, sizeof h);
    h.log = lg;
    isa8888_config_defaults(&cfg, ISA8888_CARD_GENERIC);
    cfg.irq = cfg.dma = -1;
    CHECK(isa8888_config_parse_ports(&cfg, "2a0-2ab:86a0,2ac-2af:85ac,2b0-2b5:86b2", 0x8000) == 0);
    br = isa8888_create(&cfg, &be, &h);
    CHECK(br != NULL);
    wide_n = 0;
    CHECK(isa8888_port_write32(br, 0x2A8, 0x44332211ul) == !pass && wide_n == (pass ? 0u : 1u));
    if (!pass) CHECK(wide_log[0].port == 0x86A8 && wide_log[0].val == 0x44332211ul && wide_log[0].width == 4);
    wide_n = 0;
    CHECK(!isa8888_port_write32(br, 0x2AA, 1));       /* not a multiple of 4, and across two ranges */
    CHECK(!isa8888_port_write32(br, 0x2B0, 1));       /* nor on the bus */
    CHECK(!isa8888_port_write32(br, 0x2B4, 1));       /* past the end */
    CHECK(!isa8888_port_write32(br, 0x2C0, 1));
    CHECK(wide_n == 0);
    CHECK(isa8888_port_write16(br, 0x2AA, 0x2211) && wide_n == 1 && wide_log[0].port == 0x86AA && wide_log[0].width == 2);
    isa8888_destroy(br);
  }
}

int main(void)
{
  isa8888_bridge *br;
  unsigned a, b, i, w;

  test_wide();
  test_batch();

  /* joystick: the same count whether or not the emulator rests in the middle, next to a GUS too */
  for (i = 0; i < 2; ++i) {
    br = fresh(i ? ISA8888_CARD_GUS : ISA8888_CARD_GENERIC, i ? "240-24f,340-347,201" : "201", 0x02);
    CHECK(br != NULL);
    a = game_axis(br, 0); host_us += 20000;
    b = game_axis(br, 40); host_us += 20000;
    CHECK(a > 545 && a < 580 && b > 545 && b < 580);
    pause_at = 60;
    w = game_axis(br, 0); pause_at = 0;             /* not 300 us more */
    CHECK(w > 545 && w < 580);
    CHECK((isa8888_io_read(br, 0x201) & 0xF0) == 0xD0);
    w = writes;
    game_axis(br, 0);                               /* at once again: from the last one */
    CHECK(writes == w);
    host_us += 20000;
    game_axis(br, 0);
    CHECK(writes == w + 1);
    /* none plugged in: the bits stay on, and it costs a wait only twice a second */
    card.pad = 0; host_us += 20000;
    w = writes;
    for (b = 0; b < 40; ++b) { CHECK(game_axis(br, 0) >= 5000); host_us += 10000; }
    CHECK(writes <= w + 3);
    isa8888_destroy(br);
    CHECK(strstr(log_text, "joystick: measured") != NULL);
  }

  /* a tune cut off: every part silent, the last access a read */
  br = fresh(ISA8888_CARD_GENERIC, "c0-c7:86c0,2c0-2c7:86c0,220-22f,388-38b:8788,330-331", 0x1D);
  CHECK(br != NULL);
  isa8888_io_write(br, 0xC0, 0x80); isa8888_io_write(br, 0xC0, 0x10); isa8888_io_write(br, 0xC0, 0x90);
  CHECK(card.psg_n == 3 && card.psg[2] == 0x90);
  isa8888_io_write(br, 0x221, 0x1C); isa8888_io_write(br, 0x220, 1);
  isa8888_io_write(br, 0x223, 0x1C); isa8888_io_write(br, 0x222, 1);
  isa8888_io_write(br, 0x388, 0xB3); isa8888_io_write(br, 0x389, 0x2A);
  isa8888_io_write(br, 0x388, 0xBD); isa8888_io_write(br, 0x389, 0xE8);
  isa8888_io_write(br, 0x331, 0x3F); isa8888_io_read(br, 0x330);
  isa8888_io_write(br, 0x330, 0x90); isa8888_io_write(br, 0x330, 60); isa8888_io_write(br, 0x330, 100);
  CHECK(card.midi_n == 3);
  isa8888_destroy(br);
  CHECK(card.psg_n == 7 && card.psg[3] == 0x9F && card.psg[4] == 0xBF && card.psg[5] == 0xDF && card.psg[6] == 0xFF);
  CHECK(card.saa[0][0x1C] == 0 && card.saa[1][0x1C] == 0);
  CHECK(card.opl_r[0xB3] == 0x0A && card.opl_r[0xBD] == 0xE0);
  CHECK(card.midi_n == 3 + 16 * 5 && card.midi[3] == 0xB0 && card.midi[6] == 0x7B);
  CHECK(!last_w);
  CHECK(strstr(log_text, "MIDI Tandy CMS AdLib") != NULL);

  /* nothing played: nothing written */
  br = fresh(ISA8888_CARD_GENERIC, "2c0-2c7:86c0,220-22f,330-331", 0x1D);
  isa8888_destroy(br);
  CHECK(writes == 0 && reads == 0);
  /* a MIDI port that stopped taking bytes does not hold the exit up */
  br = fresh(ISA8888_CARD_GUS, "240-24f,340-347,330-331", 0x01);
  isa8888_io_write(br, 0x331, 0x3F); isa8888_io_write(br, 0x330, 0x90);
  card.mpu_busy = ~0ull;
  { uint64_t t = host_us; isa8888_destroy(br); CHECK(host_us - t < 100000); }

  /* the interrupt of the MIDI port's intelligent mode */
  for (i = 0; i < 2; ++i) {
    midi_irq = 9;
    br = fresh(i ? ISA8888_CARD_GUS : ISA8888_CARD_GENERIC, i ? "240-24f,340-347,330-331" : "330-331", 0x01);
    isa8888_io_write(br, 0x331, 0xFF);                        /* the answer to a reset */
    CHECK(line && ups == 1 && up_irq == 9 && isa8888_io_read(br, 0x330) == 0xFE && !line);
    isa8888_io_write(br, 0x331, 0xAC);                        /* a two-byte answer: one interrupt */
    CHECK(line && ups == 2 && isa8888_io_read(br, 0x330) == 0xFE && line && ups == 2);
    CHECK(isa8888_io_read(br, 0x330) == 0x15 && !line);
    isa8888_io_write(br, 0x331, 0x0A); isa8888_io_read(br, 0x330);   /* play */
    CHECK(!line && ups == 3);
    pc_q(&card, 0xF0); host_us += 1000000; isa8888_tick(br);  /* a track wants its event, long after */
    CHECK(line && ups == 4);
    isa8888_tick(br); CHECK(ups == 4);
    pc_q(&card, 0xF1);                                         /* the next one is there with the read */
    CHECK(isa8888_io_read(br, 0x330) == 0xF0 && line && ups == 5 && downs == 4);
    CHECK(isa8888_io_read(br, 0x330) == 0xF1 && !line);
    isa8888_io_write(br, 0x330, 0);
    CHECK(isa8888_midi_poll(br) == 1); pc_q(&card, 0xF2);
    CHECK(isa8888_midi_poll(br) == 0 && line && ups == 6);
    isa8888_io_read(br, 0x330);
    isa8888_io_write(br, 0x331, 0x05); isa8888_io_read(br, 0x330);   /* stop: the bridge goes to sleep */
    CHECK(isa8888_midi_poll(br) == 0);
    host_us += 200000; w = reads; isa8888_tick(br); CHECK(reads == w || i);
    /* UART mode: one for the answer, then none, and no extra access */
    isa8888_io_write(br, 0x331, 0x3F); CHECK(line); isa8888_io_read(br, 0x330); CHECK(!line);
    w = reads; a = ups;
    isa8888_io_write(br, 0x330, 0x90); isa8888_io_write(br, 0x330, 60); isa8888_io_write(br, 0x330, 100);
    CHECK(reads == w && ups == a && card.midi_n == 3);
    isa8888_io_write(br, 0x331, 0xFF);                        /* out of UART mode: no answer */
    host_us += 40000; isa8888_tick(br); CHECK(!line && ups == a);
    /* closed in the middle of a tune in this mode: the notes off go out in UART mode */
    isa8888_io_write(br, 0x331, 0x0A); isa8888_io_read(br, 0x330); isa8888_io_write(br, 0x330, 0);
    a = (unsigned)card.midi_n;
    isa8888_destroy(br);
    CHECK((unsigned)card.midi_n == a + 80 && !card.uart && strstr(log_text, "MIDI port:") != NULL);
    midi_irq = -1;                                             /* off: no look, no interrupt */
    br = fresh(ISA8888_CARD_GENERIC, "330-331", 0x01);
    isa8888_io_write(br, 0x331, 0xFF); isa8888_tick(br); CHECK(!reads && !ups);
    isa8888_destroy(br);
  }

  if (fails) printf("test_ports: %d FAILED\n", fails);
  else puts("test_ports: PASS");
  return fails != 0;
}
