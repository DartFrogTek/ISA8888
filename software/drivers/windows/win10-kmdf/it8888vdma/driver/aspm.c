#include "it8888.h"

/*
 * Automatic ASPM (experiment, off unless IOCTL_IT8888_SET_ASPM turns it on).
 *
 * ASPM on the root port above the card makes every 8-bit port access wait for
 * the link to wake (about 7.0 us against 3.5, M93p).  In automatic mode the
 * driver clears the root port's ASPM bits (Link Control 1:0) while the card is
 * in use and puts the value it found back after a quiet spell.  When to do it
 * is core hw/aspm_auto.c; this file finds the port, keeps the clock and the
 * timer, and does the config write.
 *
 * - The port belongs to the PC, not to the card: only those two bits change,
 *   only on that one port, and only between "off" and the value found.  The
 *   value goes back on SET_ASPM off and when the device leaves D0 (driver
 *   update, disable, sleep, shutdown).
 * - Never while a DMA channel is live or was abandoned, or the slow stop is
 *   latched.  After a card write it waits for a card read and the rule 6 gap,
 *   unless IT8888_ASPM_OPT_IGNORE_WRITE is set.  The driver never does that
 *   read itself.
 * - 16-bit config writes through the HAL: Link Status, in the other half of
 *   the dword, holds write-1-to-clear bits and is not written.
 *
 * Aspm.Lock covers the state below between the sequential queue and the timer
 * (PASSIVE_LEVEL).  It is not held during the IOCTL itself: InCall tells the
 * timer that the card is in use.
 */
#include "../../../../../core/hw/aspm_auto.c"
#include "../../../../../core/include/isa8888/pci_path.h"

#if IT8888_ASPM_AUTO

#define PCIE_CAP_ID 0x10u
#define PCIE_LINK_CAP 0x0Cu
#define PCIE_LINK_CONTROL 0x10u
#define ASPM_BITS 3u

EVT_WDF_TIMER It8888EvtAspmTimer;

static ULONG AspmNowMs(VOID)
{
  return (ULONG)(KeQueryInterruptTime() / 10000ULL);
}

static BOOLEAN AspmCfg(UCHAR bus, UCHAR dev, UCHAR fn, USHORT off, PVOID buf, ULONG len, BOOLEAN write)
{
  PCI_SLOT_NUMBER slot;
  ULONG done;
  RtlZeroMemory(&slot, sizeof(slot));
  slot.u.bits.DeviceNumber = dev;
  slot.u.bits.FunctionNumber = fn;
  It8888CardsLock();   /* another card's CF8h/CFCh access may be under way (cards.c) */
#pragma warning(push)
#pragma warning(disable:4996)
  done = write ? HalSetBusDataByOffset(PCIConfiguration, bus, slot.u.AsULONG, buf, off, len)
               : HalGetBusDataByOffset(PCIConfiguration, bus, slot.u.AsULONG, buf, off, len);
#pragma warning(pop)
  It8888CardsUnlock();
  return done == len;
}

/* isa8888_cfg_read32_fn on the HAL (an absent device reads all ones) */
static int AspmCfgRead32(void *unused, uint8_t bus, uint8_t dev, uint8_t fn, uint8_t off, uint32_t *value)
{
  ULONG v = 0xFFFFFFFFu;
  UNREFERENCED_PARAMETER(unused);
  if (!AspmCfg(bus, dev, fn, off, &v, sizeof(v), FALSE))
    v = 0xFFFFFFFFu;
  *value = v;
  return 1;
}

static BOOLEAN AspmReadControl(PDEVICE_CONTEXT ctx, PUSHORT value)
{
  IT8888_ASPM_STATE *s = &ctx->Aspm;
  return AspmCfg(s->Bus, s->Dev, s->Fn, (USHORT)(s->Cap + PCIE_LINK_CONTROL), value, sizeof(*value), FALSE) &&
         *value != 0xFFFFu;
}

