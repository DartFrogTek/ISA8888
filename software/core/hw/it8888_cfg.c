/* SPDX-License-Identifier: MIT */
/*
 * IT8888 and PCI bridge config values: see include/isa8888/it8888_cfg.h.
 *
 * Moved from it8888vdma (driver/it8888_pci.c), dftfdc (driver/it8888_io.c,
 * it8888_pci.c) and the DOS tool (it8dos/dos_pci.c), which each had their
 * own copy.  No I/O, no malloc, no 64-bit math: builds as 16-bit DOS code too.
 */
#include "../include/isa8888/it8888_cfg.h"

int isa8888_cfg_default_init(isa8888_cfg_write *out)
{
  static const isa8888_cfg_write defaults[ISA8888_CFG_DEFAULT_COUNT] = {
    { ISA8888_CFG_DDMA_CH01, 4, 0x83918381ul },
    { ISA8888_CFG_DDMA_CH23, 4, 0x83B183A1ul },
    { ISA8888_CFG_DDMA_CH45, 4, 0x83D30000ul }, /* channel 4: the cascade, no window */
    { ISA8888_CFG_DDMA_CH67, 4, 0x83F383E3ul },
    { ISA8888_CFG_50,        4, 0x01FFF023ul },
    { ISA8888_CFG_54,        4, 0x8C003F3Ful }
  };
  int i;
  for (i = 0; i < ISA8888_CFG_DEFAULT_COUNT; ++i)
    out[i] = defaults[i];
  return ISA8888_CFG_DEFAULT_COUNT;
}

int isa8888_cfg_default_init_at(isa8888_cfg_write *out, uint16_t alias)
{
  int i, n = isa8888_cfg_default_init(out);
  if ((alias & 0x0FFFu) != 0 || alias < 0x1000u)
    alias = 0x8000u;
  for (i = 0; i < n; ++i) {
    if (out[i].offset >= ISA8888_CFG_DDMA_CH01 && out[i].offset <= ISA8888_CFG_DDMA_CH67) {
      uint32_t v = out[i].value;
      uint16_t lo = (uint16_t)(v & 0xFFFFu), hi = (uint16_t)(v >> 16);
      if (lo) lo = (uint16_t)((lo & 0x0FFFu) | alias);
      if (hi) hi = (uint16_t)((hi & 0x0FFFu) | alias);
      out[i].value = ((uint32_t)hi << 16) | lo;
    }
  }
  return n;
}

int isa8888_cfg_command_enable(uint16_t cmd, uint16_t *out)
{
  if (cmd == ISA8888_PCI_NO_ANSWER16)
    return 0;
  *out = (uint16_t)(cmd | ISA8888_PCI_COMMAND_IO | ISA8888_PCI_COMMAND_MEMORY |
                    ISA8888_PCI_COMMAND_MASTER);
  return 1;
}

uint8_t isa8888_cfg_ddma_reg(uint8_t channel)
{
  return (uint8_t)(ISA8888_CFG_DDMA_CH01 + 4u * ((channel & 7u) >> 1));
}

uint16_t isa8888_cfg_ddma_base(uint32_t cfg_dword, uint8_t channel)
{
  if (channel & 1u)
    cfg_dword >>= 16;
  return (uint16_t)(cfg_dword & 0xFFF0u);
}

uint32_t isa8888_cfg_pos_decode(uint16_t base, uint8_t size_log2, uint8_t speed,
                                int alias)
{
  if (size_log2 > 7)
    return 0;
  return ISA8888_POS_IO_ENABLE |
         ((uint32_t)(speed & 3u) << 29) |
         (alias ? ISA8888_POS_IO_ALIAS : 0ul) |
         ((uint32_t)size_log2 << 24) |
         (uint32_t)base;
}

int isa8888_cfg_pos_matches(uint32_t value, uint16_t base, uint8_t size_log2)
{
  return (value & ISA8888_POS_IO_SPEED_MASK) != 0 &&
         (value & ~ISA8888_POS_IO_SPEED_MASK) == isa8888_cfg_pos_decode(base, size_log2, 0, 0);
}

int isa8888_cfg_pos_covers(uint32_t value, uint16_t base, uint32_t len)
{
  uint32_t size = 1ul << ((value >> 24) & 7u), first = value & 0xFFFFul & ~(size - 1ul);
  return value != 0xFFFFFFFFul && (value & ISA8888_POS_IO_ENABLE) != 0 && (value & ISA8888_POS_IO_SPEED_MASK) != 0 &&
         (value & ISA8888_POS_IO_ALIAS) == 0 && base >= first && (uint32_t)base + len <= first + size;
}

uint32_t isa8888_cfg_mem_decode(uint32_t base, uint8_t size_log2, uint8_t speed)
{
  if (size_log2 < 14 || size_log2 > 21 || (base & ((1ul << size_log2) - 1ul)) != 0)
    return 0;
  return ISA8888_POS_MEM_ENABLE |
         ((uint32_t)(speed & 3u) << 29) |
         ((uint32_t)(size_log2 - 14) << 24) |
         ((base >> 8) & 0x00FF0000ul) |
         ((base >> 8) & 0x0000FFC0ul);
}

