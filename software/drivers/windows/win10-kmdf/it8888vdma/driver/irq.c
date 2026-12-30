#include "it8888.h"
#include <acpiioct.h>

/* ntifs.h has these two, and cannot follow ntddk.h */
NTKERNELAPI PDEVICE_OBJECT IoGetDeviceAttachmentBaseRef(PDEVICE_OBJECT DeviceObject);
NTKERNELAPI NTSTATUS IoEnumerateDeviceObjectList(PDRIVER_OBJECT DriverObject, PDEVICE_OBJECT *DeviceObjectList,
                                                 ULONG DeviceObjectListSize, PULONG ActualNumberDeviceObjects);

/*
 * A real hardware interrupt from the ISA cards (contract 6, 2026-12-25).
 *
 * The IT8888 has no PCI interrupt pin.  A small board on the card pulls the
 * slot's INTA# when an ISA card raises its IRQ.  Windows knows nothing of that
 * wire, so this file
 *   1. finds the interrupt number in the PC's ACPI tables (IRQ_FIND),
 *   2. gets that interrupt from Windows with a second device, ROOT\IT8888IRQ,
 *   3. connects it for a card only between IRQ_ARM and IRQ_DISARM.
 *
 * Why a second device: asked by the PCI device itself, Windows 10 refused (M93p,
 * 2026-12-25), though nobody had that number.  Most likely it looks up a PCI
 * device's own interrupt pin, and this one has none.  ROOT\IT8888IRQ is not a
 * PCI device: it asks like an old non-PCI card.  `it8888ctl irq on` makes it
 * and `irq off` removes it.  It has no hardware and does nothing else.
 *
 * The line is level triggered and may be shared with another device: a handler
 * that cannot make its card let go hangs the PC.  So the caller of IRQ_ARM says
 * how to ask the card, how to acknowledge it and how to switch its interrupt
 * off, and the handler uses the last one by itself when the line stays active.
 *
 * Generic mode (contract 7) needs none of that and never touches the card.  The
 * handler runs at PASSIVE_LEVEL (Windows 8 and later): Windows keeps a level
 * triggered line switched off until such a handler returns, and this one
 * returns when the caller says IRQ_RESUME.  Made for a guest's own card driver.
 *
 * Asking for the interrupt can go wrong in Windows itself, at a point where the
 * driver is not running.  The registry value InterruptState is therefore set to
 * TRYING, and written to the disk, before each request, and back to ON when the
 * device has started.  A start that finds TRYING does not ask again.
 */
#include "../../../../../core/include/isa8888/irq_route.h"
#include "../../../../../core/hw/irq_route.c"

#define PRT_BUFFER 16384u
#define STORM_CALLS 20000u        /* calls in a row that were not for our card... */
#define STORM_US    1000000LL     /* ...within this time: somebody holds the line */
#define STUCK_CALLS 1000u         /* acknowledged, and still active */

static VOID IrqDisconnect(PDEVICE_CONTEXT ctx, BOOLEAN touchCard);
static BOOLEAN IrqMayTouch(PDEVICE_CONTEXT ctx);

/* What ROOT\IT8888IRQ has.  g_Lock (PASSIVE_LEVEL) covers it, and every connect
   and disconnect. */
static struct
{
  WDFDEVICE Device;               /* NULL = not there */
  ULONG State, Gsi, Bus;          /* the registry's, as this start found and left them */
  BOOLEAN Asked;                  /* this start added the interrupt to the requirements */
  BOOLEAN Have;                   /* and Windows gave it: the fields below */
  NTSTATUS AskStatus;
  KIRQL Irql;
  USHORT Group;
  ULONG Vector, RawVector;
  KAFFINITY Affinity;
  volatile UCHAR *Apic;           /* the I/O APIC's registers, NULL = not used */
} g_Irq;
static KEVENT g_Lock;
static PDEVICE_CONTEXT g_Armed[IT8888_MAX_CARDS];

VOID It8888IrqGlobalInit(VOID) { KeInitializeEvent(&g_Lock, SynchronizationEvent, TRUE); }

static VOID IrqLock(VOID)
{
  KeEnterCriticalRegion();
  KeWaitForSingleObject(&g_Lock, Executive, KernelMode, FALSE, NULL);
}

static VOID IrqUnlock(VOID)
{
  KeSetEvent(&g_Lock, IO_NO_INCREMENT, FALSE);
  KeLeaveCriticalRegion();
}

/* ---- registry: the hardware key of ROOT\IT8888IRQ ---- */

/* no DECLARE_CONST_UNICODE_STRING here: framework 1.9 headers do not have it */
static NTSTATUS IrqKey(WDFDEVICE dev, ACCESS_MASK access, WDFKEY *key)
{
  return WdfDeviceOpenRegistryKey(dev, PLUGPLAY_REGKEY_DEVICE, access, WDF_NO_OBJECT_ATTRIBUTES, key);
}

static VOID IrqLoad(WDFDEVICE dev, ULONG *state, ULONG *gsi, ULONG *bus)
{
  UNICODE_STRING nState, nGsi, nBus;
  WDFKEY key;
  RtlInitUnicodeString(&nState, L"InterruptState");
  RtlInitUnicodeString(&nGsi, L"InterruptNumber");
  RtlInitUnicodeString(&nBus, L"InterruptBus");
  *state = IT8888_IRQ_STATE_OFF;
  *gsi = *bus = 0;
  if (!dev || !NT_SUCCESS(IrqKey(dev, KEY_READ, &key)))
    return;
  if (!NT_SUCCESS(WdfRegistryQueryULong(key, &nState, state)))
    *state = IT8888_IRQ_STATE_OFF;
  if (!NT_SUCCESS(WdfRegistryQueryULong(key, &nGsi, gsi)))
    *gsi = 0;
  if (!NT_SUCCESS(WdfRegistryQueryULong(key, &nBus, bus)))
    *bus = 0;
  WdfRegistryClose(key);
}