/* Link Control bits 1:0 = bits, everything else as it is, and a read back. */
static BOOLEAN AspmWriteBits(PDEVICE_CONTEXT ctx, USHORT bits)
{
  IT8888_ASPM_STATE *s = &ctx->Aspm;
  LONGLONG t0 = KeQueryPerformanceCounter(NULL).QuadPart, us;
  USHORT before = 0xFFFF, want = 0xFFFF, after = 0xFFFF;
  BOOLEAN ok = AspmReadControl(ctx, &before);
  if (ok) {
    want = (USHORT)((before & ~ASPM_BITS) | bits);
    after = before;
    if (want != before)
      ok = AspmCfg(s->Bus, s->Dev, s->Fn, (USHORT)(s->Cap + PCIE_LINK_CONTROL), &want, sizeof(want), TRUE) &&
           AspmReadControl(ctx, &after) && (after & ASPM_BITS) == bits;
  }
  us = (KeQueryPerformanceCounter(NULL).QuadPart - t0) * 1000000LL / ctx->QpcFreq;
  s->LastSwitchUs = (ULONG)us;
  if (s->LastSwitchUs > s->MaxSwitchUs)
    s->MaxSwitchUs = s->LastSwitchUs;
  if (ok) {
    if (bits) s->Ons++; else s->Offs++;
  } else {
    s->Fails++;
  }
  It8888Trace(ctx, ok ? IT8888_TRACE_INFO : IT8888_TRACE_ERROR, 0xA5930000u | bits,
              ((ULONGLONG)before << 16) | after, s->LastSwitchUs);
  return ok;
}

/* What stands in the way of a config write to the root port now. */
static unsigned AspmBlock(PDEVICE_CONTEXT ctx)
{
  unsigned b = 0;
  if (ctx->Abandoned || It8888IsSlowLatched(ctx))
    b |= ISA8888_ASPM_BLOCK_STOP;
  if (ctx->Ddma.Armed && !(ctx->Ddma.Flags & IT8888_DDMA_FLAG_DRY_RUN))
    b |= ISA8888_ASPM_BLOCK_DMA;
#if IT8888_SAFE_RULE6
  if (!(ctx->Aspm.Options & IT8888_ASPM_OPT_IGNORE_WRITE)) {
    if (ctx->R6.pending)
      b |= ISA8888_ASPM_BLOCK_WRITE;
    else if (ctx->R6GapUntil && KeQueryPerformanceCounter(NULL).QuadPart < ctx->R6GapUntil)
      b |= ISA8888_ASPM_BLOCK_GAP;
  }
#endif
  return b;
}

/* Under Aspm.Lock. */
static VOID AspmStartTimer(PDEVICE_CONTEXT ctx, ULONG ms)
{
  if (ctx->Aspm.Stopped)
    return;
  ctx->Aspm.TimerOn = TRUE;
  (VOID)WdfTimerStart(ctx->Aspm.Timer, WDF_REL_TIMEOUT_IN_MS(ms ? ms : 1));
}

VOID It8888EvtAspmTimer(WDFTIMER Timer)
{
  PDEVICE_CONTEXT ctx = DeviceGetContext(WdfTimerGetParentObject(Timer));
  IT8888_ASPM_STATE *s = &ctx->Aspm;
  uint32_t next = 0;
  WdfWaitLockAcquire(s->Lock, NULL);
  s->TimerOn = FALSE;
  if (!s->Stopped) {
    if (isa8888_aspm_tick(&s->Auto, AspmNowMs(), s->InCall, AspmBlock(ctx), &next))
      isa8888_aspm_did_on(&s->Auto, AspmWriteBits(ctx, s->BaseBits));
    else if (next)
      AspmStartTimer(ctx, next);
  }
  WdfWaitLockRelease(s->Lock);
}

NTSTATUS It8888AspmInit(PDEVICE_CONTEXT ctx)
{
  WDF_OBJECT_ATTRIBUTES a;
  WDF_TIMER_CONFIG cfg;
  NTSTATUS st;
  WDF_OBJECT_ATTRIBUTES_INIT(&a);
  a.ParentObject = ctx->Device;
  st = WdfWaitLockCreate(&a, &ctx->Aspm.Lock);
  if (!NT_SUCCESS(st))
    return st;
  WDF_TIMER_CONFIG_INIT(&cfg, It8888EvtAspmTimer);
  cfg.AutomaticSerialization = FALSE;
  WDF_OBJECT_ATTRIBUTES_INIT(&a);
  a.ParentObject = ctx->Device;
  a.ExecutionLevel = WdfExecutionLevelPassive;
  return WdfTimerCreate(&cfg, &a, &ctx->Aspm.Timer);
}

/* PrepareHardware, before any port access: the root port above the card and
   its ASPM bits as the BIOS (or an earlier `aspm off`) left them.  Config
   reads of buses above the IT8888's only. */
