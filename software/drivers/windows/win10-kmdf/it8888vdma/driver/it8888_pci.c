#include "it8888.h"

/* The config values (command bits, default init, DDMA bases, bridge I/O
   window) live in software/core (hw/it8888_cfg.c, compiled into this file),
   shared with dftfdc and the DOS tool.  This file keeps the config cycles,
   the locking, the timing and the trace. */
#include "../../../../../core/hw/it8888_cfg.c"
/* The bridge above the IT8888, ASM1083 detection and slow decode: core
   hw/pci_path.c, shared with it8888ctl and the DOS tool. */
#include "../../../../../core/hw/pci_path.c"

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
 * Every card has its own state (ctx->CfgLock).  The B:D.F paths look up the
 * card they address (cards.c).
 */

/* Root cause, found later the same day: the freeze follows a cycle through an
   IT8888 I/O window (58h-6Ch) set to fast DEVSEL decode, with or without a
   card answering.  The same cycle through a slow-decode window leaves config
   space, other device numbers and the DDMA registers working.  So behind an
   ASM1083/1085 the driver writes every enabled fast window as slow
   (CfgSlowDecode), and "auto" no longer closes the lock: it is kept for
   cfglock=on. */
static BOOLEAN CfgLockWanted(PDEVICE_CONTEXT ctx)
{
  return ctx->CfgLock.Mode == IT8888_CFGLOCK_MODE_ON;
}

/* I/O window registers 58h-6Ch and memory windows 70h-7Ch: bit 31 enable, bits 30:29 DEVSEL speed
   (0 subtractive, 1 slow, 2 medium, 3 fast).  Returns the value to write. */
static ULONG CfgSlowDecode(PDEVICE_CONTEXT ctx, ULONG offset, UCHAR width, ULONG value)
{
  int changed = 0;
  if (!ctx->CfgLock.Asm108x)
    return value;
  value = isa8888_path_slow_decode(offset, width, value, &changed);
  if (changed)
    ctx->CfgLock.SlowDecodeCount++;
  return value;
}

BOOLEAN It8888CfgLocked(PDEVICE_CONTEXT ctx) { return ctx->CfgLock.Locked; }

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

/* isa8888_cfg_read32_fn on the HAL (an absent device reads all ones) */
static int CfgHalRead(void *unused, uint8_t bus, uint8_t dev, uint8_t fn, uint8_t off, uint32_t *value)
{
  UNREFERENCED_PARAMETER(unused);
  *value = CfgHalRead32(bus, dev, fn, off);
  return 1;
}

/* PrepareHardware, before any port access: where the IT8888 is, and what the
   bridge above it is.  Config reads of buses above the IT8888's only. */
VOID It8888CfgLockDetect(PDEVICE_CONTEXT ctx)
{
  PDEVICE_OBJECT pdo = WdfDeviceWdmGetPhysicalDevice(ctx->Device);
  ULONG bus = 0, addr = 0, len = 0;
  BOOLEAN found;
  isa8888_pci_node parent;

  found = NT_SUCCESS(IoGetDeviceProperty(pdo, DevicePropertyBusNumber, sizeof(bus), &bus, &len)) &&
          NT_SUCCESS(IoGetDeviceProperty(pdo, DevicePropertyAddress, sizeof(addr), &addr, &len)) &&
          bus <= 255;

  It8888CardsLock();
  ctx->CfgLock.Locked = FALSE;
  ctx->CfgLock.ShadowValid = FALSE;
  ctx->CfgLock.BdfValid = FALSE;
  ctx->CfgLock.Asm108x = FALSE;
  ctx->CfgLock.ParentValid = FALSE;
  ctx->CfgLock.Served = ctx->CfgLock.Refused = ctx->CfgLock.Skipped = 0;

  if (!found)
  {
    It8888CardsUnlock();
    It8888Trace(ctx, IT8888_TRACE_ERROR, 0xCF610000u, 0, 0);
    return;
  }
  ctx->CfgLock.Bus = (UCHAR)bus;
  ctx->CfgLock.Dev = (UCHAR)((addr >> 16) & 0x1F);
  ctx->CfgLock.Fn = (UCHAR)(addr & 7);
  ctx->CfgLock.BdfValid = TRUE;
  ctx->BusNumber = ctx->CfgLock.Bus;
  ctx->DeviceNumber = ctx->CfgLock.Dev;
  ctx->FunctionNumber = ctx->CfgLock.Fn;

  if (bus > 0 && isa8888_path_find_parent(CfgHalRead, NULL, (uint8_t)bus, (uint8_t)(bus - 1), &parent))
  {
    ctx->CfgLock.Asm108x = isa8888_path_is_asm108x(parent.vendor, parent.device) ? TRUE : FALSE;
    ctx->CfgLock.PBus = parent.bus;
    ctx->CfgLock.PDev = parent.dev;
    ctx->CfgLock.PFn = parent.fn;
    ctx->CfgLock.PVendor = parent.vendor;
    ctx->CfgLock.PDevice = parent.device;
    ctx->CfgLock.ParentValid = TRUE;
    It8888Trace(ctx, IT8888_TRACE_INFO, 0xCF610001u, ((ULONG)parent.device << 16) | parent.vendor,
                ((ULONG)parent.bus << 16) | ((ULONG)parent.dev << 8) | parent.fn);
  }
  It8888CardsUnlock();
}

