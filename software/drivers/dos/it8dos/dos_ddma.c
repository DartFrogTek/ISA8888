#include "dos_it8888.h"
#include <stdio.h>
#include <string.h>

/* DDMA register writes and request checks: the portable core
   (software/core/hw/ddma.c), compiled into this file so build_watcom.bat
   needs no other path.  Moving to the core also changed the command byte
   to 00h for both directions, as the Windows driver writes: the old 04h
   (ISA->RAM) is 8237 "controller disable" and 08h (RAM->ISA) is compressed
   timing. */
#include "../../../core/hw/ddma.c"

static IT8_STATUS ddma_base(IT8_CONTEXT *ctx, u8 ch, u16 *base) {
  if (!ctx || !base || ch > 7 || ch == 4)
    return IT8_BAD_PARAM;
  *base = ctx->DdmaBase[ch];
  if (*base == 0)
    return IT8_HW;
  return IT8_OK;
}

static void fill_status(IT8_CONTEXT *ctx, IT8_DDMA_STATUS *s) {
  if (!s)
    return;
  memset(s, 0, sizeof(*s));
  s->Armed = ctx->ddma.Armed;
  s->Channel = ctx->ddma.Channel;
  s->Direction = ctx->ddma.Direction;
  s->LastCommand = ctx->ddma.LastCommand;
  s->Count = ctx->ddma.Count;
  s->Flags = ctx->ddma.Flags;
  s->LogicalAddress = ctx->ddma.Logical;
  s->Base = ctx->ddma.Base;
  s->StatusReg = ctx->ddma.StatusReg;
  s->ModeReg = ctx->ddma.ModeReg;
  s->CompletionCount = ctx->ddma.CompletionCount;
  s->ErrorCount = ctx->ddma.ErrorCount;
  s->LastPciStatus =
      (u16)(it8_pci_read(ctx->pci.bus, ctx->pci.dev, ctx->pci.fn, 0x04, 4) >>
            16);
}

IT8_STATUS it8_ddma_arm(IT8_CONTEXT *ctx, const IT8_DDMA_REQUEST *req,
                        IT8_DDMA_STATUS *status) {
  u32 addr;
  u16 base = 0;
  u8 cmd, mode, i;
  IT8_STATUS e;
  isa8888_ddma_arm arm;
  isa8888_ddma_plan plan;

  if (!ctx || !req || !status)
    return IT8_BAD_PARAM;
  if (!ctx->dma.ptr || ctx->dma.size == 0)
    return IT8_HW;
  if (isa8888_ddma_check_request(req->Channel, req->Direction, req->Count,
                                 req->BufferOffset, ctx->dma.size) !=
      ISA8888_DDMA_OK)
    return IT8_BAD_PARAM;

  addr = ctx->dma.phys + req->BufferOffset;
  /* addr is u32; range above 4 GiB is impossible in this build. */
  if (isa8888_ddma_check_address(
          addr, (req->Flags & IT8888_DDMA_FLAG_ALLOW_32BIT) != 0) !=
      ISA8888_DDMA_OK)
    return IT8_RANGE;

  cmd = ISA8888_DDMA_COMMAND_NORMAL;
  mode = isa8888_ddma_mode(req->Channel, req->Direction, 0);

  if (!(req->Flags & IT8888_DDMA_FLAG_NO_CFG_INIT)) {
    e = it8_apply_default_init(ctx);
    if (e != IT8_OK)
      return e;
  }
  e = ddma_base(ctx, req->Channel, &base);
  if (e != IT8_OK)
    return e;

  /* [master clear] addr0-3 count0-1 command mode [unmask] */
  arm.address = addr;
  arm.count = req->Count;
  arm.command = cmd;
  arm.mode = mode;
  arm.flags = (u8)(((req->Flags & IT8888_DDMA_FLAG_MASTER_CLEAR)
                        ? ISA8888_DDMA_ARM_MASTER_CLEAR
                        : 0u) |
                   ((req->Flags & IT8888_DDMA_FLAG_UNMASK)
                        ? ISA8888_DDMA_ARM_UNMASK
                        : 0u));
  arm.mask_value = 0;
  isa8888_ddma_plan_arm(&plan, &arm);
  for (i = 0; i < plan.count; ++i)
    it8_out8((u16)(base + plan.w[i].offset), plan.w[i].value);

  memset(&ctx->ddma, 0, sizeof(ctx->ddma));
  ctx->ddma.Armed = 1;
  ctx->ddma.Channel = req->Channel;
  ctx->ddma.Direction = req->Direction;
  ctx->ddma.Count = req->Count;
  ctx->ddma.Flags = req->Flags;
  ctx->ddma.Logical = addr;
  ctx->ddma.Base = base;
  ctx->ddma.LastCommand = cmd;
  ctx->ddma.ModeReg = mode;
  fill_status(ctx, status);
  return IT8_OK;
}