VOID It8888AspmDetect(PDEVICE_CONTEXT ctx)
{
  IT8888_ASPM_STATE *s = &ctx->Aspm;
  isa8888_pci_node nd, below;
  UCHAR bus = ctx->BusNumber;
  unsigned depth, ptr, seen;
  uint32_t v = 0;
  USHORT lc = 0;

  s->Found = FALSE;
  s->Support = 0;
  RtlZeroMemory(&nd, sizeof(nd));
  for (depth = 0; bus > 0 && depth < ISA8888_PATH_MAX; ++depth) {
    below = nd;
    if (!isa8888_path_find_parent(AspmCfgRead32, NULL, bus, (uint8_t)(bus - 1), &nd))
      break;
    if (isa8888_path_pcie_type(AspmCfgRead32, NULL, nd.bus, nd.dev, nd.fn) != ISA8888_PCIE_ROOT_PORT) {
      bus = nd.bus;
      continue;
    }
    s->Bus = nd.bus;
    s->Dev = nd.dev;
    s->Fn = nd.fn;
    (VOID)AspmCfgRead32(NULL, nd.bus, nd.dev, nd.fn, 0x34, &v);
    for (ptr = v & 0xFCu, seen = 0; ptr >= 0x40u && seen < 48u; ++seen) {
      (VOID)AspmCfgRead32(NULL, nd.bus, nd.dev, nd.fn, (uint8_t)ptr, &v);
      if ((v & 0xFFu) == PCIE_CAP_ID)
        break;
      ptr = (v >> 8) & 0xFCu;
    }
    if (ptr < 0x40u || ptr > 0xECu || (v & 0xFFu) != PCIE_CAP_ID)
      break;
    s->Cap = (UCHAR)ptr;
    s->Found = TRUE;
    (VOID)AspmCfgRead32(NULL, nd.bus, nd.dev, nd.fn, (uint8_t)(ptr + PCIE_LINK_CAP), &v);
    /* the ASM1083/1085 has no ASPM on its link (data sheet rev 2.0) */
    if (v != 0xFFFFFFFFu && !isa8888_path_is_asm108x(below.vendor, below.device))
      s->Support = (UCHAR)((v >> 10) & ASPM_BITS);
    /* still holding it off (the way down was blocked): keep the old value */
    if (!s->Auto.held && AspmReadControl(ctx, &lc))
      s->BaseBits = (UCHAR)(lc & ASPM_BITS);
    break;
  }
  It8888Trace(ctx, IT8888_TRACE_INFO, 0xA5920000u | s->Found,
              ((ULONG)s->Bus << 16) | ((ULONG)s->Dev << 8) | s->Fn,
              ((ULONG)s->Cap << 16) | ((ULONG)s->Support << 8) | s->BaseBits);
}

/* D0Exit: the queue is stopped and no request runs.  Windows' own config
   cycles follow on the way down, so a pending card write does not hold this
   write back; a live channel or a stop does. */
VOID It8888AspmPowerDown(PDEVICE_CONTEXT ctx)
{
  IT8888_ASPM_STATE *s = &ctx->Aspm;
  WdfWaitLockAcquire(s->Lock, NULL);
  s->Stopped = TRUE;
  WdfWaitLockRelease(s->Lock);
  (VOID)WdfTimerStop(s->Timer, TRUE);
  WdfWaitLockAcquire(s->Lock, NULL);
  s->TimerOn = FALSE;
  if (s->Auto.held) {
    if (AspmBlock(ctx) & (ISA8888_ASPM_BLOCK_DMA | ISA8888_ASPM_BLOCK_STOP))
      It8888Trace(ctx, IT8888_TRACE_ERROR, 0xA5940000u, s->BaseBits, 0);
    else
      isa8888_aspm_did_on(&s->Auto, AspmWriteBits(ctx, s->BaseBits));
  }
  WdfWaitLockRelease(s->Lock);
}

/* D0Entry: also after sleep, where PrepareHardware does not run again. */
VOID It8888AspmPowerUp(PDEVICE_CONTEXT ctx)
{
  WdfWaitLockAcquire(ctx->Aspm.Lock, NULL);
  ctx->Aspm.Stopped = FALSE;
  WdfWaitLockRelease(ctx->Aspm.Lock);
}

/* Around every IOCTL that reaches the bus; End gets what Begin returned.
   Config access by bus number (aspm show, bridge-path) is not use of the card:
   it switches nothing, so `aspm show` sees the link as it is.  It only keeps the
   timer away, because those calls use ports CF8h/CFCh without the HAL's lock. */