/* Before every port access.  The first one behind an ASM1083 takes the copy
   and closes config access.  Callable at <= DISPATCH_LEVEL. */
VOID It8888CfgLockArm(PDEVICE_CONTEXT ctx)
{
  ULONG done;
  if (ctx->CfgLock.Locked || !CfgLockWanted(ctx) || !ctx->BusInterfaceValid)
    return;
  RtlFillMemory(ctx->CfgLock.Shadow, sizeof(ctx->CfgLock.Shadow), 0xFF);
  done = ctx->BusInterface.GetBusData(ctx->BusInterface.Context, PCI_WHICHSPACE_CONFIG,
                                      ctx->CfgLock.Shadow, 0, sizeof(ctx->CfgLock.Shadow));
  ctx->CfgLock.ShadowValid =
      (done == sizeof(ctx->CfgLock.Shadow) && ctx->CfgLock.Shadow[0] == 0x88881283u);
  ctx->CfgLock.Locked = TRUE;
  It8888Trace(ctx, IT8888_TRACE_INFO, 0xCF610002u, ctx->CfgLock.Shadow[0], ctx->CfgLock.ShadowValid);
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
  if (!ctx->CfgLock.Locked || !ctx->CfgLock.ParentValid || ctx->CfgLock.PBus == 0)
    return;
  RtlZeroMemory(&slot, sizeof(slot));
  slot.u.bits.DeviceNumber = ctx->CfgLock.PDev;
  slot.u.bits.FunctionNumber = ctx->CfgLock.PFn;
#pragma warning(push)
#pragma warning(disable:4996)
  if (HalGetBusDataByOffset(PCIConfiguration, ctx->CfgLock.PBus, slot.u.AsULONG, &bc, 0x3E, 2) != 2)
    bc = 0xFFFF;
  if (bc != 0xFFFF)
  {
    bc &= (USHORT)~0x0400u;            /* bit 10 is write-1-to-clear */
    v = (USHORT)(bc | 0x0040u);        /* secondary bus reset on */
    (VOID)HalSetBusDataByOffset(PCIConfiguration, ctx->CfgLock.PBus, slot.u.AsULONG, &v, 0x3E, 2);
    d.QuadPart = -100 * 10000ll;       /* 100 ms */
    KeDelayExecutionThread(KernelMode, FALSE, &d);
    v = (USHORT)(bc & ~0x0040u);       /* and off */
    (VOID)HalSetBusDataByOffset(PCIConfiguration, ctx->CfgLock.PBus, slot.u.AsULONG, &v, 0x3E, 2);
  }
#pragma warning(pop)
  if (bc == 0xFFFF)
  {
    It8888Trace(ctx, IT8888_TRACE_ERROR, 0xCF610003u, bc, 0);
    return;
  }
  d.QuadPart = -1000 * 10000ll;      /* 1 s before anything addresses the bus */
  KeDelayExecutionThread(KernelMode, FALSE, &d);
  ctx->CfgLock.Locked = FALSE;
  ctx->CfgLock.ShadowValid = FALSE;
  It8888Trace(ctx, IT8888_TRACE_INFO, 0xCF610004u, bc, 0);
}

static NTSTATUS CfgLockRead(PDEVICE_CONTEXT ctx, ULONG offset, UCHAR width, PULONG value)
{
  ULONG v;
  if (!ctx->CfgLock.ShadowValid || offset + width > 256)
  {
    ctx->CfgLock.Refused++;
    return STATUS_INVALID_DEVICE_STATE;
  }
  v = ctx->CfgLock.Shadow[offset >> 2] >> ((offset & 3) * 8);
  if (width == 1) v &= 0xFF;
  else if (width == 2) v &= 0xFFFF;
  *value = v;
  ctx->CfgLock.Served++;
  return STATUS_SUCCESS;
}

