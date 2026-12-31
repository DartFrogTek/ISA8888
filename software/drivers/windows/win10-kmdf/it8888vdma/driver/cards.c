#include "it8888.h"
#include "../../../../../core/include/isa8888/pci_path.h"

/*
 * Several IT8888 cards in one PC (2026-12-23).
 *
 * Windows starts one device per card.  Each has its own context, so its own
 * owner, DMA buffer, rule 6 state, slow stop, config lock, automatic ASPM and
 * channel mask.  This file keeps what they have to share: which card has which
 * number, device name and alias block, and one lock.
 *
 * The lock covers the table and every config access by bus number.  Those go
 * through ports CF8h/CFCh, two port cycles that must not mix with another
 * card's, and the cards' queues run in parallel.
 *
 * Nothing here is a bus cycle.
 */
static FAST_MUTEX g_CardsMutex;
static PDEVICE_CONTEXT g_Cards[IT8888_MAX_CARDS];

static const PCWSTR g_CardNames[IT8888_MAX_CARDS] = {
  IT8888_DOS_DEVICE_NAME,      IT8888_DOS_DEVICE_NAME L"2", IT8888_DOS_DEVICE_NAME L"3",
  IT8888_DOS_DEVICE_NAME L"4", IT8888_DOS_DEVICE_NAME L"5", IT8888_DOS_DEVICE_NAME L"6",
  IT8888_DOS_DEVICE_NAME L"7", IT8888_DOS_DEVICE_NAME L"8"
};

VOID It8888CardsInit(VOID) { ExInitializeFastMutex(&g_CardsMutex); }
VOID It8888CardsLock(VOID) { ExAcquireFastMutex(&g_CardsMutex); }
VOID It8888CardsUnlock(VOID) { ExReleaseFastMutex(&g_CardsMutex); }

/* The other cards' alias blocks. */
static ULONG CardsUsedAliases(PDEVICE_CONTEXT ctx, uint32_t *used)
{
  ULONG i, n = 0;
  for (i = 0; i < IT8888_MAX_CARDS; ++i)
    if (g_Cards[i] && g_Cards[i] != ctx)
      used[n++] = g_Cards[i]->Alias;
  return n;
}

/* DeviceAdd (PASSIVE_LEVEL): the lowest free number, its device name, the
   first free block.  The place in the table is taken first: a symbolic link
   cannot be made at the lock's IRQL. */
NTSTATUS It8888CardAdd(PDEVICE_CONTEXT ctx)
{
  uint32_t used[IT8888_MAX_CARDS];
  UNICODE_STRING sym;
  NTSTATUS status = STATUS_INSUFFICIENT_RESOURCES;
  ULONG i;

  for (i = 0; i < IT8888_MAX_CARDS; ++i) {
    BOOLEAN taken;
    It8888CardsLock();
    taken = (g_Cards[i] != NULL);
    if (!taken) {
      ctx->Alias = (USHORT)isa8888_path_free_alias(NULL, NULL, 0, used, CardsUsedAliases(ctx, used), 0);
      ctx->CardIndex = i + 1;
      g_Cards[i] = ctx;
    }
    It8888CardsUnlock();
    if (taken)
      continue;
    RtlInitUnicodeString(&sym, g_CardNames[i]);
    status = WdfDeviceCreateSymbolicLink(ctx->Device, &sym);
    if (NT_SUCCESS(status))
      break;
    It8888CardRemove(ctx);
    if (status != STATUS_OBJECT_NAME_COLLISION)
      break;         /* else: a device on its way out still has the name, try the next */
  }
  It8888Trace(ctx, NT_SUCCESS(status) ? IT8888_TRACE_INFO : IT8888_TRACE_ERROR, 0xCA4D0000u | ctx->CardIndex,
              ctx->Alias, (ULONGLONG)status);
  return status;
}

VOID It8888CardRemove(PDEVICE_CONTEXT ctx)
{
  ULONG i;
  It8888CardsLock();
  for (i = 0; i < IT8888_MAX_CARDS; ++i)
    if (g_Cards[i] == ctx)
      g_Cards[i] = NULL;
  ctx->CardIndex = 0;
  It8888CardsUnlock();
}

/* The device is deleted (removed, disabled, or DeviceAdd failed). */
VOID It8888EvtDeviceCleanup(WDFOBJECT Device)
{
  It8888CardRemove(DeviceGetContext((WDFDEVICE)Device));
}

NTSTATUS It8888CardSetAlias(PDEVICE_CONTEXT ctx, ULONG base)
{
  uint32_t used[IT8888_MAX_CARDS];
  NTSTATUS status = STATUS_SUCCESS;
  ULONG i, n;
  It8888CardsLock();
  n = CardsUsedAliases(ctx, used);
  for (i = 0; i < n; ++i)
    if (used[i] == base)
      status = STATUS_CONFLICTING_ADDRESSES;
  if (NT_SUCCESS(status))
    ctx->Alias = (USHORT)base;
  It8888CardsUnlock();
  return status;
}