UCHAR It8888AspmBegin(PDEVICE_CONTEXT ctx, ULONG code)
{
  IT8888_ASPM_STATE *s = &ctx->Aspm;
  BOOLEAN use = code != IOCTL_IT8888_PCI_CFGRW && code != IOCTL_IT8888_PCI_DUMPCFG &&
                code != IOCTL_IT8888_BRIDGE_IOWIN;
  /* Only this queue makes it active, so no lock is needed to see that it is not. */
  if (!isa8888_aspm_active(&s->Auto) || It8888IoctlIsHostOnly(code))
    return IT8888_ASPM_CALL_NONE;
  WdfWaitLockAcquire(s->Lock, NULL);
  s->InCall = TRUE;
  if (use && isa8888_aspm_use(&s->Auto, AspmNowMs(), AspmBlock(ctx)))
    isa8888_aspm_did_off(&s->Auto, AspmWriteBits(ctx, 0));
  WdfWaitLockRelease(s->Lock);
  return use ? IT8888_ASPM_CALL_USE : IT8888_ASPM_CALL_OTHER;
}

VOID It8888AspmEnd(PDEVICE_CONTEXT ctx, UCHAR call)
{
  IT8888_ASPM_STATE *s = &ctx->Aspm;
  if (call == IT8888_ASPM_CALL_NONE)
    return;
  WdfWaitLockAcquire(s->Lock, NULL);
  s->InCall = FALSE;
  if (call == IT8888_ASPM_CALL_USE) {
    isa8888_aspm_used(&s->Auto, AspmNowMs());
    if (!s->TimerOn && isa8888_aspm_active(&s->Auto))
      AspmStartTimer(ctx, s->Auto.enabled ? s->Auto.idle_ms : ISA8888_ASPM_RETRY_MS);
  }
  WdfWaitLockRelease(s->Lock);
}

VOID It8888AspmGet(PDEVICE_CONTEXT ctx, PIT8888_ASPM out)
{
  IT8888_ASPM_STATE *s = &ctx->Aspm;
  RtlZeroMemory(out, sizeof(*out));
  WdfWaitLockAcquire(s->Lock, NULL);
  out->Version = IT8888_ASPM_VERSION;
  out->Flags = (s->Found ? IT8888_ASPM_F_ROOT_PORT : 0u) |
               (s->Auto.held ? IT8888_ASPM_F_HELD_OFF : 0u) |
               (s->Auto.burst ? IT8888_ASPM_F_IN_USE : 0u) |
               (s->Auto.failed ? IT8888_ASPM_F_FAILED : 0u);
  out->Mode = s->Auto.enabled ? IT8888_ASPM_MODE_AUTO : IT8888_ASPM_MODE_LEAVE;
  out->BusyMs = s->Auto.busy_ms;
  out->IdleMs = s->Auto.idle_ms;
  out->Options = s->Options;
  out->Bus = s->Bus;
  out->Device = s->Dev;
  out->Function = s->Fn;
  out->CapOffset = s->Cap;
  out->BaseBits = s->BaseBits;
  out->SupportBits = s->Support;
  out->Offs = s->Offs;
  out->Ons = s->Ons;
  out->Fails = s->Fails;
  out->WaitDma = s->Auto.wait_dma;
  out->WaitWrite = s->Auto.wait_write;
  out->WaitGap = s->Auto.wait_gap;
  out->WaitStop = s->Auto.wait_stop;
  out->LastSwitchUs = s->LastSwitchUs;
  out->MaxSwitchUs = s->MaxSwitchUs;
  WdfWaitLockRelease(s->Lock);
}

