#include "it8888.h"

/*
 * ISA memory (2026-12-23): the first MB of the ISA bus, for cards with memory
 * or a BIOS (VGA, PicoMEM).
 *
 * `it8888ctl mem-open` picks a free 1 MB PCI block at a 16 MB boundary, opens
 * it on the bridges above the IT8888 and in the IT8888's memory window
 * (70h).  MEM_MAP then tells the driver where it is.  The IT8888 leaves
 * A31:24 out on the ISA side, so block + A0000h is ISA A0000h.
 *
 * The driver maps the block only when a bridge above this IT8888 has it inside
 * its open memory window: an address in there can lead nowhere but to this
 * slot, so a wrong value can't reach another device or RAM.
 *
 * IT8888_MEM_LOW (2026-12-30) maps a part of C0000h-DFFFFh at its own address
 * instead: an 8-bit card has only SMEMR#/SMEMW#, which the IT8888 drives only
 * for PCI addresses below 1 MB.  That address is shared with the PC, so
 * `it8888ctl mem-open low` first checks that Windows lists it as passed to the
 * PCI bus and that no device uses it.
 */

VOID It8888MemUnmap(PDEVICE_CONTEXT ctx)
{
  if (ctx->Mem.Va)
    MmUnmapIoSpace(ctx->Mem.Va, ctx->Mem.Last + 1u - ctx->Mem.First);
  ctx->Mem.Va = NULL;
  ctx->Mem.Host = 0;
  ctx->Mem.First = ctx->Mem.Last = 0;
}

static VOID MemFill(PDEVICE_CONTEXT ctx, PIT8888_MEM_MAP out)
{
  RtlZeroMemory(out, sizeof(*out));
  out->Version = IT8888_MEM_VERSION;
  out->HostBase = ctx->Mem.Host;
  out->First = ctx->Mem.Va ? ctx->Mem.First : IT8888_MEM_FIRST;
  out->Last = ctx->Mem.Va ? ctx->Mem.Last : IT8888_MEM_LAST;
  out->Flags = ctx->Mem.Va && !ctx->Mem.Host ? IT8888_MEM_LOW : 0;
  out->Reads = ctx->Mem.Reads;
  out->Writes = ctx->Mem.Writes;
}

/* host + first..last, uncached, in place of what is mapped now */
static NTSTATUS MemMapPart(PDEVICE_CONTEXT ctx, ULONG host, ULONG first, ULONG last)
{
  PHYSICAL_ADDRESS pa;
  It8888MemUnmap(ctx);
  pa.QuadPart = (LONGLONG)(host + first);
  ctx->Mem.Va = (PUCHAR)MmMapIoSpaceEx(pa, last + 1u - first, PAGE_READWRITE | PAGE_NOCACHE);
  if (!ctx->Mem.Va)
    return STATUS_INSUFFICIENT_RESOURCES;
  ctx->Mem.Host = host;
  ctx->Mem.First = first;
  ctx->Mem.Last = last;
  It8888Trace(ctx, IT8888_TRACE_INFO, 0x3E300000u, host + first, last);
  return STATUS_SUCCESS;
}

NTSTATUS It8888MemMap(PDEVICE_CONTEXT ctx, PIT8888_MEM_MAP io)
{
  ULONG host = io->HostBase, flags = io->Flags;
  NTSTATUS st;
  if (io->Version != IT8888_MEM_VERSION || (flags & ~(IT8888_MEM_UNMAP | IT8888_MEM_LOW)) ||
      (flags && host) || flags == (IT8888_MEM_UNMAP | IT8888_MEM_LOW))
    return STATUS_INVALID_PARAMETER;
  if (flags & IT8888_MEM_UNMAP)
    It8888MemUnmap(ctx);
  else if (flags & IT8888_MEM_LOW) {
    ULONG first = io->First, last = io->Last;
    if (!isa8888_cfg_mem_low_valid(first, last))
      return STATUS_INVALID_PARAMETER;
    if (!It8888PathHoldsMem(ctx, first, last) || !It8888CardMemLowOk(ctx))
      return STATUS_CONFLICTING_ADDRESSES;
    if (ctx->Dma.Va && ctx->Dma.Logical.QuadPart < 0x00100000LL)
      return STATUS_DEVICE_BUSY;
    st = MemMapPart(ctx, 0, first, last);
    if (!NT_SUCCESS(st))
      return st;
  } else if (host && host != ctx->Mem.Host) {
    if (!isa8888_cfg_mem_host_valid(host))
      return STATUS_INVALID_PARAMETER;
    if (!It8888PathHoldsMem(ctx, host, host + (ISA8888_MEM_BLOCK - 1u)))
      return STATUS_CONFLICTING_ADDRESSES;
    /* below A0000h is the motherboard's own RAM on every PC, and no card answers there */
    st = MemMapPart(ctx, host, IT8888_MEM_FIRST, IT8888_MEM_LAST);
    if (!NT_SUCCESS(st))
      return st;
  }
  MemFill(ctx, io);
  return STATUS_SUCCESS;
}