/* On the disk when this returns: the next step may stop the PC.  Number 0 = keep it and the bus. */
static NTSTATUS IrqSave(WDFDEVICE dev, ULONG state, ULONG gsi, ULONG bus)
{
  UNICODE_STRING nState, nGsi, nBus;
  WDFKEY key;
  NTSTATUS st;
  RtlInitUnicodeString(&nState, L"InterruptState");
  RtlInitUnicodeString(&nGsi, L"InterruptNumber");
  RtlInitUnicodeString(&nBus, L"InterruptBus");
  st = IrqKey(dev, KEY_READ | KEY_WRITE, &key);
  if (!NT_SUCCESS(st))
    return st;
  if (gsi)
    st = WdfRegistryAssignULong(key, &nGsi, gsi);
  if (gsi && NT_SUCCESS(st))
    st = WdfRegistryAssignULong(key, &nBus, bus);
  if (NT_SUCCESS(st))
    st = WdfRegistryAssignULong(key, &nState, state);
  if (NT_SUCCESS(st))
    st = ZwFlushKey(WdfRegistryWdmGetHandle(key));
  WdfRegistryClose(key);
  return st;
}

/* ---- asking for the interrupt ---- */

static BOOLEAN IrqListHasInterrupt(WDFIORESLIST list)
{
  ULONG i, n = WdfIoResourceListGetCount(list);
  for (i = 0; i < n; ++i)
    if (WdfIoResourceListGetDescriptor(list, i)->Type == CmResourceTypeInterrupt)
      return TRUE;
  return FALSE;
}

/* Every way to configure the device is offered twice: first with the interrupt,
   then as it was, so Windows can refuse the interrupt and still start it. */
static NTSTATUS IrqDevFilterAdd(WDFDEVICE Device, WDFIORESREQLIST Req)
{
  WDF_OBJECT_ATTRIBUTES attrs;
  IO_RESOURCE_DESCRIPTOR irq, none;
  ULONG state, gsi, bus, i, k, n = WdfIoResourceRequirementsListGetCount(Req);
  NTSTATUS st = STATUS_SUCCESS;

  if (g_Irq.Asked) {
    /* Windows asks again while the driver is loaded: the same answer */
    gsi = g_Irq.Gsi;
    bus = g_Irq.Bus;
  } else {
    IrqLoad(Device, &state, &gsi, &bus);
    g_Irq.State = state;
    g_Irq.Gsi = gsi;
    g_Irq.Bus = bus;
    if (state == IT8888_IRQ_STATE_TRYING) {
      /* the last start that asked never finished */
      g_Irq.State = IT8888_IRQ_STATE_FAILED;
      (VOID)IrqSave(Device, IT8888_IRQ_STATE_FAILED, 0, 0);
    }
    if (state != IT8888_IRQ_STATE_ON)
      return STATUS_SUCCESS;
  }
  if (gsi == 0 || gsi > IT8888_IRQ_GSI_MAX)
    return STATUS_SUCCESS;
  for (i = 0; i < n; ++i)
    if (IrqListHasInterrupt(WdfIoResourceRequirementsListGetIoResList(Req, i)))
      return STATUS_SUCCESS;              /* Windows gave it one already: use that */
  if (!g_Irq.Asked) {
    if (!NT_SUCCESS(IrqSave(Device, IT8888_IRQ_STATE_TRYING, 0, 0)))
      return STATUS_SUCCESS;              /* no safety net: do not ask */
    g_Irq.State = IT8888_IRQ_STATE_TRYING;
  }

  RtlZeroMemory(&irq, sizeof(irq));
  irq.Type = CmResourceTypeInterrupt;
  irq.ShareDisposition = CmResourceShareShared;
  irq.Flags = CM_RESOURCE_INTERRUPT_LEVEL_SENSITIVE;
  irq.u.Interrupt.MinimumVector = gsi;
  irq.u.Interrupt.MaximumVector = gsi;
  irq.u.Interrupt.AffinityPolicy = IrqPolicyMachineDefault;
  irq.u.Interrupt.PriorityPolicy = IrqPriorityUndefined;
  RtlZeroMemory(&none, sizeof(none));
  none.Type = CmResourceTypeNull;
  none.ShareDisposition = CmResourceShareShared;

  WDF_OBJECT_ATTRIBUTES_INIT(&attrs);
  /* whose interrupt controller to ask: the one of PCI bus 0, or of the ISA bus */
  WdfIoResourceRequirementsListSetInterfaceType(Req, bus == IT8888_IRQ_BUS_ISA ? Isa : PCIBus);
  if (n == 0) {
    WDFIORESLIST with = NULL, without = NULL;
    st = WdfIoResourceListCreate(Req, &attrs, &with);
    if (NT_SUCCESS(st)) st = WdfIoResourceListCreate(Req, &attrs, &without);
    if (NT_SUCCESS(st)) st = WdfIoResourceListAppendDescriptor(with, &irq);
    if (NT_SUCCESS(st)) st = WdfIoResourceListAppendDescriptor(without, &none);
    if (NT_SUCCESS(st)) st = WdfIoResourceRequirementsListAppendIoResList(Req, with);
    if (NT_SUCCESS(st)) st = WdfIoResourceRequirementsListAppendIoResList(Req, without);
  }
  for (i = 0; i < n && NT_SUCCESS(st); ++i) {
    /* i lists went in at the front, so the old list i is at 2i now */
    WDFIORESLIST with, old = WdfIoResourceRequirementsListGetIoResList(Req, 2 * i);
    st = WdfIoResourceListCreate(Req, &attrs, &with);
    for (k = 0; NT_SUCCESS(st) && k < WdfIoResourceListGetCount(old); ++k)
      st = WdfIoResourceListAppendDescriptor(with, WdfIoResourceListGetDescriptor(old, k));
    if (NT_SUCCESS(st)) st = WdfIoResourceListAppendDescriptor(with, &irq);
    if (NT_SUCCESS(st)) st = WdfIoResourceRequirementsListInsertIoResList(Req, with, i);
  }
  g_Irq.Asked = TRUE;
  g_Irq.AskStatus = st;
  /* a failure here would stop the device: report it, and let the start go on */
  return STATUS_SUCCESS;
}

/* The bus driver never asked for our interrupt, so it must not get it. */
static NTSTATUS IrqDevRemoveAdded(WDFDEVICE Device, WDFCMRESLIST Raw, WDFCMRESLIST Translated)
{
  WDFCMRESLIST l[2];
  ULONG k, i;
  UNREFERENCED_PARAMETER(Device);
  if (!g_Irq.Asked)
    return STATUS_SUCCESS;
  l[0] = Raw;
  l[1] = Translated;
  for (k = 0; k < 2; ++k)
    for (i = WdfCmResourceListGetCount(l[k]); i-- > 0;) {
      UCHAR t = WdfCmResourceListGetDescriptor(l[k], i)->Type;
      if (t == CmResourceTypeInterrupt || t == CmResourceTypeNull)
        WdfCmResourceListRemove(l[k], i);
    }
  return STATUS_SUCCESS;
}