static NTSTATUS CfgLockWrite(PDEVICE_CONTEXT ctx, ULONG offset, UCHAR width, ULONG value)
{
  ULONG shift = (offset & 3) * 8;
  ULONG mask = (width == 4) ? 0xFFFFFFFFu : (((1u << (width * 8)) - 1u) << shift);
  if (ctx->CfgLock.ShadowValid && offset + width <= 256 &&
      ((ctx->CfgLock.Shadow[offset >> 2] ^ (value << shift)) & mask) == 0)
  {
    ctx->CfgLock.Skipped++;
    return STATUS_SUCCESS;     /* the register already holds this value */
  }
  ctx->CfgLock.Refused++;
  return STATUS_INVALID_DEVICE_STATE;
}

/* B:D.F paths, with the card lock held.  FALSE = not affected, go on; otherwise
   the access is on the bus of *card, whose lock is closed, and *own says
   whether it is that IT8888 itself. */
static BOOLEAN CfgLockCovers(PDEVICE_CONTEXT ctx, UCHAR bus, UCHAR dev, UCHAR fn,
                             PDEVICE_CONTEXT *card, BOOLEAN *own)
{
  PDEVICE_CONTEXT c = It8888CardAt(bus, dev, fn);
  *own = (c != NULL);
  if (!c)
    c = It8888CardOnBus(ctx, bus);
  *card = c;
  return c && c->CfgLock.Locked;
}

/* A config cycle on another card's PCI bus would go past that card's owner and
   its rule 6 check.  With the card lock held. */
static BOOLEAN CfgForeignBus(PDEVICE_CONTEXT ctx, UCHAR bus)
{
  PDEVICE_CONTEXT c = It8888CardOnBus(ctx, bus);
  return c && c != ctx;
}

VOID It8888CfgLockGet(PDEVICE_CONTEXT ctx, PIT8888_SAFETY out)
{
  out->Reserved[0] = (ctx->CfgLock.Asm108x ? IT8888_CFGLOCK_ASM108X : 0u) |
                     (ctx->CfgLock.Locked ? IT8888_CFGLOCK_LOCKED : 0u) |
                     (ctx->CfgLock.ShadowValid ? IT8888_CFGLOCK_COPY_VALID : 0u) |
                     IT8888_CFGLOCK_PRESENT | IT8888_CFGLOCK_SLOW_DECODE | (ctx->CfgLock.Mode << 8) |
                     ((ctx->CfgLock.SlowDecodeCount > 0xFFFFu ? 0xFFFFu : ctx->CfgLock.SlowDecodeCount) << 16);
  out->Reserved[1] = ctx->CfgLock.Served;
  out->Reserved[2] = ctx->CfgLock.Refused;
  out->Reserved[3] = ctx->CfgLock.Skipped;
}

