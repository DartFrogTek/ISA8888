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
static void lg(void *c, int l, const char *m) { (void)c; (void)l; strncat(log_text, m, sizeof(log_text) - strlen(log_text) - 2); strcat(log_text, "\n"); }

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

int main(void)
{
  isa8888_bridge *br;
  unsigned a, b, i, w;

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
