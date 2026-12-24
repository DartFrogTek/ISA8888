#include "it8888.h"

/* 2026-12-14: per-handle context (the opener's process id, for GET_STATE). */
typedef struct _IT8888_FILE_CONTEXT
{
  ULONG Pid;
} IT8888_FILE_CONTEXT, *PIT8888_FILE_CONTEXT;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(IT8888_FILE_CONTEXT, It8888FileGetContext)

/* 2026-12-14 (floppy, IT8888_SAFE_CHANNEL_ALLOW): which DDMA channels may be
   unmasked.  DWORD "ChannelAllowMask" in the device's hardware key
   (HKLM\SYSTEM\CurrentControlSet\Enum\<instance>\Device Parameters), read
   once here; missing or unreadable: IT8888_DDMA_CHANNEL_ALLOW.  Bit 4 (the
   cascade) and bits above 7 are dropped.  No hardware access. */
static VOID It8888ReadChannelAllowMask(PDEVICE_CONTEXT ctx)
{
  WDFKEY key = NULL;
  ULONG v = 0;
  UNICODE_STRING name;
  RtlInitUnicodeString(&name, L"ChannelAllowMask");
  ctx->ChannelAllowMask = IT8888_DDMA_CHANNEL_ALLOW;
  if (NT_SUCCESS(WdfDeviceOpenRegistryKey(ctx->Device, PLUGPLAY_REGKEY_DEVICE, KEY_READ,
                                          WDF_NO_OBJECT_ATTRIBUTES, &key))) {
    if (NT_SUCCESS(WdfRegistryQueryULong(key, &name, &v)))
      ctx->ChannelAllowMask = v & 0xEFu;
    WdfRegistryClose(key);
  }
  It8888Trace(ctx, IT8888_TRACE_INFO, 0xA110, ctx->ChannelAllowMask, v);
}

/* IOCTL_IT8888_SET_CHANNELS: the same mask while the driver runs.  The registry
   is written first, so a failed write changes nothing.  No hardware access. */
NTSTATUS It8888ChannelsSet(PDEVICE_CONTEXT ctx, PIT8888_CHANNELS io)
{
  ULONG old = ctx->ChannelAllowMask;
  if ((io->Mask & ~0xEFu) || (io->Flags & ~IT8888_CHANNELS_PERSIST))
    return STATUS_INVALID_PARAMETER;
  if (io->Flags & IT8888_CHANNELS_PERSIST) {
    WDFKEY key = NULL;
    UNICODE_STRING name;
    NTSTATUS st = WdfDeviceOpenRegistryKey(ctx->Device, PLUGPLAY_REGKEY_DEVICE, KEY_READ | KEY_WRITE,
                                           WDF_NO_OBJECT_ATTRIBUTES, &key);
    if (!NT_SUCCESS(st))
      return st;
    RtlInitUnicodeString(&name, L"ChannelAllowMask");
    st = WdfRegistryAssignULong(key, &name, io->Mask);
    WdfRegistryClose(key);
    if (!NT_SUCCESS(st))
      return st;
  }
  ctx->ChannelAllowMask = io->Mask;
  io->OldMask = old;
  io->Reserved = 0;
  It8888Trace(ctx, IT8888_TRACE_INFO, 0xA111, io->Mask, ((ULONGLONG)io->Flags << 32) | old);
  return STATUS_SUCCESS;
}