int isa8888_cfg_mem_window(uint32_t value, uint32_t *base, uint32_t *limit)
{
  uint32_t size = 0x4000ul << ((value >> 24) & 7u);
  if (value == 0xFFFFFFFFul || !(value & ISA8888_POS_MEM_ENABLE))
    return 0;
  *base = (((value & 0x00FF0000ul) | (value & 0x0000FFC0ul)) << 8) & ~(size - 1ul);
  *limit = *base + (size - 1ul);
  return 1;
}

int isa8888_cfg_mem_host_valid(uint32_t host)
{
  return host != 0 && (host & 0x00FFFFFFul) == 0;
}

int isa8888_cfg_mem_low_valid(uint32_t first, uint32_t last)
{
  return first >= ISA8888_MEM_LOW_FIRST && last <= ISA8888_MEM_LOW_LAST && first < last &&
         (first & (ISA8888_MEM_LOW_STEP - 1ul)) == 0 && ((last + 1ul) & (ISA8888_MEM_LOW_STEP - 1ul)) == 0;
}

uint32_t isa8888_cfg_mem_low_decode(uint32_t first, uint32_t last, uint8_t speed)
{
  uint8_t n;
  if (!isa8888_cfg_mem_low_valid(first, last))
    return 0;
  for (n = 14; ((first ^ last) >> n) != 0; ++n) {}
  return isa8888_cfg_mem_decode((first >> n) << n, n, speed);
}

int isa8888_cfg_memwin_valid(uint32_t base, uint32_t limit)
{
  return base != 0 && (base & 0xFFFFFul) == 0 && (limit & 0xFFFFFul) == 0xFFFFFul && base <= limit;
}

uint32_t isa8888_cfg_bridge_memwin(uint32_t base, uint32_t limit)
{
  return (limit & 0xFFF00000ul) | ((base >> 16) & 0xFFF0ul);
}

int isa8888_cfg_iowin_valid(uint32_t base, uint32_t limit)
{
  return (base & 0xFFFul) == 0 && (limit & 0xFFFul) == 0xFFFul &&
         base <= limit && limit <= 0xFFFFul;
}

static void isa8888_iowin_put(isa8888_iowin *w, unsigned offset, unsigned width,
                              uint32_t value)
{
  if (w->count < ISA8888_IOWIN_MAX_WRITES) {
    w->w[w->count].offset = (uint8_t)offset;
    w->w[w->count].width = (uint8_t)width;
    w->w[w->count].value = value;
    w->count++;
  }
}

int isa8888_cfg_bridge_iowin(isa8888_iowin *w, uint32_t base, uint32_t limit,
                             uint16_t old_command, int order)
{
  if (!isa8888_cfg_iowin_valid(base, limit))
    return 0;
  w->io_base = (uint8_t)((base >> 8) & 0xF0u);
  w->io_limit = (uint8_t)((limit >> 8) & 0xF0u);
  w->io_base_upper = (uint16_t)((base >> 16) & 0xFFFFu);
  w->io_limit_upper = (uint16_t)((limit >> 16) & 0xFFFFu);
  w->new_command = (uint16_t)(old_command | ISA8888_PCI_COMMAND_IO);
  w->count = 0;
  if (order == ISA8888_IOWIN_ORDER_DIRECT) {
    isa8888_iowin_put(w, ISA8888_PCI_CFG_COMMAND, 2, w->new_command);
    isa8888_iowin_put(w, ISA8888_BRIDGE_IO_BASE, 1, w->io_base);
    isa8888_iowin_put(w, ISA8888_BRIDGE_IO_LIMIT, 1, w->io_limit);
    isa8888_iowin_put(w, ISA8888_BRIDGE_IO_BASE_UPPER, 2, w->io_base_upper);
    isa8888_iowin_put(w, ISA8888_BRIDGE_IO_LIMIT_UPPER, 2, w->io_limit_upper);
  } else {
    /* I/O forwarding off while the window changes, then on. */
    isa8888_iowin_put(w, ISA8888_PCI_CFG_COMMAND, 2,
                      (uint16_t)(old_command & ~ISA8888_PCI_COMMAND_IO));
    isa8888_iowin_put(w, ISA8888_BRIDGE_IO_BASE_UPPER, 2, w->io_base_upper);
    isa8888_iowin_put(w, ISA8888_BRIDGE_IO_LIMIT_UPPER, 2, w->io_limit_upper);
    isa8888_iowin_put(w, ISA8888_BRIDGE_IO_BASE, 1, w->io_base);
    isa8888_iowin_put(w, ISA8888_BRIDGE_IO_LIMIT, 1, w->io_limit);
    isa8888_iowin_put(w, ISA8888_PCI_CFG_COMMAND, 2, w->new_command);
  }
  return 1;
}
