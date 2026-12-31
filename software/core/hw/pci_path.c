/* SPDX-License-Identifier: MIT */
/*
 * The PCI path to the IT8888: see include/isa8888/pci_path.h.
 */
#include "../include/isa8888/pci_path.h"
#include "../include/isa8888/it8888_cfg.h"

#define RD(b, d, f, o, v) rd(ctx, (uint8_t)(b), (uint8_t)(d), (uint8_t)(f), (uint8_t)(o), (v))

uint8_t isa8888_path_pcie_type(isa8888_cfg_read32_fn rd, void *ctx, uint8_t bus, uint8_t dev, uint8_t fn)
{
  uint32_t v = 0, cap = 0;
  unsigned ptr, seen;
  if (!RD(bus, dev, fn, 0x04, &v) || !(v & 0x00100000ul))
    return ISA8888_PCIE_NONE;
  if (!RD(bus, dev, fn, 0x34, &v))
    return ISA8888_PCIE_NONE;
  for (ptr = (unsigned)(v & 0xFCu), seen = 0; ptr >= 0x40u && seen < 48u; ++seen) {
    if (!RD(bus, dev, fn, ptr, &cap))
      return ISA8888_PCIE_NONE;
    if ((cap & 0xFFu) == 0x10u)
      return (uint8_t)((cap >> 20) & 0xFu);
    ptr = (unsigned)((cap >> 8) & 0xFCu);
  }
  return ISA8888_PCIE_NONE;
}

static int read_ids(isa8888_cfg_read32_fn rd, void *ctx, uint8_t bus, uint8_t dev, uint8_t fn,
                    uint32_t id, isa8888_pci_node *n)
{
  uint32_t cls = 0, bn = 0;
  if (!RD(bus, dev, fn, 0x08, &cls) || !RD(bus, dev, fn, 0x18, &bn))
    return 0;
  n->bus = bus;
  n->dev = dev;
  n->fn = fn;
  n->vendor = (uint16_t)(id & 0xFFFFu);
  n->device = (uint16_t)(id >> 16);
  n->revision = (uint8_t)(cls & 0xFFu);
  n->progif = (uint8_t)((cls >> 8) & 0xFFu);
  n->secondary = (uint8_t)((bn >> 8) & 0xFFu);
  n->subordinate = (uint8_t)((bn >> 16) & 0xFFu);
  n->pcie = ISA8888_PCIE_NONE;
  return 1;
}

int isa8888_path_read_node(isa8888_cfg_read32_fn rd, void *ctx, uint8_t bus, uint8_t dev, uint8_t fn,
                           isa8888_pci_node *n)
{
  uint32_t id = 0;
  if (!RD(bus, dev, fn, 0x00, &id) || !read_ids(rd, ctx, bus, dev, fn, id, n))
    return 0;
  n->pcie = isa8888_path_pcie_type(rd, ctx, bus, dev, fn);
  return 1;
}

static int no_device(uint32_t id)
{
  return (id & 0xFFFFu) == 0xFFFFu || id == 0;
}

int isa8888_path_find_parent(isa8888_cfg_read32_fn rd, void *ctx, uint8_t bus, uint8_t last_bus,
                             isa8888_pci_node *n)
{
  unsigned b, d, f, k;
  uint8_t skip[32];     /* one bit per bus: below a bridge that leads elsewhere */
  if (bus == 0)
    return 0;
  for (k = 0; k < 32u; ++k)
    skip[k] = 0;
  for (b = 0; b <= last_bus; ++b) {
    if (skip[b >> 3] & (1u << (b & 7u))) {
      if (b == 255u)
        break;
      continue;
    }
    for (d = 0; d < 32u; ++d) {
      for (f = 0; f < 8u; ++f) {
        uint32_t id = 0, hdr = 0, bn = 0;
        if (!RD(b, d, f, 0x00, &id) || no_device(id)) {
          if (f == 0)
            break;
          continue;
        }
        if (!RD(b, d, f, 0x0C, &hdr))
          hdr = 0;
        hdr = (hdr >> 16) & 0xFFu;
        if ((hdr & 0x7Fu) == 1u && RD(b, d, f, 0x18, &bn)) {
          unsigned sec = (unsigned)((bn >> 8) & 0xFFu), sub = (unsigned)((bn >> 16) & 0xFFu);
          if (sec == bus)
            return read_ids(rd, ctx, (uint8_t)b, (uint8_t)d, (uint8_t)f, id, n);
          if (sec > b && sec <= sub && (bus < sec || bus > sub))
            for (k = sec; k <= sub; ++k)
              skip[k >> 3] |= (uint8_t)(1u << (k & 7u));
        }
        if (f == 0 && !(hdr & 0x80u))
          break;
      }
    }
    if (b == 255u)
      break;
  }
  return 0;
}