NTSTATUS It8888EvtDeviceAdd(WDFDRIVER Driver, PWDFDEVICE_INIT DeviceInit)
{
  UNREFERENCED_PARAMETER(Driver);
  NTSTATUS status;
  WDF_OBJECT_ATTRIBUTES attrs;
  WDFDEVICE device;
  PDEVICE_CONTEXT ctx;
  WDF_IO_QUEUE_CONFIG qcfg;
  WDF_INTERRUPT_CONFIG icfg; WDF_DMA_ENABLER_CONFIG dmacfg; WDF_PNPPOWER_EVENT_CALLBACKS pnp;
  WDF_FILEOBJECT_CONFIG fcfg;
  WDF_OBJECT_ATTRIBUTES fattrs;

  /* 2026-12-14: file callbacks for the single owner and the close record
     (IT8888_SAFE_SINGLE_OWNER / IT8888_SAFE_CLOSE).  Must be set before
     WdfDeviceCreate.  Create always succeeds: a second opener only learns it
     is not the owner when it calls a hardware IOCTL. */
  WDF_FILEOBJECT_CONFIG_INIT(&fcfg, It8888EvtFileCreate, WDF_NO_EVENT_CALLBACK, It8888EvtFileCleanup);
  WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&fattrs, IT8888_FILE_CONTEXT);
  WdfDeviceInitSetFileObjectConfig(DeviceInit, &fcfg, &fattrs);

  WdfDeviceInitSetDeviceType(DeviceInit, FILE_DEVICE_IT8888VDMA);
  WdfDeviceInitSetIoType(DeviceInit, WdfDeviceIoBuffered); WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp); pnp.EvtDevicePrepareHardware = It8888EvtPrepareHardware; pnp.EvtDeviceReleaseHardware = It8888EvtReleaseHardware; pnp.EvtDeviceD0Entry = It8888EvtD0Entry; pnp.EvtDeviceD0Exit = It8888EvtD0Exit; WdfDeviceInitSetPnpPowerEventCallbacks(DeviceInit, &pnp); WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&attrs, DEVICE_CONTEXT);
  attrs.EvtCleanupCallback = It8888EvtDeviceCleanup;   /* out of the card table */
  status = WdfDeviceCreate(&DeviceInit, &attrs, &device);
  if (!NT_SUCCESS(status))
    return status;

  ctx = DeviceGetContext(device);
  RtlZeroMemory(ctx, sizeof(*ctx));
  ctx->Device = device;
  ctx->VendorId = IT8888_VENDOR_ID_DEFAULT;
  ctx->DeviceId = IT8888_DEVICE_ID_DEFAULT;
  ctx->CfgLock.Mode = IT8888_CFGLOCK_MODE_AUTO;
  KeInitializeEvent(&ctx->IrqEvent, NotificationEvent, FALSE);

  WDF_OBJECT_ATTRIBUTES lockAttrs;
  WDF_OBJECT_ATTRIBUTES_INIT(&lockAttrs);
  lockAttrs.ParentObject = device;
  status = WdfWaitLockCreate(&lockAttrs, &ctx->HwLock);
  if (!NT_SUCCESS(status))
    return status;

  WDF_OBJECT_ATTRIBUTES_INIT(&lockAttrs);
  lockAttrs.ParentObject = device;
  status = WdfSpinLockCreate(&lockAttrs, &ctx->OwnerLock);
  if (!NT_SUCCESS(status))
    return status;

  status = It8888AspmInit(ctx);
  if (!NT_SUCCESS(status))
    return status;

  It8888TraceInit(ctx);
  It8888SafetyInit(ctx);  /* Part E: modes to their defaults */
  It8888ReadChannelAllowMask(ctx);   /* 2026-12-14: registry, else the build default */
  Vdma8237Reset(ctx);

  status = It8888CardAdd(ctx);   /* its number, device name and alias block */
  if (!NT_SUCCESS(status))
    return status;

  WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&qcfg, WdfIoQueueDispatchSequential);
  qcfg.EvtIoDeviceControl = It8888EvtIoDeviceControl;
  status =
      WdfIoQueueCreate(device, &qcfg, WDF_NO_OBJECT_ATTRIBUTES, &ctx->Queue);
  if (!NT_SUCCESS(status))
    return status;