/* 0 = not allowed.  Every access is one bus cycle of `Width` bytes, so both
   the address and the length are multiples of it. */
static BOOLEAN MemRangeOk(const IT8888_MEM_ACCESS *a, ULONG first, ULONG last)
{
  return (a->Width == 1 || a->Width == 2 || a->Width == 4) && !a->Reserved[0] &&
         !a->Reserved[1] && !a->Reserved[2] &&
         a->Count != 0 && a->Count <= IT8888_MEM_MAX &&
         ((a->Address | a->Count) & (a->Width - 1u)) == 0 &&
         a->Address >= first && a->Address <= last &&
         a->Count - 1u <= last - a->Address;
}

/* The access code IT8888_SAFETY reports is the ISA segment (A000h = A0000h). */
NTSTATUS It8888MemAccess(PDEVICE_CONTEXT ctx, const IT8888_MEM_ACCESS *req, PUCHAR data, BOOLEAN write)
{
  IT8888_MEM_ACCESS a = *req;     /* a read's data goes back over the same system buffer */
  volatile UCHAR *p;
  ULONG i;
  if (!MemRangeOk(&a, IT8888_MEM_FIRST, IT8888_MEM_LAST))
    return STATUS_INVALID_PARAMETER;
  if (!ctx->Mem.Va)
    return STATUS_DEVICE_NOT_READY;
  if (!MemRangeOk(&a, ctx->Mem.First, ctx->Mem.Last))
    return STATUS_INVALID_PARAMETER;
  p = ctx->Mem.Va + (a.Address - ctx->Mem.First);
  It8888CfgLockArm(ctx);
  for (i = 0; i < a.Count; i += a.Width) {
    KIRQL old, irql;
    BOOLEAN held;
    LONGLONG t0;
    ULONG v = 0;
    if (It8888IsSlowLatched(ctx))
      return STATUS_IO_TIMEOUT;   /* maybe on the byte before: nothing more */
    if (write)
      RtlCopyMemory(&v, data + i, a.Width);
    t0 = It8888AccBegin(&old);
    irql = It8888IrqHold(ctx, &held);
    if (write) {
      if (a.Width == 1)
        WRITE_REGISTER_UCHAR(p + i, (UCHAR)v);
      else if (a.Width == 2)
        WRITE_REGISTER_USHORT((volatile USHORT *)(p + i), (USHORT)v);
      else
        WRITE_REGISTER_ULONG((volatile ULONG *)(p + i), v);
    } else {
      if (a.Width == 1)
        v = READ_REGISTER_UCHAR(p + i);
      else if (a.Width == 2)
        v = READ_REGISTER_USHORT((volatile USHORT *)(p + i));
      else
        v = READ_REGISTER_ULONG((volatile ULONG *)(p + i));
    }
    It8888IrqRelease(ctx, irql, held);
    (VOID)It8888AccEnd(ctx, t0, old, write ? IT8888_ACC_MEM_WRITE : IT8888_ACC_MEM_READ,
                       (USHORT)((a.Address + i) >> 4));
    if (!write)
      RtlCopyMemory(data + i, &v, a.Width);
  }
  /* rule 6: a memory write is a card write, a memory read a card read (port 0
     stands for it) */
  It8888Rule6Note(ctx, 0, write);
  if (write)
    ctx->Mem.Writes += a.Count;
  else
    ctx->Mem.Reads += a.Count;
  return It8888IsSlowLatched(ctx) ? STATUS_IO_TIMEOUT : STATUS_SUCCESS;
}