IT8_STATUS it8_ddma_start(IT8_CONTEXT *ctx, IT8_DDMA_STATUS *st) {
  if (!ctx || !st)
    return IT8_BAD_PARAM;
  if (!ctx->ddma.Armed || ctx->ddma.Base == 0)
    return IT8_HW;
  it8_out8((u16)(ctx->ddma.Base + ISA8888_DDMA_REG_MASK),
           ISA8888_DDMA_MASK_CLEAR);
  fill_status(ctx, st);
  return IT8_OK;
}

IT8_STATUS it8_ddma_poll(IT8_CONTEXT *ctx, IT8_DDMA_STATUS *st) {
  if (!ctx || !st)
    return IT8_BAD_PARAM;
  if (ctx->ddma.Armed && ctx->ddma.Base != 0) {
    ctx->ddma.StatusReg =
        it8_in8((u16)(ctx->ddma.Base + IT8888_DDMA_REG_COMMAND));
  }
  fill_status(ctx, st);
  return IT8_OK;
}

void it8_ddma_clear(IT8_CONTEXT *ctx) {
  if (!ctx)
    return;
  if (ctx->ddma.Base)
    it8_out8((u16)(ctx->ddma.Base + IT8888_DDMA_REG_MASTERCLR), 0x00);
  memset(&ctx->ddma, 0, sizeof(ctx->ddma));
}

void it8_ddma_status(IT8_CONTEXT *ctx, IT8_DDMA_STATUS *st) {
  if (ctx && st)
    fill_status(ctx, st);
}

IT8_STATUS it8_ddma_r8(IT8_CONTEXT *ctx, u8 channel, u8 off, u8 *value,
                       u16 *port) {
  u16 base;
  IT8_STATUS e = ddma_base(ctx, channel, &base);
  if (e != IT8_OK)
    return e;
  if (off > 0x0F)
    return IT8_BAD_PARAM;
  if (value)
    *value = it8_in8((u16)(base + off));
  if (port)
    *port = (u16)(base + off);
  return IT8_OK;
}

IT8_STATUS it8_ddma_w8(IT8_CONTEXT *ctx, u8 channel, u8 off, u8 value,
                       u16 *port) {
  u16 base;
  IT8_STATUS e = ddma_base(ctx, channel, &base);
  if (e != IT8_OK)
    return e;
  if (off > 0x0F)
    return IT8_BAD_PARAM;
  it8_out8((u16)(base + off), value);
  if (port)
    *port = (u16)(base + off);
  return IT8_OK;
}

void it8_print_ddma_status(const IT8_DDMA_STATUS *s) {
  if (!s)
    return;
  printf("armed=%u ch=%u dir=%u base=%04X mode=%02X cmd/status=%02X count=%lu "
         "phys=%08lX flags=%08lX pci_st=%04X\n",
         s->Armed, s->Channel, s->Direction, s->Base, s->ModeReg, s->StatusReg,
         s->Count, s->LogicalAddress, s->Flags, s->LastPciStatus);
}
