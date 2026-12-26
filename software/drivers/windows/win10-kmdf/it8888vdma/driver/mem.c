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
 */

/* ISA A0000h-FFFFFh: below is the motherboard's own RAM on every PC, and no
   card answers there. */
#define MEM_LEN (IT8888_MEM_LAST + 1u - IT8888_MEM_FIRST)

VOID It8888MemUnmap(PDEVICE_CONTEXT ctx)
{
  if (ctx->Mem.Va)
    MmUnmapIoSpace(ctx->Mem.Va, MEM_LEN);
  ctx->Mem.Va = NULL;
  ctx->Mem.Host = 0;
}

static VOID MemFill(PDEVICE_CONTEXT ctx, PIT8888_MEM_MAP out)
{
  RtlZeroMemory(out, sizeof(*out));
  out->Version = IT8888_MEM_VERSION;
  out->HostBase = ctx->Mem.Host;
  out->First = IT8888_MEM_FIRST;
  out->Last = IT8888_MEM_LAST;
  out->Reads = ctx->Mem.Reads;
  out->Writes = ctx->Mem.Writes;
}

NTSTATUS It8888MemMap(PDEVICE_CONTEXT ctx, PIT8888_MEM_MAP io)
{
  ULONG host = io->HostBase, flags = io->Flags;
  PHYSICAL_ADDRESS pa;
  if (io->Version != IT8888_MEM_VERSION || (flags & ~IT8888_MEM_UNMAP) ||
      ((flags & IT8888_MEM_UNMAP) && host))
    return STATUS_INVALID_PARAMETER;
  if (flags & IT8888_MEM_UNMAP)
    It8888MemUnmap(ctx);
  else if (host && host != ctx->Mem.Host) {
    if (!isa8888_cfg_mem_host_valid(host))
      return STATUS_INVALID_PARAMETER;
    if (!It8888PathHoldsMem(ctx, host, host + (ISA8888_MEM_BLOCK - 1u)))
      return STATUS_CONFLICTING_ADDRESSES;
    It8888MemUnmap(ctx);
    pa.QuadPart = (LONGLONG)(host + IT8888_MEM_FIRST);
    ctx->Mem.Va = (PUCHAR)MmMapIoSpaceEx(pa, MEM_LEN, PAGE_READWRITE | PAGE_NOCACHE);
    if (!ctx->Mem.Va)
      return STATUS_INSUFFICIENT_RESOURCES;
    ctx->Mem.Host = host;
    It8888Trace(ctx, IT8888_TRACE_INFO, 0x3E300000u, host, 0);
  }
  MemFill(ctx, io);
  return STATUS_SUCCESS;
}

/* 0 = not allowed.  Every access is one bus cycle of `Width` bytes, so both
   the address and the length are multiples of it. */
static BOOLEAN MemRangeOk(const IT8888_MEM_ACCESS *a)
{
  return (a->Width == 1 || a->Width == 2 || a->Width == 4) && !a->Reserved[0] &&
         !a->Reserved[1] && !a->Reserved[2] &&
         a->Count != 0 && a->Count <= IT8888_MEM_MAX &&
         ((a->Address | a->Count) & (a->Width - 1u)) == 0 &&
         a->Address >= IT8888_MEM_FIRST && a->Address <= IT8888_MEM_LAST &&
         a->Count - 1u <= IT8888_MEM_LAST - a->Address;
}

/* The access code IT8888_SAFETY reports is the ISA segment (A000h = A0000h). */
NTSTATUS It8888MemAccess(PDEVICE_CONTEXT ctx, const IT8888_MEM_ACCESS *req, PUCHAR data, BOOLEAN write)
{
  IT8888_MEM_ACCESS a = *req;     /* a read's data goes back over the same system buffer */
  volatile UCHAR *p;
  ULONG i;
  if (!MemRangeOk(&a))
    return STATUS_INVALID_PARAMETER;
  if (!ctx->Mem.Va)
    return STATUS_DEVICE_NOT_READY;
  p = ctx->Mem.Va + (a.Address - IT8888_MEM_FIRST);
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
