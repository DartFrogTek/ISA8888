/*
 * Shadow 8237: the driver's IOCTL face over the portable core.
 *
 * The decode itself is software/core/hw/vdma8237.c, compiled into this file
 * so neither build script (vcxproj, build_driver_direct.bat) needs another
 * source path.  This file only adds the trace events and fills the IOCTL
 * structures from public.h.  The core's results are the old driver code's,
 * checked operation by operation over a million random port accesses.
 */
#include "it8888.h"

#include "../../../../../core/hw/vdma8237.c"

VOID Vdma8237Reset(PDEVICE_CONTEXT ctx)
{
  isa8888_vdma_reset(&ctx->Vdma);
  It8888Trace(ctx, IT8888_TRACE_VDMA, 0x1000, 0, 0);
}

NTSTATUS Vdma8237Out(PDEVICE_CONTEXT ctx, USHORT port, UCHAR value)
{
  int rc = isa8888_vdma_out(&ctx->Vdma, port, value);
  if (rc == ISA8888_VDMA_BAD_PORT)
    return STATUS_INVALID_PARAMETER;
  if (rc == ISA8888_VDMA_RESET)
    It8888Trace(ctx, IT8888_TRACE_VDMA, 0x1000, 0, 0);
  It8888Trace(ctx, IT8888_TRACE_VDMA, port, value, 0);
  return STATUS_SUCCESS;
}

NTSTATUS Vdma8237In(PDEVICE_CONTEXT ctx, USHORT port, PUCHAR value)
{
  *value = isa8888_vdma_in(&ctx->Vdma, port);
  /* Page registers were not traced on read before; everything else was. */
  if (!page_reg(&ctx->Vdma, port))
    It8888Trace(ctx, IT8888_TRACE_VDMA, 0x80000000u | port, *value, 0);
  return STATUS_SUCCESS;
}

VOID Vdma8237Snapshot(PDEVICE_CONTEXT ctx, PIT8888_8237_SNAPSHOT snap)
{
  const isa8888_vdma *s = &ctx->Vdma;
  RtlZeroMemory(snap, sizeof(*snap));
  for (unsigned i = 0; i < 8; i++)
  {
    snap->Ch[i].BaseAddr = s->ch[i].base_addr;
    snap->Ch[i].CurAddr = s->ch[i].cur_addr;
    snap->Ch[i].BaseCount = s->ch[i].base_count;
    snap->Ch[i].CurCount = s->ch[i].cur_count;
    snap->Ch[i].Page = s->ch[i].page;
    snap->Ch[i].Mode = s->ch[i].mode;
    snap->Ch[i].Masked = s->ch[i].masked;
    snap->Ch[i].TerminalCount = s->ch[i].terminal_count;
    snap->Ch[i].LegacyAddress = isa8888_vdma_legacy_addr(s, i);
    snap->Ch[i].ByteCount = isa8888_vdma_byte_count(s, i);
    snap->Ch[i].Direction = isa8888_vdma_direction(s, i);
    snap->Ch[i].Is16Bit = (i >= 5) ? 1 : 0;
  }
  snap->Command0 = s->command0;
  snap->Command1 = s->command1;
  snap->Status0 = s->status0;
  snap->Status1 = s->status1;
  snap->Mask0 = s->mask0;
  snap->Mask1 = s->mask1;
  snap->FlipFlop0 = s->flipflop0;
  snap->FlipFlop1 = s->flipflop1;
}

NTSTATUS Vdma8237Prepare(PDEVICE_CONTEXT ctx, UCHAR ch,
                         PIT8888_8237_PREPARE prep)
{
  isa8888_vdma_request r;
  if (isa8888_vdma_request_for(&ctx->Vdma, ch, &r) != 0)
    return STATUS_INVALID_PARAMETER;
  RtlZeroMemory(prep, sizeof(*prep));
  prep->Channel = r.channel;
  prep->LegacyAddress = r.legacy_addr;
  prep->ByteCount = r.byte_count;
  prep->Direction = r.direction;
  prep->Mode = r.mode;
  prep->Masked = r.masked;
  prep->Is16Bit = r.is16bit;
  return STATUS_SUCCESS;
}
