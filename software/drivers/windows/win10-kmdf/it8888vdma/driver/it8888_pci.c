#include "it8888.h"

/* The config values (command bits, default init, DDMA bases, bridge I/O
   window) live in software/core (hw/it8888_cfg.c, compiled into this file),
   shared with dftfdc and the DOS tool.  This file keeps the config cycles,
   the locking, the timing and the trace. */
#include "../../../../../core/hw/it8888_cfg.c"

static NTSTATUS WidthToSize(UCHAR width, ULONG *size)
{
  if (width == 1 || width == 2 || width == 4)
  {
    *size = width;
    return STATUS_SUCCESS;
  }
  return STATUS_INVALID_PARAMETER;
}

/*
 * ASM1083 config lock (2026-12-17, docs/isa8888/asm1083.md).
 *
 * Behind an ASMedia ASM1083/1085 PCIe-to-PCI bridge, once an ISA card has
 * answered an I/O cycle, the next config cycle on the IT8888's bus never
 * completes and the PC freezes (also a read of an empty device number).  A
 * dummy I/O, delayed transaction off, subtractive decode off and the bridge's
 * CRS bit do not help.  Behind the IT8893 the same cycle fails fast, which is
 * what the throw-away settle read covers.
 *
 * So, when the bridge above the IT8888 is an ASM1083/1085: just before the
 * first port access the driver copies the IT8888's 256 config bytes, and from
 * then on no config cycle goes to that bus.  Reads of the IT8888 are served
 * from the copy.  A write that would change nothing succeeds without a bus
 * cycle; any other write, and any access to another device on that bus, fails
 * with STATUS_INVALID_DEVICE_STATE (ERROR_BAD_COMMAND, 22).  The lock lasts until the driver
 * restarts, and the hardware state until the bus is reset (power-off).
 *
 * One device instance, and the B:D.F paths have no context: file-level state.
 */
static struct
{
  ULONG Mode;                /* IT8888_CFGLOCK_MODE_* */
  BOOLEAN BdfValid;
  UCHAR Bus, Dev, Fn;
  BOOLEAN Asm108x;           /* the bridge above is 1B21:1080 */
  BOOLEAN ParentValid;       /* the bridge above: where the bus reset is written */
  UCHAR PBus, PDev, PFn;
  volatile BOOLEAN Locked;
  BOOLEAN ShadowValid;
  ULONG Shadow[64];
  ULONG Served, Refused, Skipped;
} g_CfgLock = { IT8888_CFGLOCK_MODE_AUTO };

/* Root cause, found later the same day: the freeze follows a cycle through an
   IT8888 I/O window (58h-6Ch) set to fast DEVSEL decode, with or without a
   card answering.  The same cycle through a slow-decode window leaves config
   space, other device numbers and the DDMA registers working.  So behind an
   ASM1083/1085 the driver writes every enabled fast window as slow
   (CfgSlowDecode), and "auto" no longer closes the lock: it is kept for
   cfglock=on. */
static BOOLEAN CfgLockWanted(VOID)
{
  return g_CfgLock.Mode == IT8888_CFGLOCK_MODE_ON;
}

/* I/O window registers 58h-6Ch: bit 31 enable, bits 30:29 DEVSEL speed
   (0 subtractive, 1 slow, 2 medium, 3 fast).  Returns the value to write. */
static ULONG g_SlowDecodeCount;
static ULONG CfgSlowDecode(ULONG offset, UCHAR width, ULONG value)
{
  if (!g_CfgLock.Asm108x || offset < 0x58 || offset >= 0x70)
    return value;
  if (width == 4 && (value & 0xE0000000u) == 0xE0000000u)
  {
    g_SlowDecodeCount++;
    return (value & ~0x60000000u) | 0x20000000u;
  }
  if (width == 1 && (offset & 3) == 3 && (value & 0xE0u) == 0xE0u)
  {
    g_SlowDecodeCount++;
    return (value & ~0x60u) | 0x20u;
  }
  if (width == 2 && (offset & 3) == 2 && (value & 0xE000u) == 0xE000u)
  {
    g_SlowDecodeCount++;
    return (value & ~0x6000u) | 0x2000u;
  }
  return value;
}

BOOLEAN It8888CfgLocked(VOID) { return g_CfgLock.Locked; }