/* A real interrupt has a level between the DPCs and the clock and a vector to
   match.  Anything else would be connected to something that is not the line. */
static NTSTATUS IrqDevPrepare(WDFDEVICE Device, WDFCMRESLIST Raw, WDFCMRESLIST Translated)
{
  PHYSICAL_ADDRESS pa;
  ULONG i;
  UNREFERENCED_PARAMETER(Device);
  IrqLock();
  g_Irq.Have = FALSE;
  for (i = 0; i < WdfCmResourceListGetCount(Translated); ++i) {
    PCM_PARTIAL_RESOURCE_DESCRIPTOR d = WdfCmResourceListGetDescriptor(Translated, i);
    PCM_PARTIAL_RESOURCE_DESCRIPTOR r = WdfCmResourceListGetDescriptor(Raw, i);
    if (d->Type != CmResourceTypeInterrupt || (d->Flags & CM_RESOURCE_INTERRUPT_MESSAGE))
      continue;
    g_Irq.Vector = d->u.Interrupt.Vector;
    g_Irq.Irql = (KIRQL)(d->u.Interrupt.Level & 0xFFu);
    g_Irq.Group = (USHORT)(d->u.Interrupt.Level >> 16);
    g_Irq.Affinity = d->u.Interrupt.Affinity;
    g_Irq.RawVector = r ? r->u.Interrupt.Vector : 0;
    g_Irq.Have = g_Irq.Asked && !(d->Flags & CM_RESOURCE_INTERRUPT_LATCHED) && g_Irq.RawVector == g_Irq.Gsi &&
                 g_Irq.Irql > DISPATCH_LEVEL && g_Irq.Irql < CLOCK_LEVEL && g_Irq.Vector > 0x2F && g_Irq.Affinity;
    break;
  }
  if (g_Irq.Have) {
    pa.QuadPart = 0xFEC00000;             /* the first I/O APIC of every PC: numbers from 0 */
    g_Irq.Apic = (volatile UCHAR *)MmMapIoSpace(pa, 0x20, MmNonCached);
  }
  IrqUnlock();
  return STATUS_SUCCESS;
}

/* The device has started: the request did no harm. */
static NTSTATUS IrqDevD0Entry(WDFDEVICE Device, WDF_POWER_DEVICE_STATE PreviousState)
{
  UNREFERENCED_PARAMETER(PreviousState);
  if (g_Irq.Asked && g_Irq.State == IT8888_IRQ_STATE_TRYING) {
    g_Irq.State = g_Irq.Have ? IT8888_IRQ_STATE_ON : IT8888_IRQ_STATE_REFUSED;
    (VOID)IrqSave(Device, g_Irq.State, 0, 0);
  }
  return STATUS_SUCCESS;
}

/* Windows takes the interrupt back: no card may be connected to it any more. */
static NTSTATUS IrqDevRelease(WDFDEVICE Device, WDFCMRESLIST Translated)
{
  ULONG i;
  UNREFERENCED_PARAMETER(Device);
  UNREFERENCED_PARAMETER(Translated);
  IrqLock();
  for (i = 0; i < IT8888_MAX_CARDS; ++i)
    if (g_Armed[i])
      IrqDisconnect(g_Armed[i], IrqMayTouch(g_Armed[i]));
  g_Irq.Have = FALSE;
  if (g_Irq.Apic)
    MmUnmapIoSpace((PVOID)g_Irq.Apic, 0x20);
  g_Irq.Apic = NULL;
  IrqUnlock();
  return STATUS_SUCCESS;
}

static VOID IrqDevCleanup(WDFOBJECT Device)
{
  IrqLock();
  if (g_Irq.Device == (WDFDEVICE)Device)
    RtlZeroMemory(&g_Irq, sizeof(g_Irq));
  IrqUnlock();
}

/* Is this new device ROOT\IT8888IRQ? */
BOOLEAN It8888IrqIsHelper(PWDFDEVICE_INIT init)
{
  static const WCHAR want[] = L"ROOT\\IT8888IRQ";
  WCHAR id[128];
  ULONG got = 0, i;
  RtlZeroMemory(id, sizeof(id));
  if (!NT_SUCCESS(WdfFdoInitQueryProperty(init, DevicePropertyHardwareID, sizeof(id) - sizeof(WCHAR), id, &got)))
    return FALSE;
  for (i = 0; want[i]; ++i)
    if (RtlUpcaseUnicodeChar(id[i]) != want[i])
      return FALSE;
  return id[i] == 0;
}

NTSTATUS It8888IrqHelperAdd(PWDFDEVICE_INIT init)
{
  WDF_FDO_EVENT_CALLBACKS fdo;
  WDF_PNPPOWER_EVENT_CALLBACKS pnp;
  WDF_OBJECT_ATTRIBUTES attrs;
  WDFDEVICE dev;
  NTSTATUS st;
  BOOLEAN first;
  WDF_FDO_EVENT_CALLBACKS_INIT(&fdo);
  fdo.EvtDeviceFilterAddResourceRequirements = IrqDevFilterAdd;
  fdo.EvtDeviceRemoveAddedResources = IrqDevRemoveAdded;
  WdfFdoInitSetEventCallbacks(init, &fdo);
  WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
  pnp.EvtDevicePrepareHardware = IrqDevPrepare;
  pnp.EvtDeviceReleaseHardware = IrqDevRelease;
  pnp.EvtDeviceD0Entry = IrqDevD0Entry;
  WdfDeviceInitSetPnpPowerEventCallbacks(init, &pnp);
  WDF_OBJECT_ATTRIBUTES_INIT(&attrs);
  attrs.EvtCleanupCallback = IrqDevCleanup;
  st = WdfDeviceCreate(&init, &attrs, &dev);
  if (!NT_SUCCESS(st))
    return st;
  IrqLock();
  first = (g_Irq.Device == NULL);
  if (first)
    g_Irq.Device = dev;
  IrqUnlock();
  return first ? STATUS_SUCCESS : STATUS_DEVICE_ALREADY_ATTACHED;   /* one is enough */
}

/* ---- finding the number ---- */