#if IT8888_SAFE_WAITIRQ_PARALLEL
  /* WAIT_IRQ is forwarded here, so a long wait no longer holds the sequential
     queue (every other IOCTL used to wait behind it). */
  {
    WDF_IO_QUEUE_CONFIG wcfg;
    WDF_IO_QUEUE_CONFIG_INIT(&wcfg, WdfIoQueueDispatchParallel);
    wcfg.EvtIoDeviceControl = It8888EvtIoWaitIrq;
    status = WdfIoQueueCreate(device, &wcfg, WDF_NO_OBJECT_ATTRIBUTES, &ctx->WaitQueue);
    if (!NT_SUCCESS(status))
      return status;
  }
#endif

  WDF_DMA_ENABLER_CONFIG_INIT(
      &dmacfg, WdfDmaProfilePacket64,
      0x1000000); // 16MB max transfer cap for diagnostics
  status = WdfDmaEnablerCreate(device, &dmacfg, WDF_NO_OBJECT_ATTRIBUTES,
                               &ctx->DmaEnabler);
  if (!NT_SUCCESS(status))
  {
    // Keep driver usable for cfg/PIO even if DMA enabler fails; dma-alloc will
    // report failure.
    ctx->DmaEnabler = NULL;
    It8888Trace(ctx, IT8888_TRACE_ERROR, 0xD001, (ULONGLONG)status, 0);
  }

  WDF_INTERRUPT_CONFIG_INIT(&icfg, It8888EvtInterruptIsr,
                            It8888EvtInterruptDpc);
  status = WdfInterruptCreate(device, &icfg, WDF_NO_OBJECT_ATTRIBUTES,
                              &ctx->Interrupt);
  if (!NT_SUCCESS(status))
  {
    ctx->Interrupt = NULL;
    It8888Trace(ctx, IT8888_TRACE_ERROR, 0xD002, (ULONGLONG)status, 0);
    status =
        STATUS_SUCCESS; // IRQ can be added later; keep diagnostic driver alive.
  }

  return status;
}

NTSTATUS It8888EvtPrepareHardware(WDFDEVICE Device, WDFCMRESLIST Raw,
                                  WDFCMRESLIST Translated)
{
  UNREFERENCED_PARAMETER(Raw);
  UNREFERENCED_PARAMETER(Translated);
  PDEVICE_CONTEXT ctx = DeviceGetContext(Device);
  NTSTATUS status;
  ULONG val;

  status = WdfFdoQueryForInterface(Device, &GUID_BUS_INTERFACE_STANDARD,
                                   (PINTERFACE)&ctx->BusInterface,
                                   sizeof(BUS_INTERFACE_STANDARD), 1, NULL);
  if (NT_SUCCESS(status))
  {
    ctx->BusInterfaceValid = TRUE;
    It8888Trace(ctx, IT8888_TRACE_INFO, 0x100, 1, 0);
  }
  else
  {
    ctx->BusInterfaceValid = FALSE;
    It8888Trace(ctx, IT8888_TRACE_ERROR, 0x100, (ULONGLONG)status, 0);
    return status;
  }

  It8888CfgLockDetect(ctx);   /* before any port access; also fills bus/device/function */
  It8888AspmDetect(ctx);      /* the root port and its ASPM bits: reads only */
  It8888PciRead(ctx, 0x00, 2, &val);
  ctx->VendorId = (USHORT)val;
  It8888PciRead(ctx, 0x02, 2, &val);
  ctx->DeviceId = (USHORT)val;
  It8888PciRead(ctx, 0x08, 1, &val);
  ctx->RevisionId = (UCHAR)val;
  ctx->Started = TRUE;
  It8888RefreshDdmaBases(ctx);
  It8888EnableCommandBits(ctx);
  It8888Trace(ctx, IT8888_TRACE_INFO, 0x101,
              ((ULONGLONG)ctx->DeviceId << 16) | ctx->VendorId,
              ctx->RevisionId);
  It8888RecoverPrepare(ctx);  /* reads only: the bridge while it is healthy */
  ctx->LeftD0 = FALSE;
  return STATUS_SUCCESS;
}

