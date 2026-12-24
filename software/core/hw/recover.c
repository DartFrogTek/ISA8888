/* SPDX-License-Identifier: MIT */
#include "../include/isa8888/recover.h"

#define REC_NONE        0xFFFFFFFFul
#define REC_BRIDGE_CTL  0x3Eu
#define REC_BUS_RESET   0x0040u
#define REC_W1C         0x0400u   /* discard timer status: write 1 clears it */
#define REC_SETTLE_MS   1000u     /* PCIe: 1 s after a reset before a device must answer */

static uint32_t rec_rd(const isa8888_recover_ops *o, uint8_t bus, uint8_t dev, uint8_t fn, uint8_t off)
{
  uint32_t v = REC_NONE;
  if (!o->read32(o->ctx, bus, dev, fn, off, &v))
    v = REC_NONE;
  return v;
}

static void rec_say(const isa8888_recover_ops *o, isa8888_recover_report *r, int step)
{
  r->step = step;
  if (o->say)
    o->say(o->ctx, step, r->rounds);
}

const char *isa8888_recover_step_name(int step)
{
  switch (step) {
  case ISA8888_REC_CHECK: return "check";
  case ISA8888_REC_HOT_RESET: return "PCIe link reset";
  case ISA8888_REC_BRIDGE: return "bridge registers";
  case ISA8888_REC_BUS_RESET: return "PCI and ISA bus reset";
  case ISA8888_REC_CARD: return "IT8888 answer";
  case ISA8888_REC_PARK: return "bridge closed";
  default: return "?";
  }
}

int isa8888_recover_prepare(isa8888_cfg_read32_fn rd, void *ctx, const isa8888_pci_node *root,
                            const isa8888_pci_node *bridge, uint8_t it_bus, uint8_t it_dev, uint8_t it_fn,
                            isa8888_recover_save *s)
{
  unsigned i;
  uint32_t v = 0;
  s->valid = 0;
  s->root_bus = root->bus; s->root_dev = root->dev; s->root_fn = root->fn;
  s->bus = bridge->bus; s->dev = bridge->dev; s->fn = bridge->fn;
  s->it_bus = it_bus; s->it_dev = it_dev; s->it_fn = it_fn;
  s->it_id = REC_NONE;
  for (i = 0; i < 16; ++i)
    s->header[i] = REC_NONE;
  /* the bridge must sit directly on the root port's link, and the IT8888 on
     the bridge's bus: a reset then reaches this card and nothing else */
  if (!rd(ctx, root->bus, root->dev, root->fn, 0x18, &v) || ((v >> 8) & 0xFFu) != bridge->bus || bridge->bus == root->bus)
    return 0;
  for (i = 0; i < 16; ++i)
    if (!rd(ctx, bridge->bus, bridge->dev, bridge->fn, (uint8_t)(i * 4), &s->header[i]))
      return 0;
  if (s->header[0] == REC_NONE || s->header[0] == 0 || ((s->header[3] >> 16) & 0x7Fu) != 1u ||
      ((s->header[6] >> 8) & 0xFFu) != it_bus)
    return 0;
  if (!rd(ctx, it_bus, it_dev, it_fn, 0x00, &s->it_id) || s->it_id == REC_NONE || s->it_id == 0)
    return 0;
  s->valid = 1;
  return 1;
}

/* Secondary bus reset of one bridge: bit 6 on, wait, off, 1 s. */
static int rec_reset(const isa8888_recover_ops *o, uint8_t bus, uint8_t dev, uint8_t fn, unsigned ms)
{
  uint32_t v = rec_rd(o, bus, dev, fn, 0x3C);
  uint16_t bc;
  if (v == REC_NONE)
    return 0;
  bc = (uint16_t)((v >> 16) & ~(uint32_t)(REC_W1C | REC_BUS_RESET));
  o->write(o->ctx, bus, dev, fn, REC_BRIDGE_CTL, 2, (uint32_t)(bc | REC_BUS_RESET));
  o->delay_ms(o->ctx, ms);
  o->write(o->ctx, bus, dev, fn, REC_BRIDGE_CTL, 2, bc);
  o->delay_ms(o->ctx, REC_SETTLE_MS);
  return 1;
}