/* The card at this address, or NULL. */
PDEVICE_CONTEXT It8888CardAt(UCHAR bus, UCHAR dev, UCHAR fn)
{
  ULONG i;
  for (i = 0; i < IT8888_MAX_CARDS; ++i) {
    PDEVICE_CONTEXT c = g_Cards[i];
    if (c && c->CfgLock.BdfValid && c->CfgLock.Bus == bus && c->CfgLock.Dev == dev && c->CfgLock.Fn == fn)
      return c;
  }
  return NULL;
}

/* A card on this PCI bus, the caller's own first, or NULL. */
PDEVICE_CONTEXT It8888CardOnBus(PDEVICE_CONTEXT ctx, UCHAR bus)
{
  ULONG i;
  if (ctx->CfgLock.BdfValid && ctx->CfgLock.Bus == bus)
    return ctx;
  for (i = 0; i < IT8888_MAX_CARDS; ++i) {
    PDEVICE_CONTEXT c = g_Cards[i];
    if (c && c->CfgLock.BdfValid && c->CfgLock.Bus == bus)
      return c;
  }
  return NULL;
}

/* May this bridge I/O window be written?  A bridge that leads to another card
   too must keep that card's block open; any other bridge must stay off it. */
BOOLEAN It8888CardIoWindowOk(PDEVICE_CONTEXT ctx, const IT8888_BRIDGE_IOWIN *win)
{
  ULONG i;
  for (i = 0; i < IT8888_MAX_CARDS; ++i) {
    PDEVICE_CONTEXT c = g_Cards[i];
    ULONG lo, hi;
    BOOLEAN shared;
    if (!c || c == ctx)
      continue;
    lo = c->Alias;
    hi = lo + 0xFFFu;
    shared = (c->CfgLock.ParentValid && win->Bus == c->CfgLock.PBus && win->Device == c->CfgLock.PDev &&
              win->Function == c->CfgLock.PFn) ||
             (c->Aspm.Found && win->Bus == c->Aspm.Bus && win->Device == c->Aspm.Dev && win->Function == c->Aspm.Fn);
    if (shared ? (win->Base > lo || win->Limit < hi) : (win->Base <= hi && lo <= win->Limit))
      return FALSE;
  }
  return TRUE;
}

/* Two slots cannot both have memory below 1 MB: the bridge windows are 1 MB each. */
BOOLEAN It8888CardMemLowOk(PDEVICE_CONTEXT ctx)
{
  ULONG i;
  BOOLEAN ok = TRUE;
  It8888CardsLock();
  for (i = 0; i < IT8888_MAX_CARDS; ++i)
    if (g_Cards[i] && g_Cards[i] != ctx && g_Cards[i]->Mem.Va && !g_Cards[i]->Mem.Host)
      ok = FALSE;
  It8888CardsUnlock();
  return ok;
}

VOID It8888CardGet(PDEVICE_CONTEXT ctx, PIT8888_CARD out)
{
  ULONG i;
  RtlZeroMemory(out, sizeof(*out));
  It8888CardsLock();
  out->Version = IT8888_CARD_VERSION;
  out->Index = ctx->CardIndex;
  for (i = 0; i < IT8888_MAX_CARDS; ++i)
    if (g_Cards[i])
      out->Count++;
  if (ctx->CfgLock.BdfValid) {
    out->Flags |= IT8888_CARD_F_LOCATION;
    out->Bus = ctx->CfgLock.Bus;
    out->Device = ctx->CfgLock.Dev;
    out->Function = ctx->CfgLock.Fn;
  }
  if (ctx->CfgLock.ParentValid) {
    out->Flags |= IT8888_CARD_F_BRIDGE;
    out->BridgeBus = ctx->CfgLock.PBus;
    out->BridgeDevice = ctx->CfgLock.PDev;
    out->BridgeFunction = ctx->CfgLock.PFn;
    out->BridgeVendorId = ctx->CfgLock.PVendor;
    out->BridgeDeviceId = ctx->CfgLock.PDevice;
  }
  if (ctx->Aspm.Found) {
    out->Flags |= IT8888_CARD_F_ROOT_PORT;
    out->RootBus = ctx->Aspm.Bus;
    out->RootDevice = ctx->Aspm.Dev;
    out->RootFunction = ctx->Aspm.Fn;
  }
  out->Alias = ctx->Alias;
  out->ChannelAllowMask = ctx->ChannelAllowMask;
  It8888CardsUnlock();
}