static ULONG CfgHalRead32(UCHAR bus, UCHAR dev, UCHAR fn, UCHAR off)
{
  PCI_SLOT_NUMBER slot;
  ULONG v = 0xFFFFFFFFu;
  RtlZeroMemory(&slot, sizeof(slot));
  slot.u.bits.DeviceNumber = dev;
  slot.u.bits.FunctionNumber = fn;
#pragma warning(push)
#pragma warning(disable:4996)
  if (HalGetBusDataByOffset(PCIConfiguration, bus, slot.u.AsULONG, &v, off, 4) != 4)
    v = 0xFFFFFFFFu;
#pragma warning(pop)
  return v;
}

/* PrepareHardware, before any port access: where the IT8888 is, and what the
   bridge above it is.  Config reads of buses above the IT8888's only. */
VOID It8888CfgLockDetect(PDEVICE_CONTEXT ctx)
{
  PDEVICE_OBJECT pdo = WdfDeviceWdmGetPhysicalDevice(ctx->Device);
  ULONG bus = 0, addr = 0, len = 0;
  ULONG b, d, f;

  g_CfgLock.Locked = FALSE;
  g_CfgLock.ShadowValid = FALSE;
  g_CfgLock.BdfValid = FALSE;
  g_CfgLock.Asm108x = FALSE;
  g_CfgLock.ParentValid = FALSE;
  g_CfgLock.Served = g_CfgLock.Refused = g_CfgLock.Skipped = 0;

  if (!NT_SUCCESS(IoGetDeviceProperty(pdo, DevicePropertyBusNumber, sizeof(bus), &bus, &len)) ||
      !NT_SUCCESS(IoGetDeviceProperty(pdo, DevicePropertyAddress, sizeof(addr), &addr, &len)) ||
      bus > 255)
  {
    It8888Trace(ctx, IT8888_TRACE_ERROR, 0xCF610000u, 0, 0);
    return;
  }
  g_CfgLock.Bus = (UCHAR)bus;
  g_CfgLock.Dev = (UCHAR)((addr >> 16) & 0x1F);
  g_CfgLock.Fn = (UCHAR)(addr & 7);
  g_CfgLock.BdfValid = TRUE;
  ctx->BusNumber = g_CfgLock.Bus;
  ctx->DeviceNumber = g_CfgLock.Dev;
  ctx->FunctionNumber = g_CfgLock.Fn;

  for (b = 0; b < bus; b++)
    for (d = 0; d < 32; d++)
      for (f = 0; f < 8; f++)
      {
        ULONG id = CfgHalRead32((UCHAR)b, (UCHAR)d, (UCHAR)f, 0x00);
        ULONG hdr;
        if (id == 0xFFFFFFFFu || id == 0)
        {
          if (f == 0) break;
          continue;
        }
        hdr = (CfgHalRead32((UCHAR)b, (UCHAR)d, (UCHAR)f, 0x0C) >> 16) & 0xFF;
        if ((hdr & 0x7F) == 1 &&
            ((CfgHalRead32((UCHAR)b, (UCHAR)d, (UCHAR)f, 0x18) >> 8) & 0xFF) == bus)
        {
          g_CfgLock.Asm108x = (id == 0x10801B21u);
          g_CfgLock.PBus = (UCHAR)b;
          g_CfgLock.PDev = (UCHAR)d;
          g_CfgLock.PFn = (UCHAR)f;
          g_CfgLock.ParentValid = TRUE;
          It8888Trace(ctx, IT8888_TRACE_INFO, 0xCF610001u, id, (b << 16) | (d << 8) | f);
          goto done;
        }
        if (f == 0 && !(hdr & 0x80)) break;
      }
done:
  return;
}

/* Before every port access.  The first one behind an ASM1083 takes the copy
   and closes config access.  Callable at <= DISPATCH_LEVEL. */
VOID It8888CfgLockArm(PDEVICE_CONTEXT ctx)
{
  ULONG done;
  if (g_CfgLock.Locked || !CfgLockWanted() || !ctx->BusInterfaceValid)
    return;
  RtlFillMemory(g_CfgLock.Shadow, sizeof(g_CfgLock.Shadow), 0xFF);
  done = ctx->BusInterface.GetBusData(ctx->BusInterface.Context, PCI_WHICHSPACE_CONFIG,
                                      g_CfgLock.Shadow, 0, sizeof(g_CfgLock.Shadow));
  g_CfgLock.ShadowValid =
      (done == sizeof(g_CfgLock.Shadow) && g_CfgLock.Shadow[0] == 0x88881283u);
  g_CfgLock.Locked = TRUE;
  It8888Trace(ctx, IT8888_TRACE_INFO, 0xCF610002u, g_CfgLock.Shadow[0], g_CfgLock.ShadowValid);
}