/* _PRT of one device, in APIC numbers (Windows told the firmware so at boot). */
static NTSTATUS PrtEvaluate(PDEVICE_OBJECT dev, ACPI_EVAL_OUTPUT_BUFFER_V1 *out)
{
  ACPI_EVAL_INPUT_BUFFER_V1 in;
  IO_STATUS_BLOCK iosb;
  KEVENT ev;
  PIRP irp;
  NTSTATUS st;
  RtlZeroMemory(&in, sizeof(in));
  RtlZeroMemory(out, PRT_BUFFER);
  in.Signature = ACPI_EVAL_INPUT_BUFFER_SIGNATURE_V1;
  RtlCopyMemory(in.MethodName, "_PRT", 4);
  KeInitializeEvent(&ev, NotificationEvent, FALSE);
  irp = IoBuildDeviceIoControlRequest(IOCTL_ACPI_EVAL_METHOD_V1, dev, &in, sizeof(in), out, PRT_BUFFER,
                                      FALSE, &ev, &iosb);
  if (!irp)
    return STATUS_INSUFFICIENT_RESOURCES;
  st = IoCallDriver(dev, irp);
  if (st == STATUS_PENDING) {
    KeWaitForSingleObject(&ev, Executive, KernelMode, FALSE, NULL);
    st = iosb.Status;
  }
  if (NT_SUCCESS(st) && (iosb.Information < FIELD_OFFSET(ACPI_EVAL_OUTPUT_BUFFER_V1, Argument) ||
                         iosb.Information > PRT_BUFFER ||
                         out->Signature != ACPI_EVAL_OUTPUT_BUFFER_SIGNATURE_V1 || out->Length > iosb.Information))
    st = STATUS_ACPI_INVALID_DATA;
  return st;
}

/* An IT8888_IRQ_FIND_* result; NO_TABLE = this device has no _PRT. */
static ULONG PrtLookup(PDEVICE_OBJECT dev, ACPI_EVAL_OUTPUT_BUFFER_V1 *out, ULONG device, ULONG pin, PULONG gsi)
{
  ULONG head = FIELD_OFFSET(ACPI_EVAL_OUTPUT_BUFFER_V1, Argument);
  if (!NT_SUCCESS(PrtEvaluate(dev, out)))
    return IT8888_IRQ_FIND_NO_TABLE;
  switch (isa8888_prt_find((const uint8_t *)out->Argument, out->Length < head ? 0 : out->Length - head,
                           out->Count, device, pin, (uint32_t *)gsi)) {
  case ISA8888_PRT_FOUND:
    return *gsi > 0 && *gsi <= IT8888_IRQ_GSI_MAX ? IT8888_IRQ_FIND_OK : IT8888_IRQ_FIND_NO_ENTRY;
  case ISA8888_PRT_LINK:
    return IT8888_IRQ_FIND_LINK;
  default:
    return IT8888_IRQ_FIND_NO_ENTRY;
  }
}

typedef struct _IRQ_BRIDGE { PDEVICE_OBJECT Pdo; UCHAR Bus, Dev, Fn, Secondary; } IRQ_BRIDGE;

/* A started PCI bridge's PDO: Plug and Play made it, it is the bottom of its
   stack, and a driver sits on it.  IoGetDeviceProperty stops Windows on
   anything else. */
static BOOLEAN BridgeRead(PDEVICE_OBJECT o, UCHAR cardBus, IRQ_BRIDGE *b)
{
  ULONG bus = 0, addr = 0, got = 0;
  UCHAR h[0x1C];
  PCI_SLOT_NUMBER slot;
  PDEVICE_OBJECT base;
  BOOLEAN bottom;
  if (!(o->Flags & DO_BUS_ENUMERATED_DEVICE) || !o->AttachedDevice)
    return FALSE;
  base = IoGetDeviceAttachmentBaseRef(o);
  bottom = (base == o);
  ObDereferenceObject(base);
  if (!bottom ||
      !NT_SUCCESS(IoGetDeviceProperty(o, DevicePropertyBusNumber, sizeof(bus), &bus, &got)) ||
      !NT_SUCCESS(IoGetDeviceProperty(o, DevicePropertyAddress, sizeof(addr), &addr, &got)) ||
      bus > 255 || bus == cardBus || (addr >> 16) > 31 || (addr & 0xFFFFu) > 7)
    return FALSE;                         /* the card's own bus: no config cycle there (it8888_pci.c) */
  slot.u.AsULONG = 0;
  slot.u.bits.DeviceNumber = addr >> 16;
  slot.u.bits.FunctionNumber = addr & 7u;
  It8888CardsLock();
  got = HalGetBusDataByOffset(PCIConfiguration, bus, slot.u.AsULONG, h, 0, sizeof(h));
  It8888CardsUnlock();
  if (got != sizeof(h) || (h[0x0E] & 0x7Fu) != 1)
    return FALSE;
  b->Pdo = o;
  b->Bus = (UCHAR)bus;
  b->Dev = (UCHAR)(addr >> 16);
  b->Fn = (UCHAR)(addr & 7u);
  b->Secondary = h[0x19];
  return TRUE;
}