/* Mode OFF also opens a lock that is closed: for experiments only. */
NTSTATUS It8888CfgLockSetMode(PDEVICE_CONTEXT ctx, ULONG mode)
{
  if (mode > IT8888_CFGLOCK_MODE_ON)
    return STATUS_INVALID_PARAMETER;
  ctx->CfgLock.Mode = mode;
  if (mode == IT8888_CFGLOCK_MODE_OFF)
    ctx->CfgLock.Locked = FALSE;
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
  if (ctx->CfgLock.Locked)
  {
    st = CfgLockRead(ctx, offset, width, value);   /* no bus cycle */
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
  value = CfgSlowDecode(ctx, offset, width, value);   /* ASM1083: no fast I/O window */
  if (ctx->CfgLock.Locked)
  {
    st = CfgLockWrite(ctx, offset, width, value);  /* no bus cycle */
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
    int i, n = isa8888_cfg_default_init_at(w, ctx->Alias);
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
  if (ctx->CfgLock.Asm108x)
  {
    USHORT off;
    for (off = 0x58; off < 0x80; off += 4)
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

static NTSTATUS CfgDumpLocked(PDEVICE_CONTEXT ctx, PIT8888_PCI_CFG_DUMP dump)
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
        PDEVICE_CONTEXT card = NULL;
        if (CfgForeignBus(ctx, dump->Bus)) {
            dump->Status = 2;
            return STATUS_CONFLICTING_ADDRESSES;
        }
        if (CfgLockCovers(ctx, dump->Bus, dump->Device, dump->Function, &card, &own)) {
            if (!own || !card->CfgLock.ShadowValid) {
                card->CfgLock.Refused++;
                dump->Status = 2;
                return STATUS_INVALID_DEVICE_STATE;
            }
            C_ASSERT(sizeof(dump->Data) <= sizeof(card->CfgLock.Shadow));
            RtlCopyMemory(dump->Data, card->CfgLock.Shadow, sizeof(dump->Data));
            dump->BytesRead = sizeof(dump->Data);
            card->CfgLock.Served++;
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

NTSTATUS It8888PciDumpCfgBdf(PDEVICE_CONTEXT ctx, PIT8888_PCI_CFG_DUMP dump)
{
    NTSTATUS st;
    It8888CardsLock();
    st = CfgDumpLocked(ctx, dump);
    It8888CardsUnlock();
    return st;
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
/* With the card lock held: the CF8h/CFCh pair is not atomic, and two cards'
   queues run in parallel. */
static NTSTATUS CfgRwLocked(PDEVICE_CONTEXT ctx, PIT8888_PCI_CFG_RW rw)
{
    if (rw->Device > 31 || rw->Function > 7)
        return STATUS_INVALID_PARAMETER;

    if (!(rw->Width == 1 || rw->Width == 2 || rw->Width == 4))
        return STATUS_INVALID_PARAMETER;

    if ((ULONG)rw->Offset + rw->Width > 256)
        return STATUS_INVALID_PARAMETER;

    if ((rw->Width == 2 && (rw->Offset & 1)) || (rw->Width == 4 && (rw->Offset & 3)))
        return STATUS_INVALID_PARAMETER;

    {
        BOOLEAN own = FALSE;
        PDEVICE_CONTEXT card = NULL;
        BOOLEAN closed;
        if (CfgForeignBus(ctx, rw->Bus))
            return STATUS_CONFLICTING_ADDRESSES;
        closed = CfgLockCovers(ctx, rw->Bus, rw->Device, rw->Function, &card, &own);
        if (rw->Write && own)
            rw->Value = CfgSlowDecode(card, rw->Offset, rw->Width, rw->Value);   /* ASM1083: no fast I/O window */
        if (closed) {
            NTSTATUS lst;
            if (!own) {
                card->CfgLock.Refused++;
                return STATUS_INVALID_DEVICE_STATE;
            }
            lst = rw->Write ? CfgLockWrite(card, rw->Offset, rw->Width, rw->Value)
                            : CfgLockRead(card, rw->Offset, rw->Width, &rw->Value);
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

NTSTATUS It8888PciCfgRwBdf(PDEVICE_CONTEXT ctx, PIT8888_PCI_CFG_RW rw)
{
    NTSTATUS st;
    It8888CardsLock();
    st = CfgRwLocked(ctx, rw);
    It8888CardsUnlock();
    return st;
}

static NTSTATUS BridgeIoWindowLocked(PDEVICE_CONTEXT ctx, PIT8888_BRIDGE_IOWIN win)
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
        PDEVICE_CONTEXT card = NULL;
        if (CfgForeignBus(ctx, win->Bus) || !It8888CardIoWindowOk(ctx, win))
            return STATUS_CONFLICTING_ADDRESSES;   /* another card's bus or ports */
        if (CfgLockCovers(ctx, win->Bus, win->Device, win->Function, &card, &own)) {
            card->CfgLock.Refused++;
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

/* Does a bridge above this IT8888 (the one right above it, or the root port)
   pass memory at base..limit down?  Such an address leads to this slot only.
   Config reads of buses above the IT8888's. */
BOOLEAN It8888PathHoldsMem(PDEVICE_CONTEXT ctx, ULONG base, ULONG limit)
{
  BOOLEAN ok = FALSE;
  It8888CardsLock();
  if (ctx->CfgLock.ParentValid)
    ok = isa8888_path_passes_mem(CfgHalRead32(ctx->CfgLock.PBus, ctx->CfgLock.PDev, ctx->CfgLock.PFn, 0x04),
                                 CfgHalRead32(ctx->CfgLock.PBus, ctx->CfgLock.PDev, ctx->CfgLock.PFn, 0x20),
                                 base, limit) != 0;
  if (!ok && ctx->Aspm.Found)   /* the bridge below it may pass memory without a window (IT8893) */
    ok = isa8888_path_passes_mem(CfgHalRead32(ctx->Aspm.Bus, ctx->Aspm.Dev, ctx->Aspm.Fn, 0x04),
                                 CfgHalRead32(ctx->Aspm.Bus, ctx->Aspm.Dev, ctx->Aspm.Fn, 0x20),
                                 base, limit) != 0;
  It8888CardsUnlock();
  return ok;
}

NTSTATUS It8888BridgeSetIoWindow(PDEVICE_CONTEXT ctx, PIT8888_BRIDGE_IOWIN win)
{
    NTSTATUS st;
    It8888CardsLock();
    st = BridgeIoWindowLocked(ctx, win);
    It8888CardsUnlock();
    return st;
}