/*
 * D0Exit (shutdown, sleep, disable, driver update), PASSIVE_LEVEL.  When the
 * lock is closed, Windows' own config cycles to the IT8888 on the way down
 * would freeze the PC ("Shutting down" forever, 2026-12-17).  A secondary bus
 * reset of the bridge above clears that state (tested with it8888ctl: alive
 * answered in 0.021 ms afterwards).  The two writes go to the bridge itself.
 * The IT8888 is at power-on values afterwards and the ISA card has restarted.
 * Never on a bus-0 bridge (a root port or the chipset's PCI bridge).
 */
VOID It8888CfgLockBusReset(PDEVICE_CONTEXT ctx)
{
  PCI_SLOT_NUMBER slot;
  USHORT bc = 0, v;
  LARGE_INTEGER d;
  if (!g_CfgLock.Locked || !g_CfgLock.ParentValid || g_CfgLock.PBus == 0)
    return;
  RtlZeroMemory(&slot, sizeof(slot));
  slot.u.bits.DeviceNumber = g_CfgLock.PDev;
  slot.u.bits.FunctionNumber = g_CfgLock.PFn;
#pragma warning(push)
#pragma warning(disable:4996)
  if (HalGetBusDataByOffset(PCIConfiguration, g_CfgLock.PBus, slot.u.AsULONG, &bc, 0x3E, 2) != 2)
    bc = 0xFFFF;
  if (bc != 0xFFFF)
  {
    bc &= (USHORT)~0x0400u;            /* bit 10 is write-1-to-clear */
    v = (USHORT)(bc | 0x0040u);        /* secondary bus reset on */
    (VOID)HalSetBusDataByOffset(PCIConfiguration, g_CfgLock.PBus, slot.u.AsULONG, &v, 0x3E, 2);
    d.QuadPart = -100 * 10000ll;       /* 100 ms */
    KeDelayExecutionThread(KernelMode, FALSE, &d);
    v = (USHORT)(bc & ~0x0040u);       /* and off */
    (VOID)HalSetBusDataByOffset(PCIConfiguration, g_CfgLock.PBus, slot.u.AsULONG, &v, 0x3E, 2);
  }
#pragma warning(pop)
  if (bc == 0xFFFF)
  {
    It8888Trace(ctx, IT8888_TRACE_ERROR, 0xCF610003u, bc, 0);
    return;
  }
  d.QuadPart = -1000 * 10000ll;      /* 1 s before anything addresses the bus */
  KeDelayExecutionThread(KernelMode, FALSE, &d);
  g_CfgLock.Locked = FALSE;
  g_CfgLock.ShadowValid = FALSE;
  It8888Trace(ctx, IT8888_TRACE_INFO, 0xCF610004u, bc, 0);
}

static NTSTATUS CfgLockRead(ULONG offset, UCHAR width, PULONG value)
{
  ULONG v;
  if (!g_CfgLock.ShadowValid || offset + width > 256)
  {
    g_CfgLock.Refused++;
    return STATUS_INVALID_DEVICE_STATE;
  }
  v = g_CfgLock.Shadow[offset >> 2] >> ((offset & 3) * 8);
  if (width == 1) v &= 0xFF;
  else if (width == 2) v &= 0xFFFF;
  *value = v;
  g_CfgLock.Served++;
  return STATUS_SUCCESS;
}

static NTSTATUS CfgLockWrite(ULONG offset, UCHAR width, ULONG value)
{
  ULONG shift = (offset & 3) * 8;
  ULONG mask = (width == 4) ? 0xFFFFFFFFu : (((1u << (width * 8)) - 1u) << shift);
  if (g_CfgLock.ShadowValid && offset + width <= 256 &&
      ((g_CfgLock.Shadow[offset >> 2] ^ (value << shift)) & mask) == 0)
  {
    g_CfgLock.Skipped++;
    return STATUS_SUCCESS;     /* the register already holds this value */
  }
  g_CfgLock.Refused++;
  return STATUS_INVALID_DEVICE_STATE;
}

/* B:D.F paths: 0 = not affected, go on; otherwise the access is on the locked
   bus, and *own says whether it is the IT8888 itself. */