/* The bridge's registers as they were; the command register last. */
static int rec_restore(const isa8888_recover_ops *o, const isa8888_recover_save *s)
{
  static const uint8_t dwords[5] = { 0x20, 0x24, 0x28, 0x2C, 0x30 };   /* memory windows and upper halves */
  unsigned i;
  uint8_t b = s->bus, d = s->dev, f = s->fn;
  o->write(o->ctx, b, d, f, 0x18, 4, s->header[6]);                      /* bus numbers */
  o->write(o->ctx, b, d, f, 0x0C, 2, s->header[3] & 0xFFFFu);            /* cache line, latency */
  o->write(o->ctx, b, d, f, 0x1C, 2, s->header[7] & 0xFFFFu);            /* I/O window; 1Eh is status */
  for (i = 0; i < 5; ++i)
    o->write(o->ctx, b, d, f, dwords[i], 4, s->header[dwords[i] >> 2]);
  o->write(o->ctx, b, d, f, 0x3C, 1, s->header[15] & 0xFFu);
  o->write(o->ctx, b, d, f, REC_BRIDGE_CTL, 2, (s->header[15] >> 16) & ~(uint32_t)(REC_W1C | REC_BUS_RESET));
  o->write(o->ctx, b, d, f, 0x04, 2, s->header[1] & 0xFFFFu);
  return ((rec_rd(o, b, d, f, 0x18) ^ s->header[6]) & 0x00FFFFFFul) == 0;
}

int isa8888_recover_run(const isa8888_recover_ops *o, const isa8888_recover_save *s, isa8888_recover_report *r)
{
  static const unsigned ms[ISA8888_RECOVER_ROUNDS] = { 100, 1000, 5000 };
  int k, res = ISA8888_RECOVER_NO_BRIDGE;
  uint32_t v;

  r->step = ISA8888_REC_CHECK;
  r->rounds = 0;
  r->bridge_id = r->it_id = REC_NONE;
  rec_say(o, r, ISA8888_REC_CHECK);
  if (!s->valid)
    return ISA8888_RECOVER_UNSUPPORTED;
  v = rec_rd(o, s->root_bus, s->root_dev, s->root_fn, 0x18);
  if (v == REC_NONE || ((v >> 8) & 0xFFu) != s->bus)
    return ISA8888_RECOVER_UNSUPPORTED;

  for (k = 0; k < ISA8888_RECOVER_ROUNDS; ++k) {
    r->rounds = k + 1;
    rec_say(o, r, ISA8888_REC_HOT_RESET);
    if (!rec_reset(o, s->root_bus, s->root_dev, s->root_fn, ms[k]))
      return ISA8888_RECOVER_NO_BRIDGE;
    rec_say(o, r, ISA8888_REC_BRIDGE);
    r->bridge_id = rec_rd(o, s->bus, s->dev, s->fn, 0x00);
    if (r->bridge_id == s->header[0] && (rec_rd(o, s->bus, s->dev, s->fn, 0x18) & 0x00FFFFFFul) != 0) {
      r->step = ISA8888_REC_HOT_RESET;   /* it still has its bus numbers: it was not reset */
      return ISA8888_RECOVER_NOT_RESET;
    }
    if (r->bridge_id != s->header[0] || !rec_restore(o, s)) {
      res = ISA8888_RECOVER_NO_BRIDGE;
      continue;
    }
    rec_say(o, r, ISA8888_REC_BUS_RESET);
    if (!rec_reset(o, s->bus, s->dev, s->fn, ms[k])) {
      res = ISA8888_RECOVER_NO_BRIDGE;
      continue;
    }
    rec_say(o, r, ISA8888_REC_CARD);
    r->it_id = rec_rd(o, s->it_bus, s->it_dev, s->it_fn, 0x00);
    if (r->it_id == s->it_id) {
      if (rec_rd(o, s->it_bus, s->it_dev, s->it_fn, 0x40) == 0 && rec_rd(o, s->it_bus, s->it_dev, s->it_fn, 0x44) == 0)
        return ISA8888_RECOVER_OK;
      res = ISA8888_RECOVER_NOT_RESET;
      continue;
    }
    res = ISA8888_RECOVER_NO_CARD;   /* the bridge is dead again: the next round starts at the root port */
  }
  rec_say(o, r, ISA8888_REC_PARK);
  (void)rec_reset(o, s->root_bus, s->root_dev, s->root_fn, ms[0]);
  return res;
}