NTSTATUS It8888EvtD0Entry(WDFDEVICE Device, WDF_POWER_DEVICE_STATE PreviousState)
{
  PDEVICE_CONTEXT ctx = DeviceGetContext(Device);
  /* Back from sleep, hibernation or a Fast Startup shutdown: PrepareHardware
     does not run again, and the slot has been without power.  The IT8888 is at
     power-on values and the bridges have lost the port and memory windows, but
     every program and script believes in the setup of this boot.  No bus cycle
     here: the IOCTLs refuse until a recovery or a real restart. */
  if (ctx->LeftD0) {
    ctx->LeftD0 = FALSE;
    ctx->PowerLost = TRUE;
    ctx->PowerLostCount++;
    ctx->Ddma.Armed = 0;      /* a channel that was live went with the power */
    It8888Trace(ctx, IT8888_TRACE_ERROR, 0x90E10057u, PreviousState, ctx->PowerLostCount);
  }
  It8888AspmPowerUp(ctx);
  return STATUS_SUCCESS;
}

/* Leaving D0 for any reason: put the root port's ASPM back if automatic mode
   holds it off (aspm.c), and get the bus behind an ASM1083 out of the state
   in which the next config cycle freezes the PC (it8888_pci.c). */
NTSTATUS It8888EvtD0Exit(WDFDEVICE Device, WDF_POWER_DEVICE_STATE TargetState)
{
  UNREFERENCED_PARAMETER(TargetState);
  DeviceGetContext(Device)->LeftD0 = TRUE;
  It8888AspmPowerDown(DeviceGetContext(Device));
  It8888CfgLockBusReset(DeviceGetContext(Device));
  return STATUS_SUCCESS;
}

NTSTATUS It8888EvtReleaseHardware(WDFDEVICE Device, WDFCMRESLIST Translated)
{
  UNREFERENCED_PARAMETER(Translated);
  PDEVICE_CONTEXT ctx = DeviceGetContext(Device);
  It8888DmaFree(ctx);
  It8888MemUnmap(ctx);
  if (ctx->BusInterfaceValid && ctx->BusInterface.InterfaceDereference)
  {
    ctx->BusInterface.InterfaceDereference(ctx->BusInterface.Context);
  }
  ctx->BusInterfaceValid = FALSE;
  ctx->Started = FALSE;
  return STATUS_SUCCESS;
}

BOOLEAN It8888EvtInterruptIsr(WDFINTERRUPT Interrupt, ULONG MessageID)
{
  PDEVICE_CONTEXT ctx = DeviceGetContext(WdfInterruptGetDevice(Interrupt));
  /*
   * DIRQL: only counters and the DPC request live here.  KeSetEvent and the
   * trace ring (WDF spinlock) require <= DISPATCH_LEVEL, so they moved to the
   * DPC.  The ISR still claims the interrupt unconditionally; on a shared
   * INTx line that must be revisited before relying on IRQ delivery.
   */
  InterlockedIncrement(&ctx->IrqPending);
  ctx->IrqCount++;
  ctx->LastIrqVector = MessageID;
  ctx->LastIrqStatus = 0;
  WdfInterruptQueueDpcForIsr(Interrupt);
  return TRUE;
}