VOID It8888IrqFind(PDEVICE_CONTEXT ctx, PIT8888_IRQ_FIND io)
{
  PDEVICE_OBJECT *all = NULL, root = NULL;
  ACPI_EVAL_OUTPUT_BUFFER_V1 *out = NULL;
  PDRIVER_OBJECT pci = WdfDeviceWdmGetPhysicalDevice(ctx->Device)->DriverObject;
  ULONG n = 0, room = 0, i, step, bus = ctx->CfgLock.Bus, dev = ctx->CfgLock.Dev, pin = 0, r;
  ULONG roots = 0;

  RtlZeroMemory(io, sizeof(*io));
  io->Version = IT8888_IRQ_VERSION;
  io->Result = IT8888_IRQ_FIND_NO_PATH;
  if (!ctx->CfgLock.BdfValid)
    return;
  (VOID)IoEnumerateDeviceObjectList(pci, NULL, 0, &room);
  room += 16;
  all = (PDEVICE_OBJECT *)ExAllocatePoolZero(NonPagedPoolNx, room * sizeof(*all), IT8888_POOL_TAG);
  out = (ACPI_EVAL_OUTPUT_BUFFER_V1 *)ExAllocatePoolZero(NonPagedPoolNx, PRT_BUFFER, IT8888_POOL_TAG);
  if (!all || !out || !NT_SUCCESS(IoEnumerateDeviceObjectList(pci, all, room * sizeof(*all), &n))) {
    n = 0;
    goto done;
  }
  io->Result = IT8888_IRQ_FIND_NO_TABLE;
  for (step = 0; step < IT8888_IRQ_FIND_STEPS; ++step) {
    IRQ_BRIDGE b = {0};
    BOOLEAN found = FALSE;
    for (i = 0; i < n && !found; ++i)
      found = BridgeRead(all[i], ctx->CfgLock.Bus, &b) && b.Secondary == bus;
    if (!found)
      break;
    io->Step[step].Bus = b.Bus;
    io->Step[step].Device = b.Dev;
    io->Step[step].Function = b.Fn;
    io->Step[step].Pin = (uint8_t)pin;
    io->Steps = step + 1;
    /* ACPI's own filter is the first device above the PDO */
    r = PrtLookup(b.Pdo->AttachedDevice, out, dev, pin, (PULONG)&io->Gsi);
    if (r != IT8888_IRQ_FIND_NO_TABLE) {
      io->Result = r;
      goto done;
    }
    pin = isa8888_pin_above(pin, dev);
    dev = b.Dev;
    bus = b.Bus;
  }
  /* the root bus: the ACPI device pci.sys sits on.  With more than one of them
     (servers) there is no telling which: no guess. */
  if (io->Steps == 0) {
    io->Result = IT8888_IRQ_FIND_NO_PATH;
    goto done;
  }
  for (i = 0; i < n; ++i) {
    PDEVICE_OBJECT base = IoGetDeviceAttachmentBaseRef(all[i]);
    if (base->DriverObject != pci && base != root) {
      if (root)
        ObDereferenceObject(root);
      root = base;                        /* keeps the reference */
      ++roots;
    } else
      ObDereferenceObject(base);
  }
  if (roots == 1) {
    r = PrtLookup(root, out, dev, pin, (PULONG)&io->Gsi);
    io->Result = r;
  }
done:
  if (io->Result != IT8888_IRQ_FIND_OK)
    io->Gsi = 0;
  if (root)
    ObDereferenceObject(root);
  for (i = 0; i < n; ++i)
    ObDereferenceObject(all[i]);
  if (all)
    ExFreePoolWithTag(all, IT8888_POOL_TAG);
  if (out)
    ExFreePoolWithTag(out, IT8888_POOL_TAG);
  It8888Trace(ctx, IT8888_TRACE_INFO, 0x18000003u, io->Gsi, ((ULONGLONG)io->Steps << 32) | io->Result);
}

/* On or off from the next start of ROOT\IT8888IRQ. */
NTSTATUS It8888IrqSet(PDEVICE_CONTEXT ctx, PIT8888_IRQ_SET io)
{
  NTSTATUS st = STATUS_NO_SUCH_DEVICE;
  UNREFERENCED_PARAMETER(ctx);
  if (io->Version != IT8888_IRQ_VERSION || io->Enable > 1 || io->Gsi > IT8888_IRQ_GSI_MAX || (io->Enable && !io->Gsi) ||
      io->Bus > IT8888_IRQ_BUS_ISA)
    return STATUS_INVALID_PARAMETER;
  IrqLock();
  if (g_Irq.Device)
    st = IrqSave(g_Irq.Device, io->Enable ? IT8888_IRQ_STATE_ON : IT8888_IRQ_STATE_OFF, io->Gsi, io->Bus);
  IrqUnlock();
  return st;
}

/* ---- the I/O APIC: how Windows set the line up ---- */

/* Its registers are an index and a data window, and Windows uses them with
   interrupts off.  So look only while every processor waits here, or, in the
   last resort of a storm, write the mask bit without asking. */
#define APIC_INDEX 0x00
#define APIC_DATA  0x10
#define APIC_MASKED    0x00010000u
#define APIC_LEVEL     0x00008000u
#define APIC_ACTIVELOW 0x00002000u

static ULONG ApicRead(ULONG reg)
{
  WRITE_REGISTER_ULONG((PULONG)(g_Irq.Apic + APIC_INDEX), reg);
  return READ_REGISTER_ULONG((PULONG)(g_Irq.Apic + APIC_DATA));
}

static BOOLEAN ApicHas(ULONG gsi)
{
  ULONG v = ApicRead(1);
  return v != 0xFFFFFFFFu && gsi <= ((v >> 16) & 0xFFu);
}

typedef struct _APIC_LOOK { volatile LONG In, Done; LONG All; ULONG Gsi, Low; } APIC_LOOK;

static ULONG_PTR ApicLookIpi(ULONG_PTR arg)
{
  APIC_LOOK *a = (APIC_LOOK *)arg;
  LONG turn = InterlockedIncrement(&a->In);
  ULONG i;
  if (turn == 1) {
    for (i = 0; i < 10000 && a->In < a->All; ++i)
      KeStallExecutionProcessor(1);
    if (a->In >= a->All) {
      ULONG index = READ_REGISTER_ULONG((PULONG)(g_Irq.Apic + APIC_INDEX));
      if (ApicHas(a->Gsi))
        a->Low = ApicRead(0x10 + 2 * a->Gsi);
      WRITE_REGISTER_ULONG((PULONG)(g_Irq.Apic + APIC_INDEX), index);
    }
    InterlockedExchange(&a->Done, 1);
  } else
    while (!a->Done)
      YieldProcessor();
  return 0;
}

/* The line's entry, 0 = not known. */
static ULONG ApicLook(ULONG gsi)
{
  APIC_LOOK a;
  if (!g_Irq.Apic)
    return 0;
  RtlZeroMemory(&a, sizeof(a));
  a.All = (LONG)KeQueryActiveProcessorCountEx(ALL_PROCESSOR_GROUPS);
  a.Gsi = gsi;
  KeIpiGenericCall(ApicLookIpi, (ULONG_PTR)&a);
  return a.Low;
}

static BOOLEAN ApicMask(ULONG gsi)
{
  ULONG index, low;
  if (!g_Irq.Apic)
    return FALSE;
  index = READ_REGISTER_ULONG((PULONG)(g_Irq.Apic + APIC_INDEX));
  if (!ApicHas(gsi))
    return FALSE;
  low = ApicRead(0x10 + 2 * gsi);
  WRITE_REGISTER_ULONG((PULONG)(g_Irq.Apic + APIC_DATA), low | APIC_MASKED);
  WRITE_REGISTER_ULONG((PULONG)(g_Irq.Apic + APIC_INDEX), index);
  return TRUE;
}

/* ---- the handler ---- */