int isa8888_path_walk(isa8888_cfg_read32_fn rd, void *ctx, uint8_t root_bus, uint8_t itbus,
                      isa8888_pci_node *nodes, unsigned max, unsigned *count)
{
  unsigned n = 0, pass, d, f;
  uint8_t bus = root_bus;
  *count = 0;
  if (itbus == root_bus)
    return 1;
  while (n < max) {
    int found = 0;
    /* pass 0: device 0 only (below the root bus); pass 1: every device */
    for (pass = (bus == root_bus) ? 1u : 0u; pass < 2u && !found; ++pass) {
      for (d = (pass == 1u && bus != root_bus) ? 1u : 0u; d < (pass == 0u ? 1u : 32u) && !found; ++d) {
        for (f = 0; f < 8u && !found; ++f) {
          uint32_t id = 0, hdr = 0, bn = 0;
          if (!RD(bus, d, f, 0x00, &id))
            return 0;
          if (no_device(id)) {
            if (f == 0)
              break;
            continue;
          }
          if (!RD(bus, d, f, 0x0C, &hdr))
            return 0;
          if (((hdr >> 16) & 0x7Fu) == 1u && RD(bus, d, f, 0x18, &bn)) {
            uint8_t sec = (uint8_t)((bn >> 8) & 0xFFu), sub = (uint8_t)((bn >> 16) & 0xFFu);
            if (sec != 0 && sec <= itbus && itbus <= sub) {
              if (!isa8888_path_read_node(rd, ctx, bus, (uint8_t)d, (uint8_t)f, &nodes[n]))
                return 0;
              ++n;
              found = 1;
            }
          }
          if (f == 0 && !((hdr >> 16) & 0x80u))
            break;   /* not multi-function */
        }
      }
    }
    if (!found)
      return 0;
    if (nodes[n - 1].secondary == itbus) {
      *count = n;
      return 1;
    }
    bus = nodes[n - 1].secondary;
  }
  return 0;
}

int isa8888_path_is_asm108x(uint16_t vendor, uint16_t device)
{
  return vendor == ISA8888_ASM108X_VENDOR && device == ISA8888_ASM108X_DEVICE;
}

const char *isa8888_path_name(const isa8888_pci_node *n)
{
  if (isa8888_path_is_asm108x(n->vendor, n->device)) return "ASMedia ASM1083/1085 PCIe-to-PCI bridge";
  if (n->vendor == 0x1283u && n->device == 0x8893u) return "ITE IT8893 PCIe-to-PCI bridge";
  if (n->vendor == 0x1283u && n->device == 0x8892u) return "ITE IT8892 PCIe-to-PCI bridge";
  if (n->vendor == 0x12D8u) return "Pericom PCIe-to-PCI bridge";
  if (n->vendor == 0x104Cu) return "TI PCIe-to-PCI bridge";
  switch (n->pcie) {
  case 4: return "PCIe root port";
  case 5: return "PCIe switch upstream port";
  case 6: return "PCIe switch downstream port";
  case 7: case 8: return "PCIe-to-PCI bridge";
  case ISA8888_PCIE_NONE: return n->progif == 1 ? "PCI bridge (subtractive)" : "PCI-to-PCI bridge (no PCIe capability)";
  default: return "PCI bridge";
  }
}