VOID It8888EvtInterruptDpc(WDFINTERRUPT Interrupt, WDFOBJECT AssociatedObject)
{
  PDEVICE_CONTEXT ctx = DeviceGetContext(WdfInterruptGetDevice(Interrupt));
  UNREFERENCED_PARAMETER(AssociatedObject);

  It8888Trace(ctx, IT8888_TRACE_IRQ, ctx->IrqCount, ctx->LastIrqVector, 0);

  /*
   * An ISA IRQ while a DDMA channel is armed is, for every device we care
   * about (GF1 DMA-TC, SB DSP block done), the completion signal.  Tear the
   * channel down with posted writes BEFORE user mode gets the event and
   * starts touching the bridge, otherwise the next config/window read can
   * freeze the machine (see ddma.c).
   */
  /* IT8888_SAFE_DPC_ONESHOT (2026-12-14): not for AUTOINIT arms.  A looping
     channel raises an IRQ per block (SB) and must stay live; finishing it here
     would end the stream at its first block.  (No ISA IRQ reaches this driver
     on the rev 00 board, so neither path runs there today.) */
  if (ctx->Ddma.Armed
#if IT8888_SAFE_DPC_ONESHOT
      && !(ctx->Ddma.Flags & IT8888_DDMA_FLAG_AUTOINIT)
#endif
      ) {
    if (It8888DdmaFinishRaw(ctx))
      ctx->Ddma.AutoFinishCount++;
  }

  KeSetEvent(&ctx->IrqEvent, IO_NO_INCREMENT, FALSE);
}


/* ---- 2026-12-14: single owner, close record, state (FIX_PLACEMENT_AUDIT.md) ---- */

ULONG It8888SafeFeatures(VOID)
{
  return 0 | IT8888_FEATURE_CARDS | IT8888_FEATURE_ISA_MEMORY
#if IT8888_SAFE_SINGLE_OWNER
         | IT8888_FEATURE_SINGLE_OWNER
#endif
#if IT8888_SAFE_CLOSE
         | IT8888_FEATURE_CLOSE_SAFE
#endif
#if IT8888_SAFE_CHANNEL_ALLOW
         | IT8888_FEATURE_CHANNEL_ALLOW | IT8888_FEATURE_SET_CHANNELS
#endif
#if IT8888_SAFE_VDMA16_FIX
         | IT8888_FEATURE_VDMA16_FIX
#endif
#if IT8888_SAFE_DPC_ONESHOT
         | IT8888_FEATURE_DPC_ONESHOT
#endif
#if IT8888_SAFE_WAITIRQ_PARALLEL
         | IT8888_FEATURE_WAITIRQ_PARALLEL
#endif
#if IT8888_SAFE_NO_FREE_ARMED
         | IT8888_FEATURE_NO_FREE_ARMED
#endif
#if IT8888_SAFE_RULE6
         | IT8888_FEATURE_RULE6_WATCH
#endif
#if IT8888_SAFE_SLOW_LATCH
         | IT8888_FEATURE_SLOW_LATCH
#endif
#if IT8888_ASPM_AUTO
         | IT8888_FEATURE_ASPM_AUTO
#endif
      ;
}

VOID It8888EvtFileCreate(WDFDEVICE Device, WDFREQUEST Request, WDFFILEOBJECT FileObject)
{
  UNREFERENCED_PARAMETER(Device);
  PIT8888_FILE_CONTEXT fc = It8888FileGetContext(FileObject);
  fc->Pid = (ULONG)(ULONG_PTR)PsGetCurrentProcessId();
  WdfRequestComplete(Request, STATUS_SUCCESS);
}

/* Last handle of this file object closed: normal exit, kill or crash.  No
   hardware access here (see IT8888_SAFE_CLOSE in it8888.h). */
VOID It8888EvtFileCleanup(WDFFILEOBJECT FileObject)
{
  PDEVICE_CONTEXT ctx = DeviceGetContext(WdfFileObjectGetDevice(FileObject));
  PIT8888_FILE_CONTEXT fc = It8888FileGetContext(FileObject);
  BOOLEAN abandoned = FALSE;

  WdfSpinLockAcquire(ctx->OwnerLock);
#if IT8888_SAFE_CLOSE
  if (ctx->ArmedBy == FileObject && ctx->Ddma.Armed &&
      !(ctx->Ddma.Flags & IT8888_DDMA_FLAG_DRY_RUN)) {
    ctx->Abandoned = TRUE;
    ctx->AbandonedChannel = ctx->Ddma.Channel;
    ctx->AbandonedFlags = ctx->Ddma.Flags;
    ctx->AbandonedPid = fc->Pid;
    ctx->AbandonCount++;
    abandoned = TRUE;
  }
#endif
  if (ctx->ArmedBy == FileObject)
    ctx->ArmedBy = NULL;
  if (ctx->Owner == FileObject) {
    ctx->Owner = NULL;
    ctx->OwnerPid = 0;
  }
  WdfSpinLockRelease(ctx->OwnerLock);

  if (abandoned)
    It8888Trace(ctx, IT8888_TRACE_ERROR, 0xC105EA4Du, ctx->AbandonedChannel, fc->Pid);
}