/* Port access and the handler must not mix: between two card writes there is
   always a read (rule of this bus), and the handler brings writes of its own.
   Every other port access holds this while the interrupt is connected. */
KIRQL It8888IrqHold(PDEVICE_CONTEXT ctx, PBOOLEAN held)
{
  KIRQL old = PASSIVE_LEVEL;
  *held = ctx->Irq.Have;                  /* set by ARM, in the same queue as every port access */
  if (*held) {
    KeRaiseIrql(ctx->Irq.Irql, &old);
    KeAcquireSpinLockAtDpcLevel(&ctx->Irq.Spin);
  }
  return old;
}

VOID It8888IrqRelease(PDEVICE_CONTEXT ctx, KIRQL old, BOOLEAN held)
{
  if (held) {
    KeReleaseSpinLockFromDpcLevel(&ctx->Irq.Spin);
    KeLowerIrql(old);
  }
}

static UCHAR IrqStatus(PDEVICE_CONTEXT ctx)
{
  return READ_PORT_UCHAR((PUCHAR)(ULONG_PTR)ctx->Irq.Req.StatusPort);
}

/* Writes to the card, a read of its status after each. */
static VOID IrqWrites(PDEVICE_CONTEXT ctx, const IT8888_IRQ_OP *op, ULONG count)
{
  ULONG i;
  for (i = 0; i < count; ++i) {
    WRITE_PORT_UCHAR((PUCHAR)(ULONG_PTR)op[i].Port, op[i].Value);
    (VOID)IrqStatus(ctx);
  }
}

static BOOLEAN IrqIsr(PKINTERRUPT object, PVOID context)
{
  PDEVICE_CONTEXT ctx = (PDEVICE_CONTEXT)context;
  IT8888_IRQ_STATE_DATA *q = &ctx->Irq;
  LONGLONG now = KeQueryPerformanceCounter(NULL).QuadPart;
  UCHAR s = IrqStatus(ctx);
  UNREFERENCED_PARAMETER(object);

  if (s == 0xFF || !(s & q->Req.StatusMask)) {
    /* another device on the same line, or an ISA card nobody armed */
    q->NotOurs++;
    if (q->Run == 0)
      q->RunStart = now;
    if (++q->Run >= STORM_CALLS) {
      q->Run = 0;
      if ((now - q->RunStart) * 1000000LL / ctx->QpcFreq < STORM_US) {
        if (!q->Quieted) {
          IrqWrites(ctx, q->Req.Quiet, q->Req.QuietCount);
          q->Quieted = IT8888_IRQ_QUIET_STORM;
        } else if (q->Quieted != IT8888_IRQ_QUIET_MASKED && ApicMask(q->RawVector))
          q->Quieted = IT8888_IRQ_QUIET_MASKED;   /* not our card at all: save the PC */
      }
    }
    return FALSE;
  }
  q->Run = 0;
  q->LastQpc = now;
  ctx->IrqCount++;
  ctx->LastIrqVector = q->RawVector;
  ctx->LastIrqStatus = s;
  InterlockedIncrement(&ctx->IrqPending);
  if (q->Req.Flags & IT8888_IRQ_ACK_STATUS) {
    WRITE_PORT_UCHAR((PUCHAR)(ULONG_PTR)q->Req.StatusPort, (UCHAR)(s & q->Req.StatusMask));
    (VOID)IrqStatus(ctx);
  }
  IrqWrites(ctx, q->Req.Ack, q->Req.AckCount);
  s = IrqStatus(ctx);
  if (s != 0xFF && (s & q->Req.StatusMask)) {
    q->StillActive++;
    if (++q->StillRun >= STUCK_CALLS && !q->Quieted) {
      IrqWrites(ctx, q->Req.Quiet, q->Req.QuietCount);
      q->Quieted = IT8888_IRQ_QUIET_STUCK;
    } else if (q->StillRun >= 2 * STUCK_CALLS && q->Quieted != IT8888_IRQ_QUIET_MASKED && ApicMask(q->RawVector))
      q->Quieted = IT8888_IRQ_QUIET_MASKED;
  } else
    q->StillRun = 0;
  KeInsertQueueDpc(&q->Dpc, NULL, NULL);
  return TRUE;
}

/* Generic mode, PASSIVE_LEVEL: the line is off while this runs. */
static BOOLEAN IrqPassive(PKINTERRUPT object, PVOID context)
{
  PDEVICE_CONTEXT ctx = (PDEVICE_CONTEXT)context;
  IT8888_IRQ_STATE_DATA *q = &ctx->Irq;
  LARGE_INTEGER limit;
  UNREFERENCED_PARAMETER(object);
  KeClearEvent(&q->Resume);               /* before Stop is looked at: see IrqDisconnect */
  if (q->Stop)
    return TRUE;
  if (!InterlockedExchange(&q->Waiting, 1)) {
    q->LastQpc = KeQueryPerformanceCounter(NULL).QuadPart;
    ctx->IrqCount++;
    ctx->LastIrqVector = q->RawVector;
    InterlockedIncrement(&ctx->IrqPending);
  }
  KeSetEvent(&ctx->IrqEvent, IO_NO_INCREMENT, FALSE);
  /* not for ever: Windows may have other handlers in line behind this one */
  limit.QuadPart = -(LONGLONG)IT8888_IRQ_RESUME_MS * 10000LL;
  if (KeWaitForSingleObject(&q->Resume, Executive, KernelMode, FALSE, &limit) == STATUS_TIMEOUT)
    q->StillActive++;
  return TRUE;
}

NTSTATUS It8888IrqResume(PDEVICE_CONTEXT ctx)
{
  if (!ctx->Irq.Generic || !ctx->Irq.Object)
    return STATUS_DEVICE_NOT_READY;
  InterlockedExchange(&ctx->IrqPending, 0);
  KeClearEvent(&ctx->IrqEvent);
  InterlockedExchange(&ctx->Irq.Waiting, 0);
  KeSetEvent(&ctx->Irq.Resume, IO_NO_INCREMENT, FALSE);
  return STATUS_SUCCESS;
}

static VOID IrqDpc(PKDPC dpc, PVOID context, PVOID a, PVOID b)
{
  PDEVICE_CONTEXT ctx = (PDEVICE_CONTEXT)context;
  UNREFERENCED_PARAMETER(dpc);
  UNREFERENCED_PARAMETER(a);
  UNREFERENCED_PARAMETER(b);
  It8888Trace(ctx, IT8888_TRACE_IRQ, ctx->IrqCount, ctx->LastIrqStatus, ctx->Irq.NotOurs);
  KeSetEvent(&ctx->IrqEvent, IO_NO_INCREMENT, FALSE);
}