static BOOLEAN CfgLockCovers(UCHAR bus, UCHAR dev, UCHAR fn, BOOLEAN *own)
{
  if (!g_CfgLock.Locked || !g_CfgLock.BdfValid || bus != g_CfgLock.Bus)
    return FALSE;
  *own = (dev == g_CfgLock.Dev && fn == g_CfgLock.Fn);
  return TRUE;
}

VOID It8888CfgLockGet(PIT8888_SAFETY out)
{
  out->Reserved[0] = (g_CfgLock.Asm108x ? IT8888_CFGLOCK_ASM108X : 0u) |
                     (g_CfgLock.Locked ? IT8888_CFGLOCK_LOCKED : 0u) |
                     (g_CfgLock.ShadowValid ? IT8888_CFGLOCK_COPY_VALID : 0u) |
                     IT8888_CFGLOCK_PRESENT | IT8888_CFGLOCK_SLOW_DECODE | (g_CfgLock.Mode << 8) |
                     ((g_SlowDecodeCount > 0xFFFFu ? 0xFFFFu : g_SlowDecodeCount) << 16);
  out->Reserved[1] = g_CfgLock.Served;
  out->Reserved[2] = g_CfgLock.Refused;
  out->Reserved[3] = g_CfgLock.Skipped;
}

/* Mode OFF also opens a lock that is closed: for experiments only. */
NTSTATUS It8888CfgLockSetMode(ULONG mode)
{
  if (mode > IT8888_CFGLOCK_MODE_ON)
    return STATUS_INVALID_PARAMETER;
  g_CfgLock.Mode = mode;
  if (mode == IT8888_CFGLOCK_MODE_OFF)
    g_CfgLock.Locked = FALSE;
  return STATUS_SUCCESS;
}

/*
 * 2026-12-12 (it8888ctl ddma-precheck first-read / first-read2): after any I/O
 * cycle to the IT8888, the FIRST config cycle to it is lost: a read returns
 * all-ones, a write is silently dropped; time does not clear it, the next
 * config cycle works.  So every It8888PciRead/It8888PciWrite first does one
 * throw-away read of 00h (It8888PciReadRaw), unless the caller asks for the
 * raw access (IT8888_CFG_FLAG_RAW, used by diagnostics that look for exactly
 * this effect).
 */
NTSTATUS It8888PciReadRaw(PDEVICE_CONTEXT ctx, USHORT offset, UCHAR width,
                          PULONG value)
{
  ULONG size;
  NTSTATUS st = WidthToSize(width, &size);
  ULONG v = 0;
  if (!NT_SUCCESS(st))
    return st;
  if (!ctx->BusInterfaceValid)
    return STATUS_DEVICE_NOT_READY;
  if (It8888IsSlowLatched(ctx))
    return STATUS_IO_TIMEOUT;   /* Part E: the slow stop is latched */
  if (g_CfgLock.Locked)
  {
    st = CfgLockRead(offset, width, value);   /* no bus cycle */
    ctx->LastAccessUs = 0;
    It8888Trace(ctx, IT8888_TRACE_CFG_READ, offset | ((ULONG)width << 16) | 0x80000000u,
                NT_SUCCESS(st) ? *value : 0xFFFFFFFFu, (ULONGLONG)st);
    return st;
  }
  KIRQL old;
  LONGLONG t0 = It8888AccBegin(&old);
  ULONG done = ctx->BusInterface.GetBusData(
      ctx->BusInterface.Context, PCI_WHICHSPACE_CONFIG, &v, offset, size);
  (VOID)It8888AccEnd(ctx, t0, old, IT8888_ACC_CFG_READ, offset);
  if (done != size)
    return STATUS_UNSUCCESSFUL;
  if (width == 1)
    v &= 0xFF;
  else if (width == 2)
    v &= 0xFFFF;
  *value = v;
  It8888Trace(ctx, IT8888_TRACE_CFG_READ, offset | ((ULONG)width << 16), v, 0);
  return STATUS_SUCCESS;
}