NTSTATUS It8888AspmSet(PDEVICE_CONTEXT ctx, PIT8888_ASPM io)
{
  IT8888_ASPM_STATE *s = &ctx->Aspm;
  NTSTATUS st = STATUS_SUCCESS;
  if (io->Version != IT8888_ASPM_VERSION || (io->Flags & ~(IT8888_ASPM_SET_MODE | IT8888_ASPM_CLEAR_COUNTS)))
    return STATUS_INVALID_PARAMETER;
  if ((io->Flags & IT8888_ASPM_SET_MODE) &&
      (io->Mode > IT8888_ASPM_MODE_AUTO || (io->Options & ~IT8888_ASPM_OPT_IGNORE_WRITE) ||
       (io->Mode == IT8888_ASPM_MODE_AUTO && !isa8888_aspm_times_ok(io->BusyMs, io->IdleMs))))
    return STATUS_INVALID_PARAMETER;

  WdfWaitLockAcquire(s->Lock, NULL);
  if (io->Flags & IT8888_ASPM_CLEAR_COUNTS) {
    s->Offs = s->Ons = s->Fails = s->LastSwitchUs = s->MaxSwitchUs = 0;
    s->Auto.wait_dma = s->Auto.wait_write = s->Auto.wait_gap = s->Auto.wait_stop = 0;
  }
  if ((io->Flags & IT8888_ASPM_SET_MODE) && io->Mode == IT8888_ASPM_MODE_AUTO) {
    USHORT lc = 0;
    int off = s->Auto.held;
    s->Options = io->Options;
    if (!s->Found || !s->Support) {
      st = STATUS_NOT_SUPPORTED;
    } else {
      /* No read while something is in the way: then the next use of the card
         writes "off" (nothing changes if it is) and it comes back after that. */
      if (!off && !AspmBlock(ctx) && AspmReadControl(ctx, &lc)) {
        if (lc & ASPM_BITS)
          s->BaseBits = (UCHAR)(lc & ASPM_BITS);
        else
          off = 1;
      }
      if (!s->BaseBits)
        st = STATUS_NOT_SUPPORTED;   /* off when the driver started and off now: nothing to put back */
    }
    if (NT_SUCCESS(st)) {
      isa8888_aspm_enable(&s->Auto, io->BusyMs, io->IdleMs, off, AspmNowMs());
      AspmStartTimer(ctx, io->IdleMs);
    }
  } else if (io->Flags & IT8888_ASPM_SET_MODE) {
    s->Options = io->Options;
    isa8888_aspm_disable(&s->Auto);
    if (isa8888_aspm_active(&s->Auto)) {
      uint32_t next = 0;
      /* the running timer may still have a long idle time to go */
      (VOID)WdfTimerStop(s->Timer, FALSE);
      s->TimerOn = FALSE;
      if (isa8888_aspm_tick(&s->Auto, AspmNowMs(), 0, AspmBlock(ctx), &next))
        isa8888_aspm_did_on(&s->Auto, AspmWriteBits(ctx, s->BaseBits));
      else if (next)
        AspmStartTimer(ctx, next);
    }
  }
  WdfWaitLockRelease(s->Lock);
  if (NT_SUCCESS(st)) {
    It8888Trace(ctx, IT8888_TRACE_INFO, 0xA5910000u | io->Flags,
                ((ULONGLONG)io->Mode << 32) | io->Options, ((ULONGLONG)io->BusyMs << 32) | io->IdleMs);
    It8888AspmGet(ctx, io);
  }
  return st;
}

#else

NTSTATUS It8888AspmInit(PDEVICE_CONTEXT ctx) { UNREFERENCED_PARAMETER(ctx); return STATUS_SUCCESS; }
VOID It8888AspmDetect(PDEVICE_CONTEXT ctx) { UNREFERENCED_PARAMETER(ctx); }
VOID It8888AspmPowerUp(PDEVICE_CONTEXT ctx) { UNREFERENCED_PARAMETER(ctx); }
VOID It8888AspmPowerDown(PDEVICE_CONTEXT ctx) { UNREFERENCED_PARAMETER(ctx); }
UCHAR It8888AspmBegin(PDEVICE_CONTEXT ctx, ULONG code) { UNREFERENCED_PARAMETER(ctx); UNREFERENCED_PARAMETER(code); return IT8888_ASPM_CALL_NONE; }
VOID It8888AspmEnd(PDEVICE_CONTEXT ctx, UCHAR call) { UNREFERENCED_PARAMETER(ctx); UNREFERENCED_PARAMETER(call); }
VOID It8888AspmGet(PDEVICE_CONTEXT ctx, PIT8888_ASPM out) { UNREFERENCED_PARAMETER(ctx); UNREFERENCED_PARAMETER(out); }
NTSTATUS It8888AspmSet(PDEVICE_CONTEXT ctx, PIT8888_ASPM io) { UNREFERENCED_PARAMETER(ctx); UNREFERENCED_PARAMETER(io); return STATUS_INVALID_DEVICE_REQUEST; }

#endif /* IT8888_ASPM_AUTO */