VOID It8888IrqInit(PDEVICE_CONTEXT ctx)
{
  KeInitializeSpinLock(&ctx->Irq.Spin);
  KeInitializeDpc(&ctx->Irq.Dpc, IrqDpc, ctx);
  KeInitializeEvent(&ctx->Irq.Resume, SynchronizationEvent, FALSE);
}

/* ---- connecting it ---- */

/* Is somebody holding the line already?  The old PIC still sees the level
   lines that the firmware connected to it, though Windows does not use it.
   A PC without one answers all ones.  Returns the active PIC IRQs. */
static ULONG IrqLinesActive(PDEVICE_CONTEXT ctx)
{
  ULONG elcr, act = 0xFFFFu, want = 0xFFFFu, i;
  ULONG id = 0;
  UCHAR route = 0x80;
  PCI_SLOT_NUMBER slot;
  elcr = READ_PORT_UCHAR((PUCHAR)(ULONG_PTR)0x4D0) | ((ULONG)READ_PORT_UCHAR((PUCHAR)(ULONG_PTR)0x4D1) << 8);
  if (elcr == 0xFFFFu || elcr == 0)
    return 0;
  /* Intel: only the PIC IRQ that our own line goes to (ISA bridge 0:1F.0, 60h-63h and 68h-6Bh) */
  slot.u.AsULONG = 0;
  slot.u.bits.DeviceNumber = 31;
  It8888CardsLock();
  if (HalGetBusDataByOffset(PCIConfiguration, 0, slot.u.AsULONG, &id, 0, 4) == 4 && (id & 0xFFFFu) == 0x8086u &&
      ctx->Irq.RawVector >= 16 && ctx->Irq.RawVector < 24) {
    i = ctx->Irq.RawVector - 16;
    (VOID)HalGetBusDataByOffset(PCIConfiguration, 0, slot.u.AsULONG, &route, (i < 4 ? 0x60 : 0x64) + i, 1);
  }
  It8888CardsUnlock();
  if (!(route & 0x80))
    want = 1u << (route & 15);
  for (i = 0; i < 20 && act; ++i) {       /* held all the time, not a device at work */
    WRITE_PORT_UCHAR((PUCHAR)(ULONG_PTR)0x20, 0x0A);
    WRITE_PORT_UCHAR((PUCHAR)(ULONG_PTR)0xA0, 0x0A);
    act &= READ_PORT_UCHAR((PUCHAR)(ULONG_PTR)0x20) | ((ULONG)READ_PORT_UCHAR((PUCHAR)(ULONG_PTR)0xA0) << 8);
    KeStallExecutionProcessor(50);
  }
  return act == 0xFFFFu ? 0 : act & elcr & want;
}

static VOID IrqDisconnect(PDEVICE_CONTEXT ctx, BOOLEAN touchCard)
{
  IO_DISCONNECT_INTERRUPT_PARAMETERS p;
  if (!ctx->Irq.Object)
    return;
  RtlZeroMemory(&p, sizeof(p));
  p.Version = CONNECT_FULLY_SPECIFIED;
  p.ConnectionContext.InterruptObject = ctx->Irq.Object;
  if (touchCard) {                        /* the card first: the line may be shared */
    BOOLEAN held;
    KIRQL old = It8888IrqHold(ctx, &held);
    IrqWrites(ctx, ctx->Irq.Req.Quiet, ctx->Irq.Req.QuietCount);
    It8888IrqRelease(ctx, old, held);
  }
  if (ctx->Irq.Generic) {                 /* let a waiting handler go, or the next line waits for it */
    InterlockedExchange(&ctx->Irq.Stop, 1);
    KeSetEvent(&ctx->Irq.Resume, IO_NO_INCREMENT, FALSE);
  }
  IoDisconnectInterruptEx(&p);
  KeFlushQueuedDpcs();
  ctx->Irq.Object = NULL;
  ctx->Irq.By = NULL;
  ctx->Irq.Have = ctx->Irq.Generic = FALSE;
  if (ctx->CardIndex)
    g_Armed[ctx->CardIndex - 1] = NULL;
  It8888Trace(ctx, IT8888_TRACE_INFO, 0x18000005u, ctx->IrqCount, ctx->Irq.NotOurs);
}

static BOOLEAN IrqMayTouch(PDEVICE_CONTEXT ctx)
{
  return ctx->Started && !ctx->PowerLost && !It8888IsSlowLatched(ctx);
}

/* owner NULL = whoever has it */
VOID It8888IrqDisarm(PDEVICE_CONTEXT ctx, WDFFILEOBJECT owner, BOOLEAN touchCard)
{
  IrqLock();
  if (!owner || ctx->Irq.By == owner)
    IrqDisconnect(ctx, touchCard && IrqMayTouch(ctx));
  IrqUnlock();
}

static BOOLEAN IrqOpsOk(PDEVICE_CONTEXT ctx, const IT8888_IRQ_OP *op, ULONG count)
{
  ULONG i;
  if (count > IT8888_IRQ_OPS)
    return FALSE;
  for (i = 0; i < count; ++i)
    if (!It8888PortAllowed(ctx, op[i].Port, 1) || ISA8888_IS_DDMA_REG(op[i].Port) || op[i].Reserved)
      return FALSE;
  return TRUE;
}