NTSTATUS It8888PciWriteRaw(PDEVICE_CONTEXT ctx, USHORT offset, UCHAR width,
                           ULONG value)
{
  ULONG size;
  NTSTATUS st = WidthToSize(width, &size);
  if (!NT_SUCCESS(st))
    return st;
  if (!ctx->BusInterfaceValid)
    return STATUS_DEVICE_NOT_READY;
  if (It8888IsSlowLatched(ctx))
    return STATUS_IO_TIMEOUT;   /* Part E: the slow stop is latched */
  value = CfgSlowDecode(offset, width, value);   /* ASM1083: no fast I/O window */
  if (g_CfgLock.Locked)
  {
    st = CfgLockWrite(offset, width, value);  /* no bus cycle */
    It8888Trace(ctx, IT8888_TRACE_CFG_WRITE, offset | ((ULONG)width << 16) | 0x80000000u,
                value, (ULONGLONG)st);
    return st;
  }
  ULONG v = value;
  KIRQL old;
  LONGLONG t0 = It8888AccBegin(&old);
  ULONG done = ctx->BusInterface.SetBusData(
      ctx->BusInterface.Context, PCI_WHICHSPACE_CONFIG, &v, offset, size);
  (VOID)It8888AccEnd(ctx, t0, old, IT8888_ACC_CFG_WRITE, offset);
  if (done != size)
    return STATUS_UNSUCCESSFUL;
  It8888Trace(ctx, IT8888_TRACE_CFG_WRITE, offset | ((ULONG)width << 16), value,
              0);
  if (offset >= IT8888_CFG_CH01 && offset <= IT8888_CFG_CH67)
    It8888RefreshDdmaBases(ctx);
  return STATUS_SUCCESS;
}

static VOID It8888CfgSettle(PDEVICE_CONTEXT ctx)
{
  ULONG v = 0;
  (VOID)It8888PciReadRaw(ctx, 0x00, 4, &v);
}

NTSTATUS It8888PciRead(PDEVICE_CONTEXT ctx, USHORT offset, UCHAR width,
                       PULONG value)
{
  It8888CfgSettle(ctx);
  return It8888PciReadRaw(ctx, offset, width, value);
}

NTSTATUS It8888PciWrite(PDEVICE_CONTEXT ctx, USHORT offset, UCHAR width,
                        ULONG value)
{
  It8888CfgSettle(ctx);
  return It8888PciWriteRaw(ctx, offset, width, value);
}

NTSTATUS It8888EnableCommandBits(PDEVICE_CONTEXT ctx)
{
  ULONG cmd;
  USHORT newCmd;
  NTSTATUS st;
  st = It8888PciRead(ctx, ISA8888_PCI_CFG_COMMAND, 2, &cmd);
  if (!NT_SUCCESS(st))
    return st;
  if (!isa8888_cfg_command_enable((USHORT)cmd, &newCmd))
    return STATUS_DEVICE_NOT_READY;   /* never write all-ones back */
  return It8888PciWrite(ctx, ISA8888_PCI_CFG_COMMAND, 2, newCmd);
}

VOID It8888RefreshDdmaBases(PDEVICE_CONTEXT ctx)
{
  UCHAR ch;
  for (ch = 0; ch < 8; ch += 2)
  {
    ULONG v = 0;
    if (NT_SUCCESS(It8888PciRead(ctx, isa8888_cfg_ddma_reg(ch), 4, &v)))
    {
      ctx->DdmaBase[ch] = isa8888_cfg_ddma_base(v, ch);
      ctx->DdmaBase[ch + 1] = isa8888_cfg_ddma_base(v, (UCHAR)(ch + 1));
    }
  }
}

NTSTATUS It8888ApplyDefaultInit(PDEVICE_CONTEXT ctx)
{
  NTSTATUS st;
  WdfWaitLockAcquire(ctx->HwLock, NULL);
  st = It8888EnableCommandBits(ctx);
  if (!NT_SUCCESS(st))
    goto out;

  /* DDMA windows 40h-4Ch, then 50h and 54h (core: isa8888_cfg_default_init) */
  {
    isa8888_cfg_write w[ISA8888_CFG_DEFAULT_COUNT];
    int i, n = isa8888_cfg_default_init_at(w, g_It8888Alias);
    for (i = 0; i < n; ++i)
    {
      st = It8888PciWrite(ctx, w[i].offset, w[i].width, w[i].value);
      if (!NT_SUCCESS(st))
        goto out;
    }
  }
  /* ASM1083: a fast I/O window that is already there (power-on value, an
     older driver, another tool) becomes slow.  It8888PciWriteRaw changes the
     value; a window that is not enabled or not fast is left alone. */
  if (g_CfgLock.Asm108x)
  {
    USHORT off;
    for (off = 0x58; off < 0x70; off += 4)
    {
      ULONG v = 0;
      if (NT_SUCCESS(It8888PciRead(ctx, off, 4, &v)) && v != 0xFFFFFFFFu &&
          (v & 0xE0000000u) == 0xE0000000u)
        (VOID)It8888PciWrite(ctx, off, 4, v);
    }
  }
  It8888RefreshDdmaBases(ctx);
  It8888Trace(ctx, IT8888_TRACE_INFO, 0x200, 0x01FFF023, 0x8C003F3F); /* 50h, 54h as written */
out:
  WdfWaitLockRelease(ctx->HwLock);
  return st;
}

