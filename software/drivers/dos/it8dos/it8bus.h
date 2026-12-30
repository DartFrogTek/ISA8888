/* SPDX-License-Identifier: MIT */
/*
 * it8bus.h - port access for a resident driver whose card has no DMA (ne8888,
 * cd8888, hd8888): each access timed with interrupts off, by the rules of it8share.h.
 * An upload to the sound card is waited for; a floppy track or a playing Sound
 * Blaster only sets the pace.
 *
 * Include it after it8tsr.h.  The program has a struct `st` with accesses,
 * slow_us, max_us, upload_waits, slow_port and stopped, and BUS_LOOK, a port of
 * the card that a read does not disturb.
 */
#ifndef IT8BUS_H
#define IT8BUS_H

#define BUS_SLOW_US 20000ul           /* one access this slow: stop for good */

static int turn_ok(void) { return sh->turn == IT8SH_NONE || sh->turn == IT8SH_FDC || (sh->turn & IT8SH_LONG); }

/* Until no upload runs.  0 = go on, interrupts are off then.  From an interrupt
   this never waits: the driver looked before, with interrupts off since. */
static int enter(unsigned *fl) {
  u32 t0 = 0;
  for (;;) {
    *fl = irq_off();
    if (sh->stopped)
      stopped = 1;
    if (stopped)
      break;
    if (turn_ok()) {
      it8sh_pace();
      return 0;
    }
    if (!t0) {
      t0 = (now32() - 1u) | 1u;    /* never ahead of the clock: then the wait would end at once */
      st.upload_waits++;
    } else if (now32() - t0 > IT8SH_WAIT_US) {
      stopped = st.stopped = 1;       /* that upload never ends */
      break;
    }
    irq_back(*fl);
    _enable();
  }
  irq_back(*fl);
  return -1;
}

/* Counts, not microseconds: a packet is a thousand of these. */
static u32 max_tsc;
static void timed(u32 t0, u16 port, u8 last) {
  u32 t = tsc_low(), us;
  sh->last_tsc = t;
  sh->last = last;
#ifdef BUS_LOST                       /* a simulated card: time that is not its own */
  BUS_LOST(t);
#endif
  if (t - t0 <= max_tsc)
    return;
  max_tsc = t - t0;
  st.max_us = us = (u32)(((uint64_t)max_tsc * tsc_mult) >> 32);
  if (us >= BUS_SLOW_US && !stopped) {
    stopped = 1;
    st.stopped = 1;
    st.slow_us = us;
    st.slow_port = port;
    sh->stopped = 1;
  }
}

static int leave(u32 t0, u16 port, u8 wr, unsigned fl) {
  timed(t0, port, wr);
  if (wr && (sh->turn & IT8SH_LONG) && !stopped) {
    u16 look = BUS_LOOK;
    t0 = tsc_low();                   /* a Sound Blaster plays: a read behind each write */
    (void)hw_in8(look);
    timed(t0, look, 0);
  }
  st.accesses++;
  irq_back(fl);
  return stopped ? -1 : 0;
}

static int p_r8(void *c, uint16_t port, uint8_t *v) {
  unsigned fl;
  u32 t;
  (void)c;
  if (enter(&fl))
    return -1;
  t = tsc_low();
  *v = hw_in8(port);
  return leave(t, port, 0, fl);
}
static int p_w8(void *c, uint16_t port, uint8_t v) {
  unsigned fl;
  u32 t;
  (void)c;
  if (enter(&fl))
    return -1;
  t = tsc_low();
  hw_out8(port, v);
  return leave(t, port, IT8SH_LAST_WR, fl);
}
#ifndef BUS_BYTES                      /* an 8-bit card */
static int p_r16(void *c, uint16_t port, uint16_t *v) {
  unsigned fl;
  u32 t;
  (void)c;
  if (enter(&fl))
    return -1;
  t = tsc_low();
  *v = hw_in16(port);
  return leave(t, port, 0, fl);
}
static int p_w16(void *c, uint16_t port, uint16_t v) {
  unsigned fl;
  u32 t;
  (void)c;
  if (enter(&fl))
    return -1;
  t = tsc_low();
  hw_out16(port, v);
  return leave(t, port, IT8SH_LAST_WR, fl);
}
#endif
#ifndef BUS_OWN_NOW
static uint64_t p_now(void *c) { (void)c; return now32(); }
#endif
#endif
