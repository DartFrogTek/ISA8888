/* SPDX-License-Identifier: MIT */
/*
 * The interrupt number of a slot: see include/isa8888/irq_route.h.
 */
#include "../include/isa8888/irq_route.h"

#define ARG_INTEGER 0u
#define ARG_PACKAGE 3u

unsigned isa8888_pin_above(unsigned pin, unsigned device) { return (pin + device) & 3u; }

static uint32_t rt16(const uint8_t *p) { return p[0] | ((uint32_t)p[1] << 8); }
static uint32_t rt32(const uint8_t *p) { return rt16(p) | (rt16(p + 2) << 16); }

/* One argument: Type, DataLength (16 bits each), then the data, at least four
   bytes.  Its whole size, or 0 when it does not fit in `left`. */
static uint32_t rt_arg(const uint8_t *p, uint32_t left, uint32_t *type, uint32_t *len)
{
  uint32_t n;
  if (left < 8u)
    return 0;
  *type = rt16(p);
  *len = rt16(p + 2);
  n = 4u + (*len < 4u ? 4u : *len);
  return n <= left ? n : 0;
}

int isa8888_prt_find(const uint8_t *args, uint32_t bytes, uint32_t count,
                     unsigned device, unsigned pin, uint32_t *gsi)
{
  uint32_t at = 0, i;
  for (i = 0; i < count; ++i) {
    uint32_t type, len, size, v[4], in = 0;
    unsigned k;
    int link = 0;
    size = rt_arg(args + at, bytes - at, &type, &len);
    if (!size || type != ARG_PACKAGE)
      return ISA8888_PRT_BROKEN;
    for (k = 0; k < 4; ++k) {
      uint32_t t, l, s = rt_arg(args + at + 4 + in, len - in, &t, &l);
      if (!s)
        return ISA8888_PRT_BROKEN;
      v[k] = 0;
      if (t == ARG_INTEGER)
        v[k] = rt32(args + at + 4 + in + 4);
      else if (k == 2)
        link = 1;
      else
        return ISA8888_PRT_BROKEN;
      in += s;
    }
    if ((v[0] >> 16) == device && v[1] == pin) {
      if (link || v[2] != 0)
        return ISA8888_PRT_LINK;
      *gsi = v[3];
      return ISA8888_PRT_FOUND;
    }
    at += size;
  }
  return ISA8888_PRT_NONE;
}