NTSTATUS It8888GetInfo(PDEVICE_CONTEXT ctx, PIT8888_INFO info)
{
  ULONG v = 0;
  RtlZeroMemory(info, sizeof(*info));
  info->VendorId = ctx->VendorId;
  info->DeviceId = ctx->DeviceId;
  info->RevisionId = ctx->RevisionId;
  info->Bus = ctx->BusNumber;
  info->Device = ctx->DeviceNumber;
  info->Function = ctx->FunctionNumber;
  info->Started = ctx->Started ? 1 : 0;
  It8888PciRead(ctx, 0x04, 4, &v);
  info->PciCommandStatus = v;
  info->LastPciStatus = v >> 16;
  It8888PciRead(ctx, IT8888_CFG_CH01, 4, &info->Cfg40);
  It8888PciRead(ctx, IT8888_CFG_CH23, 4, &info->Cfg44);
  It8888PciRead(ctx, IT8888_CFG_CH45, 4, &info->Cfg48);
  It8888PciRead(ctx, IT8888_CFG_CH67, 4, &info->Cfg4C);
  It8888PciRead(ctx, IT8888_CFG_50, 4, &info->Cfg50);
  It8888PciRead(ctx, IT8888_CFG_54, 4, &info->Cfg54);
  for (int i = 0; i < 8; i++)
    info->DdmaBase[i] = ctx->DdmaBase[i];
  info->DmaLogicalAddress = ctx->Dma.Logical.QuadPart;
  info->DmaSize = (ULONG)ctx->Dma.Size;
  info->IrqCount = ctx->IrqCount;
  return STATUS_SUCCESS;
}

NTSTATUS It8888ClearErrors(PDEVICE_CONTEXT ctx)
{
  // PCI status bits are write-1-to-clear in upper command/status word.
  ULONG cs = 0;
  NTSTATUS st;
  st = It8888PciRead(ctx, 0x04, 4, &cs);
  if (!NT_SUCCESS(st))
    return st;
  if (cs == 0xFFFFFFFFu)
    return STATUS_DEVICE_NOT_READY;   /* never write all-ones back */
  ULONG clear = cs | 0xFFFF0000u;
  st = It8888PciWrite(ctx, 0x04, 4, clear);
  It8888Trace(ctx, IT8888_TRACE_INFO, 0x201, cs, clear);
  return st;
}

NTSTATUS It8888PciDumpCfgBdf(PIT8888_PCI_CFG_DUMP dump)
{
    if (dump->Device > 31 || dump->Function > 7)
        return STATUS_INVALID_PARAMETER;

    PCI_SLOT_NUMBER slot;
    RtlZeroMemory(&slot, sizeof(slot));
    slot.u.bits.DeviceNumber = dump->Device;
    slot.u.bits.FunctionNumber = dump->Function;

    RtlZeroMemory(dump->Data, sizeof(dump->Data));
    dump->BytesRead = 0;
    dump->Status = 0;

    {
        BOOLEAN own = FALSE;
        if (CfgLockCovers(dump->Bus, dump->Device, dump->Function, &own)) {
            if (!own || !g_CfgLock.ShadowValid) {
                g_CfgLock.Refused++;
                dump->Status = 2;
                return STATUS_INVALID_DEVICE_STATE;
            }
            C_ASSERT(sizeof(dump->Data) <= sizeof(g_CfgLock.Shadow));
            RtlCopyMemory(dump->Data, g_CfgLock.Shadow, sizeof(dump->Data));
            dump->BytesRead = sizeof(dump->Data);
            g_CfgLock.Served++;
            return STATUS_SUCCESS;
        }
    }

#pragma warning(push)
#pragma warning(disable:4996)
    ULONG got = HalGetBusDataByOffset(PCIConfiguration,
                                      dump->Bus,
                                      slot.u.AsULONG,
                                      dump->Data,
                                      0,
                                      sizeof(dump->Data));
#pragma warning(pop)

    dump->BytesRead = got;

    if (got == 0) {
        dump->Status = 1;
        return STATUS_NOT_FOUND;
    }

    return STATUS_SUCCESS;
}

