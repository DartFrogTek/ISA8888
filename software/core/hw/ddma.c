/* SPDX-License-Identifier: MIT */
/*
 * IT8888 DDMA register writes and request checks: see include/isa8888/ddma.h.
 *
 * Moved from it8888vdma (driver/ddma.c), dftfdc (driver/it8888_ddma.c) and
 * the DOS tool (it8dos/dos_ddma.c), which each built their own.  No I/O, no
 * malloc, no 64-bit math: builds as 16-bit DOS code too.
 */
#include "../include/isa8888/ddma.h"

int isa8888_ddma_channel_valid(uint32_t channel)
{
  return channel <= 7u && channel != 4u;
}

uint8_t isa8888_ddma_mode(uint8_t channel, uint8_t direction, int auto_init)
{
  uint8_t mode = (uint8_t)(channel & 3u);
  if (direction == ISA8888_DDMA_DIR_ISA_TO_RAM)
    mode = (uint8_t)(mode | ISA8888_DDMA_MODE_WRITE);
  else if (direction == ISA8888_DDMA_DIR_RAM_TO_ISA)
    mode = (uint8_t)(mode | ISA8888_DDMA_MODE_READ);
  mode = (uint8_t)(mode | ISA8888_DDMA_MODE_SINGLE); /* single transfer: the conservative default */
  if (auto_init)
    mode = (uint8_t)(mode | ISA8888_DDMA_MODE_AUTO_INIT);
  return mode;
}

int isa8888_ddma_check_request(uint32_t channel, uint32_t direction,
                               uint32_t count, uint32_t offset,
                               uint32_t buffer_size)
{
  if (!isa8888_ddma_channel_valid(channel))
    return ISA8888_DDMA_BAD_CHANNEL;
  if (direction > ISA8888_DDMA_DIR_RAM_TO_ISA)
    return ISA8888_DDMA_BAD_DIRECTION;
  if (count == 0 || count > ISA8888_DDMA_MAX_COUNT)
    return ISA8888_DDMA_BAD_COUNT;
  if (offset > buffer_size || count > buffer_size - offset)
    return ISA8888_DDMA_BAD_RANGE;
  return ISA8888_DDMA_OK;
}

int isa8888_ddma_check_address(uint32_t address, int allow_32bit)
{
  if (!allow_32bit && address >= ISA8888_DDMA_ISA_LIMIT)
    return ISA8888_DDMA_BAD_ADDRESS;
  return ISA8888_DDMA_OK;
}

static void isa8888_ddma_put(isa8888_ddma_plan *p, unsigned offset, unsigned value)
{
  if (p->count < ISA8888_DDMA_PLAN_MAX) {
    p->w[p->count].offset = (uint8_t)offset;
    p->w[p->count].value = (uint8_t)value;
    p->count++;
  }
}

void isa8888_ddma_plan_arm(isa8888_ddma_plan *p, const isa8888_ddma_arm *a)
{
  uint32_t n = a->count - 1u;
  p->count = 0;
  if (a->flags & ISA8888_DDMA_ARM_PRE_MASK)
    isa8888_ddma_put(p, ISA8888_DDMA_REG_MASK, a->mask_value);
  if (a->flags & ISA8888_DDMA_ARM_MASTER_CLEAR)
    isa8888_ddma_put(p, ISA8888_DDMA_REG_MASTERCLR, 0x00u);
  if (a->flags & ISA8888_DDMA_ARM_COMMAND_FIRST)
    isa8888_ddma_put(p, ISA8888_DDMA_REG_COMMAND, a->command);
  isa8888_ddma_put(p, ISA8888_DDMA_REG_ADDR0, (unsigned)(a->address & 0xFFu));
  isa8888_ddma_put(p, ISA8888_DDMA_REG_ADDR1, (unsigned)((a->address >> 8) & 0xFFu));
  isa8888_ddma_put(p, ISA8888_DDMA_REG_ADDR2, (unsigned)((a->address >> 16) & 0xFFu));
  isa8888_ddma_put(p, ISA8888_DDMA_REG_ADDR3, (unsigned)((a->address >> 24) & 0xFFu));
  isa8888_ddma_put(p, ISA8888_DDMA_REG_COUNT0, (unsigned)(n & 0xFFu));
  isa8888_ddma_put(p, ISA8888_DDMA_REG_COUNT1, (unsigned)((n >> 8) & 0xFFu));
  if (!(a->flags & ISA8888_DDMA_ARM_COMMAND_FIRST))
    isa8888_ddma_put(p, ISA8888_DDMA_REG_COMMAND, a->command);
  isa8888_ddma_put(p, ISA8888_DDMA_REG_MODE, a->mode);
  if (a->flags & ISA8888_DDMA_ARM_UNMASK)
    isa8888_ddma_put(p, ISA8888_DDMA_REG_MASK, ISA8888_DDMA_MASK_CLEAR);
}

void isa8888_ddma_plan_finish(isa8888_ddma_plan *p, uint8_t mask_value)
{
  p->count = 0;
  isa8888_ddma_put(p, ISA8888_DDMA_REG_MASK, mask_value);
  isa8888_ddma_put(p, ISA8888_DDMA_REG_MASTERCLR, 0x00u);
}

uint16_t isa8888_ddma_window_cfg(uint16_t io_base, uint32_t address)
{
  uint16_t cfg = (uint16_t)((io_base & ISA8888_DDMA_CFG_BASEMASK) | ISA8888_DDMA_CFG_ENABLE);
  if (address >= ISA8888_DDMA_ISA_LIMIT)
    cfg = (uint16_t)(cfg | ISA8888_DDMA_CFG_EXTADDR);
  return cfg;
}

int isa8888_ddma_window_read_blocked(int armed, uint8_t armed_channel,
                                     uint8_t channel)
{
  return armed && armed_channel == channel;
}

int isa8888_ddma_unmask_allowed(uint32_t allow_mask, uint8_t channel)
{
  return isa8888_ddma_channel_valid(channel) && (allow_mask & (1ul << channel)) != 0;
}