int isa8888_path_subtractive(const isa8888_pci_node *n, uint8_t cfg40)
{
  if (n->progif == 0x01u)
    return 1;
  if (isa8888_path_is_asm108x(n->vendor, n->device) && (cfg40 & 0x40u))
    return 1;   /* ASM1083 data sheet 2.3, 40h bit 6: legacy (subtractive) mode */
  return 0;
}

int isa8888_path_io_window(uint32_t cfg1c, uint32_t cfg30, uint32_t *base, uint32_t *limit)
{
  uint8_t iob = (uint8_t)(cfg1c & 0xFFu), iol = (uint8_t)((cfg1c >> 8) & 0xFFu);
  uint32_t b = (uint32_t)(iob & 0xF0u) << 8, l = ((uint32_t)(iol & 0xF0u) << 8) | 0xFFFu;
  if ((iob & 0x0Fu) == 1u) {   /* 32-bit I/O addressing */
    b |= (cfg30 & 0xFFFFul) << 16;
    l |= ((cfg30 >> 16) & 0xFFFFul) << 16;
  }
  *base = b;
  *limit = l;
  return b <= l;
}

void isa8888_path_bridge_plan(const isa8888_pci_node *n, uint32_t cfg04, uint32_t cfg1c, uint32_t cfg30,
                              uint32_t cfg3c, uint8_t cfg40, uint32_t base, uint32_t limit,
                              isa8888_bridge_plan *p)
{
  uint16_t c = (uint16_t)(cfg04 & 0xFFFFu), bc = (uint16_t)((cfg3c >> 16) & 0xFFFFu);
  p->flags = 0;
  p->subtractive = isa8888_path_subtractive(n, cfg40);
  p->window_open = isa8888_path_io_window(cfg1c, cfg30, &p->win_base, &p->win_limit);
  p->covers = p->window_open && p->win_base <= base && limit <= p->win_limit;
  p->old_command = c;
  p->old_bridge_control = bc;
  if (!p->subtractive && !p->covers) {
    p->flags |= ISA8888_PLAN_OPEN_WINDOW;
    c |= 0x0001u;   /* the window write leaves I/O on */
  }
  if ((c & 0x0005u) != 0x0005u) {
    p->flags |= ISA8888_PLAN_COMMAND;
    c |= 0x0005u;
  }
  p->command = c;
  p->bridge_control = bc;
  if (bc & 0x0004u) {
    /* ISA Enable off; 3Eh bit 10 (discard timer status) is write-1-to-clear: write it as 0 */
    p->flags |= ISA8888_PLAN_BRIDGE_CONTROL;
    p->bridge_control = (uint16_t)(bc & ~0x0404u);
  }
}

uint32_t isa8888_path_pick_alias(const uint32_t *range_base, const uint32_t *range_end, unsigned count)
{
  unsigned k;
  for (k = 0; k < count; ++k)
    if (range_base[k] <= 0x8000ul && 0x8FFFul <= range_end[k])
      return 0x8000ul;
  for (k = 0; k < count; ++k) {
    uint32_t c = (range_base[k] + 0xFFFul) & ~0xFFFul;
    if (c < 0x1000ul)
      c = 0x1000ul;
    if (c + 0xFFFul <= range_end[k] && c <= 0xF000ul)
      return c;
  }
  return 0;
}

uint32_t isa8888_path_free_alias(const uint32_t *range_base, const uint32_t *range_end, unsigned range_count,
                                 const uint32_t *used, unsigned used_count, uint32_t prefer)
{
  unsigned i, k;
  for (i = 0; i <= 15u; ++i) {
    uint32_t c = (i == 0) ? prefer : (i <= 8u) ? (uint32_t)(i + 7u) << 12 : (uint32_t)(i - 8u) << 12;
    if (c < 0x1000ul || c > 0xF000ul || (c & 0xFFFul))
      continue;
    for (k = 0; k < used_count && used[k] != c; ++k)
      ;
    if (k == used_count &&
        (range_count == 0 || isa8888_path_ranges_hold(range_base, range_end, range_count, c, c + 0xFFFul)))
      return c;
  }
  return 0;
}