static NTSTATUS It8888PciMakeSlot(UCHAR device, UCHAR function, PPCI_SLOT_NUMBER slot)
{
    if (device > 31 || function > 7) return STATUS_INVALID_PARAMETER;
    RtlZeroMemory(slot, sizeof(*slot));
    slot->u.bits.DeviceNumber = device;
    slot->u.bits.FunctionNumber = function;
    return STATUS_SUCCESS;
}


static ULONG It8888PciCfgAddress(UCHAR bus, UCHAR device, UCHAR function, UCHAR offset)
{
    return 0x80000000u |
           ((ULONG)bus << 16) |
           ((ULONG)device << 11) |
           ((ULONG)function << 8) |
           ((ULONG)offset & 0xFCu);
}

static ULONG It8888PciCfgRawRead(UCHAR bus, UCHAR device, UCHAR function, UCHAR offset, UCHAR width)
{
    ULONG address = It8888PciCfgAddress(bus, device, function, offset);
    UCHAR shift = (UCHAR)((offset & 3u) * 8u);
    ULONG dwordValue;

    WRITE_PORT_ULONG((PULONG)(ULONG_PTR)0xCF8, address);
    dwordValue = READ_PORT_ULONG((PULONG)(ULONG_PTR)0xCFC);

    if (width == 1)
        return (dwordValue >> shift) & 0xFFu;
    if (width == 2)
        return (dwordValue >> shift) & 0xFFFFu;
    return dwordValue;
}

static VOID It8888PciCfgRawWrite(UCHAR bus, UCHAR device, UCHAR function, UCHAR offset, UCHAR width, ULONG value)
{
    ULONG address = It8888PciCfgAddress(bus, device, function, offset);
    UCHAR shift = (UCHAR)((offset & 3u) * 8u);
    ULONG dwordValue;
    ULONG mask;

    WRITE_PORT_ULONG((PULONG)(ULONG_PTR)0xCF8, address);
    dwordValue = READ_PORT_ULONG((PULONG)(ULONG_PTR)0xCFC);

    if (width == 1) {
        mask = 0xFFu << shift;
        dwordValue = (dwordValue & ~mask) | ((value & 0xFFu) << shift);
    } else if (width == 2) {
        mask = 0xFFFFu << shift;
        dwordValue = (dwordValue & ~mask) | ((value & 0xFFFFu) << shift);
    } else {
        dwordValue = value;
    }

    WRITE_PORT_ULONG((PULONG)(ULONG_PTR)0xCF8, address);
    WRITE_PORT_ULONG((PULONG)(ULONG_PTR)0xCFC, dwordValue);
}
NTSTATUS It8888PciCfgRwBdf(PIT8888_PCI_CFG_RW rw)
{
    if (rw->Device > 31 || rw->Function > 7)
        return STATUS_INVALID_PARAMETER;

    if (!(rw->Width == 1 || rw->Width == 2 || rw->Width == 4))
        return STATUS_INVALID_PARAMETER;

    if ((ULONG)rw->Offset + rw->Width > 256)
        return STATUS_INVALID_PARAMETER;

    if ((rw->Width == 2 && (rw->Offset & 1)) || (rw->Width == 4 && (rw->Offset & 3)))
        return STATUS_INVALID_PARAMETER;

    if (rw->Write && g_CfgLock.BdfValid && rw->Bus == g_CfgLock.Bus &&
        rw->Device == g_CfgLock.Dev && rw->Function == g_CfgLock.Fn)
        rw->Value = CfgSlowDecode(rw->Offset, rw->Width, rw->Value);   /* ASM1083: no fast I/O window */

    {
        BOOLEAN own = FALSE;
        if (CfgLockCovers(rw->Bus, rw->Device, rw->Function, &own)) {
            NTSTATUS lst;
            if (!own) {
                g_CfgLock.Refused++;
                return STATUS_INVALID_DEVICE_STATE;
            }
            lst = rw->Write ? CfgLockWrite(rw->Offset, rw->Width, rw->Value)
                            : CfgLockRead(rw->Offset, rw->Width, &rw->Value);
            if (NT_SUCCESS(lst)) {
                rw->Bytes = rw->Width;
                rw->Status = 0x10CCu;   /* answered from the copy, no bus cycle */
            }
            return lst;
        }
    }

    /* see It8888PciRead: one throw-away read of the same device first */
    if (!(rw->Reserved[0] & IT8888_CFG_FLAG_RAW))
        (VOID)It8888PciCfgRawRead(rw->Bus, rw->Device, rw->Function, 0x00, 4);

    if (rw->Write) {
        It8888PciCfgRawWrite(rw->Bus, rw->Device, rw->Function, rw->Offset, rw->Width, rw->Value);
    } else {
        rw->Value = It8888PciCfgRawRead(rw->Bus, rw->Device, rw->Function, rw->Offset, rw->Width);
        if (rw->Width == 1)
            rw->Value &= 0xFFu;
        else if (rw->Width == 2)
            rw->Value &= 0xFFFFu;
    }

    rw->Bytes = rw->Width;
    rw->Status = 0xCF8;
    return STATUS_SUCCESS;
}

