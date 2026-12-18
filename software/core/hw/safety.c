/* SPDX-License-Identifier: MIT */
/*
 * IT8888 hang-rule decisions: see include/isa8888/safety.h.
 *
 * Moved from it8888vdma (driver/it8888_io.c, Part E).  No I/O, no clock, no
 * malloc, no 64-bit math: builds as 16-bit DOS code too.
 */
#include "../include/isa8888/safety.h"

int isa8888_is_card_port(uint16_t port)
{
  return !ISA8888_IS_DDMA_REG(port);
}

void isa8888_rule6_reset(isa8888_rule6 *r)
{
  r->pending = 0;
  r->last_write_port = 0;
}

int isa8888_rule6_note(isa8888_rule6 *r, uint16_t port, int write)
{
  if (!isa8888_is_card_port(port))
    return 0;
  if (write) {
    r->pending = 1;
    r->last_write_port = port;
    return 0;
  }
  if (r->pending) {
    r->pending = 0;
    return 1;
  }
  return 0;
}

unsigned isa8888_rule6_check(isa8888_rule6 *r, uint32_t mode, int gap_running)
{
  unsigned res;
  if (mode == ISA8888_RULE6_OFF)
    return 0;
  if (r->pending)
    res = ISA8888_RULE6_NO_READ;
  else if (gap_running)
    res = ISA8888_RULE6_SHORT_GAP;
  else
    return 0;
  if (mode == ISA8888_RULE6_REFUSE)
    return res | ISA8888_RULE6_REFUSED;
  /* COUNT: counted once per missing guard, not again for every later call. */
  r->pending = 0;
  return res | ISA8888_RULE6_STOP_GAP;
}

unsigned isa8888_slow_access(uint32_t us, uint32_t slow_us, uint32_t mode,
                             int latched)
{
  if (us < slow_us)
    return 0;
  if (mode == ISA8888_SLOW_LATCH && !latched)
    return ISA8888_SLOW_SEEN | ISA8888_SLOW_LATCH_NOW;
  return ISA8888_SLOW_SEEN;
}

int isa8888_slow_gate(uint32_t us, uint32_t slow_us, uint32_t mode)
{
  if (us < slow_us)
    return ISA8888_GATE_GO;
  return mode == ISA8888_SLOW_LATCH ? ISA8888_GATE_STOP_SLOW : ISA8888_GATE_GO_SLOW;
}

int isa8888_safety_check_set(uint32_t flags, uint32_t rule6_mode,
                             uint32_t rule6_gap_us, uint32_t slow_mode,
                             uint32_t slow_us, int have_rule6, int have_slow)
{
  if (flags & ~(uint32_t)ISA8888_SAFETY_SET_ALL)
    return ISA8888_SAFETY_INVALID;
  if (!have_rule6 && (flags & (ISA8888_SAFETY_SET_RULE6_MODE | ISA8888_SAFETY_SET_RULE6_GAP)))
    return ISA8888_SAFETY_NOT_SUPPORTED;
  if (!have_slow && (flags & (ISA8888_SAFETY_SET_SLOW_MODE | ISA8888_SAFETY_SET_SLOW_US |
                              ISA8888_SAFETY_CLEAR_LATCH)))
    return ISA8888_SAFETY_NOT_SUPPORTED;
  if (((flags & ISA8888_SAFETY_SET_RULE6_MODE) && rule6_mode > ISA8888_RULE6_REFUSE) ||
      ((flags & ISA8888_SAFETY_SET_RULE6_GAP) && rule6_gap_us > ISA8888_RULE6_GAP_US_MAX) ||
      ((flags & ISA8888_SAFETY_SET_SLOW_MODE) && slow_mode > ISA8888_SLOW_LATCH) ||
      ((flags & ISA8888_SAFETY_SET_SLOW_US) &&
       (slow_us < ISA8888_SLOW_US_MIN || slow_us > ISA8888_SLOW_US_MAX)))
    return ISA8888_SAFETY_INVALID;
  return ISA8888_SAFETY_OK;
}