int isa8888_path_ranges_hold(const uint32_t *range_base, const uint32_t *range_end, unsigned count,
                             uint32_t lo, uint32_t hi)
{
  unsigned k;
  for (k = 0; k < count; ++k)
    if (range_base[k] <= lo && hi <= range_end[k])
      return 1;
  return 0;
}

int isa8888_path_mem_window(uint32_t cfg20, uint32_t *base, uint32_t *limit)
{
  *base = (cfg20 & 0xFFF0ul) << 16;
  *limit = (cfg20 & 0xFFF00000ul) | 0xFFFFFul;
  return cfg20 != 0xFFFFFFFFul && *base <= *limit;
}

int isa8888_path_passes_mem(uint32_t cfg04, uint32_t cfg20, uint32_t base, uint32_t limit)
{
  uint32_t b, l;
  return cfg04 != 0xFFFFFFFFul && (cfg04 & 2u) != 0 && isa8888_path_mem_window(cfg20, &b, &l) &&
         b <= base && limit <= l;
}

int isa8888_path_low_mem(const uint32_t *rb, const uint32_t *re, unsigned rn,
                         const uint32_t *ub, const uint32_t *ue, unsigned un,
                         uint32_t *first, uint32_t *last)
{
  uint32_t at, start = 0, run = 0, best = 0;
  unsigned i;
  for (at = ISA8888_MEM_LOW_FIRST; at < ISA8888_MEM_LOW_LAST; at += ISA8888_MEM_LOW_STEP) {
    uint32_t end = at + (ISA8888_MEM_LOW_STEP - 1ul);
    int ok = isa8888_path_ranges_hold(rb, re, rn, at, end);
    for (i = 0; ok && i < un; ++i)
      ok = !(ub[i] <= end && at <= ue[i]);
    if (!ok) { run = 0; continue; }
    if (!run)
      start = at;
    run += ISA8888_MEM_LOW_STEP;
    if (run > best) {
      best = run;
      *first = start;
      *last = end;
    }
  }
  return best != 0;
}

static int mem_host_ok(const uint32_t *rb, const uint32_t *re, unsigned rn,
                       const uint32_t *ub, const uint32_t *ue, unsigned un, uint32_t host)
{
  uint32_t end = host + 0xFFFFFul;
  unsigned i;
  if (host == 0 || (host & 0x00FFFFFFul) != 0 || host >= ISA8888_MEM_HOST_END ||
      !isa8888_path_ranges_hold(rb, re, rn, host, end))
    return 0;
  for (i = 0; i < un; ++i)
    if (ub[i] <= end && host <= ue[i])
      return 0;
  return 1;
}

uint32_t isa8888_path_free_mem(const uint32_t *range_base, const uint32_t *range_end, unsigned range_count,
                               const uint32_t *used_base, const uint32_t *used_end, unsigned used_count,
                               uint32_t prefer)
{
  uint32_t h;
  if (mem_host_ok(range_base, range_end, range_count, used_base, used_end, used_count, prefer))
    return prefer;
  for (h = 0x01000000ul; h < ISA8888_MEM_HOST_END; h += 0x01000000ul)
    if (mem_host_ok(range_base, range_end, range_count, used_base, used_end, used_count, h))
      return h;
  return 0;
}

uint32_t isa8888_path_slow_decode(unsigned offset, unsigned width, uint32_t value, int *changed)
{
  uint32_t v = value;
  if (offset >= 0x58u && offset < 0x80u) {
    if (width == 4u && (value & 0xE0000000ul) == 0xE0000000ul)
      v = (value & ~0x60000000ul) | 0x20000000ul;
    else if (width == 1u && (offset & 3u) == 3u && (value & 0xE0u) == 0xE0u)
      v = (value & ~0x60ul) | 0x20ul;
    else if (width == 2u && (offset & 3u) == 2u && (value & 0xE000u) == 0xE000u)
      v = (value & ~0x6000ul) | 0x2000ul;
  }
  if (changed)
    *changed = v != value;
  return v;
}