NTSTATUS It8888IrqArm(PDEVICE_CONTEXT ctx, WDFFILEOBJECT file, PIT8888_IRQ_ARM io)
{
  IO_CONNECT_INTERRUPT_PARAMETERS p;
  ULONG v = 0;
  NTSTATUS st;
  BOOLEAN generic = (io->Flags == IT8888_IRQ_GENERIC);

  io->Lines = io->Status = 0;
  io->Result = IT8888_IRQ_ARM_OK;
  if (io->Version != IT8888_IRQ_VERSION)
    return STATUS_INVALID_PARAMETER;
  if (generic) {
    if (io->StatusPort || io->StatusMask || io->AckCount || io->QuietCount)
      return STATUS_INVALID_PARAMETER;
  } else if ((io->Flags & ~(IT8888_IRQ_ACK_STATUS | IT8888_IRQ_FORCE)) || !io->StatusMask || !io->QuietCount || !IrqOpsOk(ctx, io->Ack, io->AckCount) ||
      !IrqOpsOk(ctx, io->Quiet, io->QuietCount) || !It8888PortAllowed(ctx, io->StatusPort, 1) ||
      ISA8888_IS_DDMA_REG(io->StatusPort))
    return STATUS_INVALID_PARAMETER;
  if (!generic && (ctx->Ddma.Armed || ctx->Abandoned))
    return STATUS_DEVICE_BUSY;            /* a handler that uses the card: not together with DMA yet */

  IrqLock();
  if (!g_Irq.Have || !ctx->CardIndex) {
    st = STATUS_NOT_SUPPORTED;
    goto done;
  }
  if (ctx->Irq.Object) {
    st = STATUS_DEVICE_BUSY;
    goto done;
  }
  ctx->Irq.RawVector = g_Irq.RawVector;
  if (!generic) {
    /* the card must answer and be quiet before the line is let through */
    st = It8888PortRead(ctx, io->StatusPort, 1, &v);
    if (!NT_SUCCESS(st))
      goto done;
    if ((v & 0xFF) == 0xFF || (v & io->StatusMask)) {
      io->Status = v & 0xFF;
      io->Result = IT8888_IRQ_ARM_CARD;
      goto done;
    }
    io->Lines = IrqLinesActive(ctx);
    if (io->Lines && !(io->Flags & IT8888_IRQ_FORCE)) {
      io->Result = IT8888_IRQ_ARM_LINE;
      goto done;
    }
  }
  ctx->Irq.Req = *io;
  ctx->Irq.Run = ctx->Irq.StillRun = 0;
  ctx->Irq.NotOurs = ctx->Irq.StillActive = ctx->Irq.Quieted = 0;
  ctx->Irq.LastQpc = 0;
  ctx->IrqCount = 0;
  InterlockedExchange(&ctx->IrqPending, 0);
  KeClearEvent(&ctx->IrqEvent);

  ctx->Irq.Entry = 0;
  ctx->Irq.Irql = g_Irq.Irql;
  ctx->Irq.Generic = generic;
  ctx->Irq.Waiting = ctx->Irq.Stop = 0;
  ctx->Irq.Have = !generic;               /* from here port accesses keep the handler out */

  RtlZeroMemory(&p, sizeof(p));
  p.Version = g_Irq.Group ? CONNECT_FULLY_SPECIFIED_GROUP : CONNECT_FULLY_SPECIFIED;
  p.FullySpecified.PhysicalDeviceObject = WdfDeviceWdmGetPhysicalDevice(g_Irq.Device);
  p.FullySpecified.InterruptObject = &ctx->Irq.Object;
  p.FullySpecified.ServiceRoutine = IrqIsr;
  p.FullySpecified.ServiceContext = ctx;
  p.FullySpecified.SpinLock = &ctx->Irq.Spin;
  p.FullySpecified.SynchronizeIrql = g_Irq.Irql;
  p.FullySpecified.FloatingSave = FALSE;
  p.FullySpecified.ShareVector = TRUE;
  p.FullySpecified.Vector = g_Irq.Vector;
  p.FullySpecified.Irql = g_Irq.Irql;
  p.FullySpecified.InterruptMode = LevelSensitive;
  p.FullySpecified.ProcessorEnableMask = g_Irq.Affinity;
  p.FullySpecified.Group = g_Irq.Group;
  if (generic) {
    /* the documented way to ask for a handler at PASSIVE_LEVEL.  Not shared: the
       line is off for as long as the caller likes. */
    p.FullySpecified.ServiceRoutine = IrqPassive;
    p.FullySpecified.SpinLock = NULL;
    p.FullySpecified.SynchronizeIrql = PASSIVE_LEVEL;
    p.FullySpecified.Irql = PASSIVE_LEVEL;
    p.FullySpecified.ShareVector = FALSE;
  }
  st = IoConnectInterruptEx(&p);
  if (NT_SUCCESS(st)) {
    ctx->Irq.By = file;
    g_Armed[ctx->CardIndex - 1] = ctx;
    ctx->Irq.Entry = ApicLook(ctx->Irq.RawVector);
    if (ctx->Irq.Entry && !(ctx->Irq.Entry & APIC_MASKED) &&
        (ctx->Irq.Entry & (APIC_LEVEL | APIC_ACTIVELOW)) != (APIC_LEVEL | APIC_ACTIVELOW)) {
      /* INTA# is active low and held: any other setup is a storm, or no interrupt */
      IrqDisconnect(ctx, TRUE);
      io->Result = IT8888_IRQ_ARM_MODE;
    }
  } else {
    ctx->Irq.Object = NULL;
    ctx->Irq.Have = ctx->Irq.Generic = FALSE;
  }
  It8888Trace(ctx, NT_SUCCESS(st) ? IT8888_TRACE_INFO : IT8888_TRACE_ERROR, 0x18000004u, ctx->Irq.RawVector,
              (ULONGLONG)(ULONG)st);
done:
  IrqUnlock();
  return st;
}

VOID It8888IrqGet(PDEVICE_CONTEXT ctx, PIT8888_IRQ_INFO out)
{
  ULONG gsi = 0, state = 0, bus = 0;
  RtlZeroMemory(out, sizeof(*out));
  IrqLock();
  IrqLoad(g_Irq.Device, &state, &gsi, &bus);
  out->Version = IT8888_IRQ_VERSION;
  out->State = state;
  out->Gsi = gsi;
  out->Bus = bus;
  out->Flags = (g_Irq.Device ? IT8888_IRQ_F_DEVICE : 0u) | (g_Irq.Have ? IT8888_IRQ_F_GIVEN : 0u) |
               (ctx->Irq.Object ? IT8888_IRQ_F_ARMED : 0u) | (g_Irq.Asked ? IT8888_IRQ_F_ASKED : 0u);
  out->GivenGsi = g_Irq.Have ? g_Irq.RawVector : 0;
  out->AskStatus = (uint32_t)g_Irq.AskStatus;
  out->Vector = g_Irq.Vector;
  out->Level = g_Irq.Irql;
  IrqUnlock();
  out->Entry = ctx->Irq.Entry;
  out->Count = ctx->IrqCount;
  out->NotOurs = ctx->Irq.NotOurs;
  out->StillActive = ctx->Irq.StillActive;
  out->Quieted = ctx->Irq.Quieted;
  out->LastQpc = (uint64_t)ctx->Irq.LastQpc;
}