VOID It8888GetState(PDEVICE_CONTEXT ctx, WDFFILEOBJECT caller, PIT8888_STATE st)
{
  RtlZeroMemory(st, sizeof(*st));
  st->Version = IT8888_STATE_VERSION;
  st->Features = It8888DdmaFeatures();
  WdfSpinLockAcquire(ctx->OwnerLock);
  if (ctx->Owner) {
    st->Flags |= IT8888_STATE_OWNED;
    st->OwnerProcessId = ctx->OwnerPid;
    if (ctx->Owner == caller)
      st->Flags |= IT8888_STATE_CALLER_IS_OWNER;
  }
  if (ctx->Ddma.Armed) {
    st->Flags |= IT8888_STATE_ARMED;
    st->ArmedChannel = ctx->Ddma.Channel;
    st->ArmedFlags = ctx->Ddma.Flags;
  }
  if (ctx->Abandoned) {
    st->Flags |= IT8888_STATE_ABANDONED;
    st->AbandonedChannel = ctx->AbandonedChannel;
    st->AbandonedFlags = ctx->AbandonedFlags;
    st->AbandonedProcessId = ctx->AbandonedPid;
  }
  st->AbandonCount = ctx->AbandonCount;
  if (It8888IsSlowLatched(ctx))
    st->Flags |= IT8888_STATE_SLOW_LATCHED;    /* Part E */
#if IT8888_SAFE_RULE6
  if (ctx->R6.pending)
    st->Flags |= IT8888_STATE_RULE6_PENDING;
#endif
#if IT8888_SAFE_CHANNEL_ALLOW
  st->ChannelAllowMask = ctx->ChannelAllowMask;
#else
  st->ChannelAllowMask = 0xEFu;   /* every channel but 4 */
#endif
  st->RefusedNotOwner = ctx->RefusedNotOwner;
  st->RefusedChannel = ctx->RefusedChannel;
  st->RefusedFreeArmed = ctx->RefusedFreeArmed;
  if (ctx->PowerLost)
    st->Flags |= IT8888_STATE_POWER_LOST;
  st->PowerLostCount = ctx->PowerLostCount;
  st->RefusedPowerLost = ctx->PowerRefused;
  st->RecoverCount = ctx->RecoverCount;
  WdfSpinLockRelease(ctx->OwnerLock);
}

/* Claims the hardware IOCTLs for this file object, or says another owns them.
   Called for every IOCTL that is not hardware-free. */
BOOLEAN It8888ClaimOwner(PDEVICE_CONTEXT ctx, WDFFILEOBJECT f)
{
#if IT8888_SAFE_SINGLE_OWNER
  BOOLEAN ok;
  if (!f)
    return TRUE;   /* no file object (kernel caller): not ours to police */
  WdfSpinLockAcquire(ctx->OwnerLock);
  if (!ctx->Owner) {
    ctx->Owner = f;
    ctx->OwnerPid = It8888FileGetContext(f)->Pid;
  }
  ok = (ctx->Owner == f);
  if (!ok)
    ctx->RefusedNotOwner++;
  WdfSpinLockRelease(ctx->OwnerLock);
  return ok;
#else
  UNREFERENCED_PARAMETER(ctx);
  UNREFERENCED_PARAMETER(f);
  return TRUE;
#endif
}