static NTSTATUS It8888PciCfgReadSimple(UCHAR bus, UCHAR dev, UCHAR fn, UCHAR off, UCHAR width, PULONG value)
{
    IT8888_PCI_CFG_RW rw; RtlZeroMemory(&rw, sizeof(rw));
    rw.Bus=bus; rw.Device=dev; rw.Function=fn; rw.Offset=off; rw.Width=width;
    NTSTATUS st = It8888PciCfgRwBdf(&rw);
    if (NT_SUCCESS(st)) *value = rw.Value;
    return st;
}

static NTSTATUS It8888PciCfgWriteSimple(UCHAR bus, UCHAR dev, UCHAR fn, UCHAR off, UCHAR width, ULONG value)
{
    IT8888_PCI_CFG_RW rw; RtlZeroMemory(&rw, sizeof(rw));
    rw.Bus=bus; rw.Device=dev; rw.Function=fn; rw.Offset=off; rw.Width=width; rw.Write=1; rw.Value=value;
    return It8888PciCfgRwBdf(&rw);
}

NTSTATUS It8888BridgeSetIoWindow(PIT8888_BRIDGE_IOWIN win)
{
    ULONG oldCmd = 0;
    ULONG oldBase = 0;
    ULONG oldLimit = 0;
    ULONG oldBaseUpper = 0;
    ULONG oldLimitUpper = 0;

    isa8888_iowin plan;
    UCHAR i;

    if (!isa8888_cfg_iowin_valid(win->Base, win->Limit))
        return STATUS_INVALID_PARAMETER;

    {
        BOOLEAN own = FALSE;
        if (CfgLockCovers(win->Bus, win->Device, win->Function, &own)) {
            g_CfgLock.Refused++;
            return STATUS_INVALID_DEVICE_STATE;
        }
    }

    (VOID)It8888PciCfgRawRead(win->Bus, win->Device, win->Function, 0x00, 4);  /* see It8888PciRead */
    oldCmd        = It8888PciCfgRawRead(win->Bus, win->Device, win->Function, 0x04, 2);
    oldBase       = It8888PciCfgRawRead(win->Bus, win->Device, win->Function, 0x1C, 1);
    oldLimit      = It8888PciCfgRawRead(win->Bus, win->Device, win->Function, 0x1D, 1);
    oldBaseUpper  = It8888PciCfgRawRead(win->Bus, win->Device, win->Function, 0x30, 2);
    oldLimitUpper = It8888PciCfgRawRead(win->Bus, win->Device, win->Function, 0x32, 2);

    win->OldCommand = (USHORT)oldCmd;
    win->OldIoBase = (UCHAR)oldBase;
    win->OldIoLimit = (UCHAR)oldLimit;
    win->OldIoBaseUpper = (USHORT)oldBaseUpper;
    win->OldIoLimitUpper = (USHORT)oldLimitUpper;

    /* I/O forwarding off, upper halves, base/limit, I/O forwarding on.
       For 0x8000-0x8FFF: 0x1C = 0x80, 0x1D = 0x80, 0x30 = 0, 0x32 = 0,
       command |= 0x0001. */
    (VOID)isa8888_cfg_bridge_iowin(&plan, win->Base, win->Limit, win->OldCommand,
                                   ISA8888_IOWIN_ORDER_SAFE);
    win->NewIoBase = plan.io_base;
    win->NewIoLimit = plan.io_limit;
    win->NewIoBaseUpper = plan.io_base_upper;
    win->NewIoLimitUpper = plan.io_limit_upper;
    win->NewCommand = plan.new_command;
    for (i = 0; i < plan.count; ++i)
        It8888PciCfgRawWrite(win->Bus, win->Device, win->Function,
                             plan.w[i].offset, plan.w[i].width, plan.w[i].value);

    win->Status = 0xCF8;
    return STATUS_SUCCESS;
}

