#define WIN32_LEAN_AND_MEAN
#include "public.h"
#include <stdarg.h>
#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
#include <math.h>
#ifdef IT8888CTL_FAKE
#include "fake/it8888_fake.h" /* dry-run build: no driver, a simulated card */
#endif
/* Floppy controller logic shared with the dftfdc driver (geometry, C/H/S,
   command bytes): compiled into this file, so the build needs no new source. */
#include "../../../../../../core/fdc/fdc.c"
/* The PCI path to the IT8888 (bridge-path, bridge-open, alias): shared with the driver and it8dos. */
#include "../../../../../../core/hw/pci_path.c"
/* IT8888 config values (positive decode windows): core hw/it8888_cfg.c */
#include "../../../../../../core/hw/it8888_cfg.c"
/* The core floppy engine and its backend: it8888ctl_core.c (its own translation unit). */
#include "it8888ctl_core.h"
/* GF1 and PicoGUS register access, DRAM peek/poke: core cards/isa8888_gf1.c,
   on the port IOCTLs of this tool's handle (gb below). */
#include "../../../../../../core/cards/isa8888_gf1.c"
/* One setup per boot for every card, and which cards answer (cmd_setup): shared with DOS. */
#include "../../../../../../core/hw/setup.c"
#include "../../../../../../core/hw/recover.c"
#include "../../../../../../core/cards/isa8888_find.c"
#include "../../../../../../core/cards/isa8888_pnp.c"
#include "../../../../../../core/cards/isa8888_ortec.c"
#include "../../../../../../core/cards/isa8888_scsi.c"
#include "../../../../../../core/cards/isa8888_ide.c"
#include "../../../../../../core/cards/isa8888_multi.c"
#include "../../../../../../core/cards/isa8888_mke.c"
#include "../../../../../../core/cards/isa8888_pgus.c"
/* 8xxx = the selected card's port block (several cards) */
#include "card_ports.h"
#include "../../../../../../core/backends/sim/isa8888_crt.h"

static uint32_t u32(const char *s) { return (uint32_t)strtoul(s, NULL, 0); }
/* Rule 6 (2026-12-12, boots 17:27-18:30): a config cycle, or any access that
   makes the driver issue one or touch the DDMA window, must never be the next
   bus cycle after a WRITE to the SB ports (8220-822F).  Write to 22Ch then
   config: 3 of 3 wedged the IT8888 and the IT8893 (root port non-fatal error,
   the IT8893's own config dead, persistent; 100 ms of waiting does not clear
   it).  Write, one card read, then config: 12 of 12 clean.  Mechanism unknown.
   Every IOCTL of this tool passes through rule6_dioc: SB-range port writes set
   r6_wpend, card reads clear it, and before any IOCTL that is not a plain card
   access or host-memory-only, a pending write is followed by one timed read of
   822Ch (DSP write-buffer status; v4.1.1 sbdsp_read has no side effect there,
   unlike 22Eh which acknowledges the 8-bit IRQ).  Also at process exit (16:28
   froze at the next process's preflight after a final D3h write). */
static int sbst_slow(HANDLE h, double dt, const char *what);
static int sbst_dead;            /* (tentative; defined again below) */
static int fdc_dead;             /* (tentative; defined again below) */
static int sbst_nowin;           /* (tentative; defined again below) */
static int r6_block(HANDLE h, DWORD code);
static int r6_wpend;             /* the last card access was a write to 8220-822F */
static int r6_other;             /* the last card access was a write elsewhere in 8000-8FFF */
static uint16_t r6_wport;
static unsigned r6_guards;       /* guard reads done */
static int r6_off;               /* port-cfg-probe guard=0: reproduce the wedge on purpose */
static unsigned r6_gap_ms = 10;  /* off-bus wait from the guard read to the IOCTL (guardgap=) */
static int r6_tc;   /* set from a block end to its FINISH: no guard read (rule 2) */
static double r6_spun_ms;        /* total guardgap time: sbst_ms() leaves it out of every timed access */
static int r6_reg;
static HANDLE r6_h = INVALID_HANDLE_VALUE;
static void ddst_say(const char *fmt, ...);
static HANDLE ddst_log;
static int r6_card(uint16_t p) { return p >= 0x8000 && p <= 0x8FFF && !(p >= 0x8380 && p <= 0x83FF); }
static int r6_sb(uint16_t p) { return p >= 0x8220 && p <= 0x822F; }
static void r6_guard(HANDLE h, DWORD why);
static void r6_exit(void) {
  if (r6_wpend && sbst_dead)
    fprintf(stderr, "rule 6: WARNING - the last card access was a write to %04X and no read could follow it: "
                    "reboot (full power-off) before the next command; any config access now may hang\n", r6_wport);
  if (r6_wpend && !sbst_dead && r6_h != INVALID_HANDLE_VALUE && !r6_off) {
    fprintf(stderr, "rule 6: the last card access was a write to %04X: one read of 822C before exit\n", r6_wport);
    r6_guard(r6_h, 0xFFFFFFFFu);
  }
  if (r6_other)
    fprintf(stderr, "rule 6: WARNING - the last card access was a write to %04X and no safe read port is known there; "
                    "do not let a config access be the next cycle (read a port of that device first)\n", r6_wport);
}
/* every IOCTL: 8xxx is this card's port block (card_ports.h) */
static BOOL xl_dioc(HANDLE h, DWORD code, LPVOID in, DWORD inb, LPVOID out, DWORD outb, LPDWORD ret, LPOVERLAPPED ov) {
  static uint64_t buf[(XL_BUF + 7) / 8];
  uint16_t port = (code == IOCTL_IT8888_PORT_READ && in && inb >= sizeof(IT8888_PORT_ACCESS)) ? ((PIT8888_PORT_ACCESS)in)->Port : 0;
  BOOL ok = DeviceIoControl(h, code, xl_in(code, in, inb, buf), inb, out, outb, ret, ov);
  if (ok) xl_out(code, out, outb, port);
  return ok;
}
/* a port as rule 6 below knows it: 8xxx */
static uint16_t r6_norm(uint16_t p) { return xl_alias == 0x8000u ? p : xl_canon(xl_real(p)); }
static BOOL rule6_dioc(HANDLE h, DWORD code, LPVOID in, DWORD inb, LPVOID out, DWORD outb, LPDWORD ret, LPOVERLAPPED ov) {
  BOOL ok;
  r6_h = h;
  if (!r6_reg) { r6_reg = 1; atexit(r6_exit); }
  if ((code == IOCTL_IT8888_PORT_READ || code == IOCTL_IT8888_PORT_WRITE) && in && inb >= sizeof(IT8888_PORT_ACCESS) &&
      r6_card(r6_norm(((PIT8888_PORT_ACCESS)in)->Port))) {
    uint16_t port = r6_norm(((PIT8888_PORT_ACCESS)in)->Port);
    ok = xl_dioc(h, code, in, inb, out, outb, ret, ov);
    if (code == IOCTL_IT8888_PORT_WRITE) { r6_wpend = r6_sb(port); r6_other = !r6_sb(port); r6_wport = port; }
    else { r6_wpend = 0; r6_other = 0; }
    return ok;
  }
  if (code == IOCTL_IT8888_PORT_BATCH && in && inb >= sizeof(IT8888_PORT_BATCH_HEADER)) {
    PIT8888_PORT_BATCH_HEADER bh = (PIT8888_PORT_BATCH_HEADER)in;
    PIT8888_PORT_BATCH_OP op = (PIT8888_PORT_BATCH_OP)(bh + 1);
    int card_only = 1;
    uint32_t i;
    for (i = 0; i < bh->Count && (BYTE *)(op + i + 1) <= (BYTE *)in + inb; ++i) if (!r6_card(r6_norm(op[i].Port))) card_only = 0;
    if (!card_only && r6_wpend && !r6_off) { r6_guard(h, code); if (r6_block(h, code)) return FALSE; }
    ok = xl_dioc(h, code, in, inb, out, outb, ret, ov);
    if (bh->Count && (BYTE *)(op + bh->Count) <= (BYTE *)in + inb) {
      PIT8888_PORT_BATCH_OP l = &op[bh->Count - 1];
      uint16_t lp = r6_norm(l->Port);
      if (r6_card(lp)) {
        if (l->Flags & IT8888_BATCH_OP_WRITE) { r6_wpend = r6_sb(lp); r6_other = !r6_sb(lp); r6_wport = lp; }
        else { r6_wpend = 0; r6_other = 0; }
      }
    }
    return ok;
  }
  switch (code) {   /* host memory or driver state only: no bus cycle */
  case IOCTL_IT8888_DMA_ALLOC: case IOCTL_IT8888_DMA_FREE: case IOCTL_IT8888_DMA_INFO: case IOCTL_IT8888_DMA_FILL:
  case IOCTL_IT8888_DMA_DUMP: case IOCTL_IT8888_DMA_WRITE: case IOCTL_IT8888_DMA_CHECK: case IOCTL_IT8888_IRQ_STATUS:
  case IOCTL_IT8888_WAIT_IRQ: case IOCTL_IT8888_TRACE_GET: case IOCTL_IT8888_TRACE_CLEAR: case IOCTL_IT8888_GET_FEATURES:
  case IOCTL_IT8888_GET_STATE: case IOCTL_IT8888_GET_SAFETY: case IOCTL_IT8888_SET_SAFETY:
  case IOCTL_IT8888_GET_CARD: case IOCTL_IT8888_SET_CHANNELS: case IOCTL_IT8888_MEM_MAP:
  case IOCTL_IT8888_GET_ASPM: case IOCTL_IT8888_SET_ASPM:
  case IOCTL_IT8888_IRQ_FIND: case IOCTL_IT8888_IRQ_SET: case IOCTL_IT8888_IRQ_INFO: case IOCTL_IT8888_IRQ_ACK:
    return xl_dioc(h, code, in, inb, out, outb, ret, ov);
  default:
    break;
  }
  /* r6_tc: between a block end and its FINISH, rule 2 (DDMA_PROVEN_2026-12-01:
     the next access after a transfer completes is the finish) wins over rule 6:
     no guard read there.  2026-12-12 19:51: the only finish ever preceded by a
     card read froze; about 40 finishes with no read in between were clean. */
  if (r6_wpend && !r6_off && !r6_tc) { r6_guard(h, code); if (r6_block(h, code)) return FALSE; }
  return xl_dioc(h, code, in, inb, out, outb, ret, ov);
}
/* The guard read could not be done (a slow or refused access was already seen,
   or the guard read itself was slow): the write is still the last card cycle,
   so the IOCTL is not issued at all.  Same as the no-window stop: no FINISH. */
static int r6_block(HANDLE h, DWORD code) {
  (void)h;
  if (!r6_wpend) return 0;
  sbst_nowin = 1;
  if (ddst_log != INVALID_HANDLE_VALUE && ddst_log != NULL)
    ddst_say("rule 6: ioctl %08lX NOT issued: the last card access (write %04X) could not be followed by a read; reboot before the next command", code, r6_wport);
  else
    fprintf(stderr, "rule 6: ioctl %08lX not issued: the last card access (write %04X) could not be followed by a read\n", code, r6_wport);
  SetLastError(ERROR_IO_DEVICE);
  return 1;
}
static int sbst_lastw; /* defined with the SB stage code below; the guard read clears it */
static void r6_guard(HANDLE h, DWORD why) {
  IT8888_PORT_ACCESS a;
  DWORD r = 0;
  LARGE_INTEGER f, t0, t1;
  double ms;
  BOOL ok;
  int slow;
  if (sbst_dead) return;
  memset(&a, 0, sizeof(a)); a.Port = 0x822C; a.Width = 1;
  QueryPerformanceFrequency(&f); QueryPerformanceCounter(&t0);
  ok = xl_dioc(h, IOCTL_IT8888_PORT_READ, &a, sizeof(a), &a, sizeof(a), &r, NULL);
  QueryPerformanceCounter(&t1);
  ms = (double)(t1.QuadPart - t0.QuadPart) * 1000.0 / (double)f.QuadPart;
  /* 2026-12-14 (sb16=1 02:15, "1 of them right after another card write"):
     the guard read is a real card read, so the next write is not a
     back-to-back pair; the counter missed it (the 41h rate's last byte, the
     guard read, then the mixer prime 8224 = 82 with the card idle) */
  slow = ok && sbst_slow(h, ms, "the read after a card write");
  if (ok && !slow) { r6_wpend = 0; r6_other = 0; sbst_lastw = 0; }
  ++r6_guards;
  if (ddst_log != INVALID_HANDLE_VALUE && ddst_log != NULL && why != 0xFFFFFFFFu)
    ddst_say("rule 6: guard read 822C = %02X in %.3f ms (last card access was a write to %04X; next: ioctl %08lX)",
             (unsigned)(a.Value & 0xFF), ms, r6_wport, why);
  else
    fprintf(stderr, "rule 6: guard read 822C = %02X in %.3f ms\n", (unsigned)(a.Value & 0xFF), ms);
  if (!ok || slow) {
    if (ddst_log != INVALID_HANDLE_VALUE && ddst_log != NULL) ddst_say("rule 6: guard read %s: stopping", ok ? "SLOW" : "refused");
    sbst_dead = 1;
    return;
  }
  /* 2026-12-13 (boot 19:20, stage 7): write 07h, guard read, config ~4.5 ms
     later wedged; every clean read-then-config had 12-20 ms between the read
     and the config cycle.  Until the probes say more: stay off the bus for
     r6_gap_ms after the guard read (the log line above is inside it). */
  if (r6_gap_ms) {
    LARGE_INTEGER t2;
    do { QueryPerformanceCounter(&t2); }
    while ((double)(t2.QuadPart - t1.QuadPart) * 1000.0 / (double)f.QuadPart < (double)r6_gap_ms);
    r6_spun_ms += (double)(t2.QuadPart - t1.QuadPart) * 1000.0 / (double)f.QuadPart;
  }
}
#undef DeviceIoControl
#define DeviceIoControl rule6_dioc

/* Which card (2026-12-23): `card=` or IT8888_CARD; with one card neither is
   needed.  *rc = main's exit code when no device comes back: 1 no driver, 2 a
   card has to be named. */
static isa8888_card_id the_card;
static HANDLE open_dev(int *rc) {
#ifdef IT8888CTL_FAKE
  (void)rc;
  the_card.number = 1;
  return fake_open();
#else
  void *h = NULL;
  char err[512], num[16];
  int r = isa8888_win32_open_card(isa8888_getenv("IT8888_CARD"), &h, &the_card, err, sizeof(err));
  *rc = r > 0 ? 2 : 1;
  if (r != 0) {
    if (r > 0) fprintf(stderr, "%s\nor give it to it8888ctl: it8888ctl card=<which> <command>. Nothing was sent.\n", err);
    else fprintf(stderr, "open %s failed: %lu\n", IT8888_DEVICE_DOS_NAME, GetLastError());
    return INVALID_HANDLE_VALUE;
  }
  /* the fdc commands open the device again through the core backend: the same card */
  snprintf(num, sizeof(num), "%u", the_card.number);
  _putenv_s("IT8888_CARD", num);
  if (the_card.alias) xl_alias = the_card.alias;
  return (HANDLE)h;
#endif
}
/* 2026-12-14: plain words for the refusals the safety driver (features 10h-400h)
   gives.  None of them is a wedge: the driver refused before any bus cycle. */
static const char *drv_err_hint(DWORD e) {
  switch (e) {
  case ERROR_SHARING_VIOLATION:   /* 32: STATUS_SHARING_VIOLATION */
    return "the it8888vdma driver is in use by another program (DOSBox-X, another it8888ctl, or "
           "driver_safety_check.ps1 hold); nothing reached the bus. Close that program and run this again. Not a wedge";
  case ERROR_BUSY:                /* 170: STATUS_DEVICE_BUSY */
    return "busy: a DMA channel is armed, or a program exited with one still armed (see `it8888ctl state`). "
           "Nothing reached the bus. If one was left armed, power off at the wall before the next card use";
  case ERROR_BAD_COMMAND:         /* 22: STATUS_INVALID_DEVICE_STATE, the ASM1083 config lock */
    return "config lock (cfglock=on): a card has been used, so the driver sends no config cycle and no DDMA register "
           "access to the IT8888's bus. `it8888ctl safety cfglock=auto` opens it. Behind an ASM1083 the freeze came from "
           "fast-decode I/O windows; the driver now writes them as slow (docs/isa8888/asm1083.md)";
  case ERROR_ACCESS_DENIED:       /* 5: STATUS_ACCESS_DENIED from the channel allow mask */
    return "refused by the driver's DMA channel allow mask (`it8888ctl setup` allows the channels of the cards that answer); "
           "nothing reached the bus";
  case ERROR_INVALID_ADDRESS:     /* 487: STATUS_CONFLICTING_ADDRESSES, several cards */
    return "that is another ISA8888 card's PCI bus or port block; nothing reached the bus. Pick that card with card= "
           "(`it8888ctl cards`), or use this card's own block (`it8888ctl alias`)";
  case ERROR_RETRY:               /* 1237: STATUS_RETRY, Part E rule 6 in mode refuse */
    return "rule 6 (driver): a card write was not followed by a card read and the gap before this config/DMA call; "
           "the driver refused it and nothing reached the bus. A tool or bridge bug, not a wedge (`it8888ctl safety` shows the counts)";
  case ERROR_SEM_TIMEOUT:         /* 121: STATUS_IO_TIMEOUT, Part E slow latch */
    return "the driver measured a slow access (20 ms or more by default) and stopped all card access, or this "
           "arm/finish's first config read was slow; nothing more was sent. Treat it as a wedge: power off at the wall "
           "before the next card use (`it8888ctl safety` shows what was slow)";
  case ERROR_DEVICE_NOT_CONNECTED:  /* 1167: STATUS_DEVICE_NOT_CONNECTED, power lost */
    return "the PC slept, hibernated or started with Windows Fast Startup since the card setup, so the card has lost it; "
           "nothing reached the bus. After sleep run testbed\\recover.ps1; otherwise shut down and power off at the wall";
  default:
    return NULL;
  }
}
static BOOL ioctl(HANDLE h, DWORD code, void *in, DWORD inb, void *out,
                  DWORD outb, DWORD *ret) {
  DWORD r = 0;
  BOOL ok = DeviceIoControl(h, code, in, inb, out, outb, &r, NULL);
  if (ret)
    *ret = r;
  if (!ok) {
    DWORD e = GetLastError();
    const char *hint = drv_err_hint(e);
    fprintf(stderr, "ioctl 0x%08lx failed: %lu%s%s\n", code, e, hint ? ": " : "", hint ? hint : "");
    SetLastError(e);
  }
  return ok;
}
/* GET_STATE (hardware-free).  0 = read, -1 = an older driver (or the fake). */
static int drv_state(HANDLE h, IT8888_STATE *st) {
  DWORD r = 0;
  memset(st, 0, sizeof(*st));
  if (!DeviceIoControl(h, IOCTL_IT8888_GET_STATE, NULL, 0, st, sizeof(*st), &r, NULL) ||
      r < sizeof(*st) || st->Version != IT8888_STATE_VERSION)
    return -1;
  return 0;
}
/* 1 = another program owns the driver (message printed: exit 4, nothing sent).
   2 = the driver latched a slow access (Part E): exit 6, nothing sent.
   3 = the slot lost its power (sleep, Fast Startup): exit 7, nothing sent. */
#define POWER_LOST_TEXT "the PC slept, hibernated or started with Windows Fast Startup, so the card setup of this boot is gone. " \
  "After sleep run testbed\\recover.ps1; otherwise  shutdown /s /t 0 , power off at the wall for 30 s, and boot"
static int drv_busy(HANDLE h) {
  IT8888_STATE st;
  if (drv_state(h, &st) != 0)
    return 0;
  if (st.Flags & IT8888_STATE_SLOW_LATCHED) {
    printf("STOPPED: the it8888vdma driver measured a slow card access and stopped all card access. Nothing was sent.\n"
           "STOPPED: treat it as a wedge: power off at the wall before the next card use (`it8888ctl safety` shows what was slow).\n");
    fflush(stdout);
    return 2;
  }
  if (st.Flags & IT8888_STATE_POWER_LOST) {
    printf("POWER LOST: %s. Nothing was sent.\n", POWER_LOST_TEXT);
    fflush(stdout);
    return 3;
  }
  if ((st.Flags & IT8888_STATE_OWNED) && !(st.Flags & IT8888_STATE_CALLER_IS_OWNER)) {
    printf("BUSY: the it8888vdma driver is in use by another program (pid %u). Nothing was sent to the bus.\n"
           "BUSY: close it (DOSBox-X, another it8888ctl, or driver_safety_check.ps1 hold) and run this again. This is not a wedge.\n",
           (unsigned)st.OwnerProcessId);
    fflush(stdout);
    return 1;
  }
  if (st.Flags & IT8888_STATE_ABANDONED)
    printf("NOTE: process %u exited with DMA channel %u still armed (flags %08X); the driver refuses new arms and DMA "
           "buffer changes. Power off at the wall before the next card use (`it8888ctl state` shows it).\n",
           (unsigned)st.AbandonedProcessId, (unsigned)st.AbandonedChannel, (unsigned)st.AbandonedFlags);
  return 0;
}
static int drv_safety(HANDLE h, IT8888_SAFETY *s);
static void print_safety(const IT8888_SAFETY *s);
/* state (2026-12-14): GET_FEATURES + GET_STATE (+ GET_SAFETY) only, no bus
   cycle.  Exit 0 free or owned by nobody else, 4 another program owns the
   driver, 6 the driver's slow stop is latched (Part E), 7 the slot lost its
   power (sleep, Fast Startup), 5 an abandoned arm is
   recorded, 1 older driver. */
/* Driver version and IOCTL contract (GET_VERSION, no bus cycle).  Exit 0
   when the driver speaks a contract this tool was built for, 1 otherwise. */
static int cmd_version(HANDLE h) {
  IT8888_VERSION v;
  DWORD r = 0;
  memset(&v, 0, sizeof(v));
  printf("version: it8888ctl built for IOCTL contract %u\n", (unsigned)IT8888_CONTRACT_VERSION);
  if (!DeviceIoControl(h, IOCTL_IT8888_GET_VERSION, NULL, 0, &v, sizeof(v), &r, NULL) ||
      r < sizeof(v) || v.StructVersion != IT8888_VERSION_STRUCT) {
    printf("version: the driver does not report a contract (it predates contract 1): build and install it from this checkout\n");
    return 1;
  }
  printf("version: it8888vdma %u.%u.%u.%u, IOCTL contract %u (serves callers built for %u-%u), features %08X\n",
         (unsigned)v.Driver[0], (unsigned)v.Driver[1], (unsigned)v.Driver[2], (unsigned)v.Driver[3],
         (unsigned)v.Contract, (unsigned)v.ContractOldest, (unsigned)v.Contract, (unsigned)v.Features);
  if (!IT8888_CONTRACT_OK(IT8888_CONTRACT_VERSION, &v)) {
    printf("version: MISMATCH: build the driver and it8888ctl from the same checkout\n");
    return 1;
  }
  printf("version: compatible\n");
  return 0;
}
static int cmd_state(HANDLE h) {
  IT8888_STATE st;
  if (drv_state(h, &st) != 0) {
    printf("state: this driver has no GET_STATE (older driver, before features 10h-400h)\n");
    return 1;
  }
  printf("state: features %08X; owned=%s (pid %u)%s; armed=%s (ch %u, flags %08X); abandoned=%s (ch %u, flags %08X, pid %u, total %u)\n",
         (unsigned)st.Features, (st.Flags & IT8888_STATE_OWNED) ? "yes" : "no", (unsigned)st.OwnerProcessId,
         (st.Flags & IT8888_STATE_CALLER_IS_OWNER) ? " (this process)" : "",
         (st.Flags & IT8888_STATE_ARMED) ? "yes" : "no", (unsigned)st.ArmedChannel, (unsigned)st.ArmedFlags,
         (st.Flags & IT8888_STATE_ABANDONED) ? "YES" : "no", (unsigned)st.AbandonedChannel, (unsigned)st.AbandonedFlags,
         (unsigned)st.AbandonedProcessId, (unsigned)st.AbandonCount);
  printf("state: channel allow mask %02X; refused: not owner %u, channel %u, DMA free while armed %u\n",
         (unsigned)st.ChannelAllowMask, (unsigned)st.RefusedNotOwner, (unsigned)st.RefusedChannel, (unsigned)st.RefusedFreeArmed);
  {
    IT8888_SAFETY s;
    if (drv_safety(h, &s) == 0)
      print_safety(&s);
  }
  if ((st.Flags & IT8888_STATE_OWNED) && !(st.Flags & IT8888_STATE_CALLER_IS_OWNER)) {
    printf("BUSY: in use by another program (pid %u); not a wedge\n", (unsigned)st.OwnerProcessId);
    return 4;
  }
  if (st.Features & IT8888_FEATURE_POWER_WATCH)
    printf("state: power lost %s (%u since the driver started, %u call(s) refused); recoveries that worked %u\n",
           (st.Flags & IT8888_STATE_POWER_LOST) ? "YES" : "no", (unsigned)st.PowerLostCount, (unsigned)st.RefusedPowerLost,
           (unsigned)st.RecoverCount);
  if (st.Flags & IT8888_STATE_SLOW_LATCHED) {
    printf("SLOW STOP: the driver latched a slow access and refuses all card access: power off at the wall before the next card use\n");
    return 6;
  }
  if (st.Flags & IT8888_STATE_POWER_LOST) {
    printf("POWER LOST: %s\n", POWER_LOST_TEXT);
    return 7;
  }
  if (st.Flags & IT8888_STATE_ABANDONED) {
    printf("ABANDONED ARM: a program exited with DMA channel %u armed: power off at the wall before the next card use\n",
           (unsigned)st.AbandonedChannel);
    return 5;
  }
  return 0;
}

/* Part E: GET_SAFETY / SET_SAFETY (no bus cycle).  0 = read, -1 = older driver. */
static int drv_safety(HANDLE h, IT8888_SAFETY *s) {
  DWORD r = 0;
  memset(s, 0, sizeof(*s));
  if (!DeviceIoControl(h, IOCTL_IT8888_GET_SAFETY, NULL, 0, s, sizeof(*s), &r, NULL) ||
      r < sizeof(*s) || s->Version != IT8888_SAFETY_VERSION)
    return -1;
  return 0;
}
static const char *acc_kind(unsigned k) {
  switch (k) {
  case IT8888_ACC_PORT_READ: return "port read";
  case IT8888_ACC_PORT_WRITE: return "port write";
  case IT8888_ACC_CFG_READ: return "config read";
  case IT8888_ACC_CFG_WRITE: return "config write";
  case IT8888_ACC_MEM_READ: return "memory read, segment";
  case IT8888_ACC_MEM_WRITE: return "memory write, segment";
  default: return "-";
  }
}
static void print_safety(const IT8888_SAFETY *s) {
  static const char *const r6m[] = {"off", "count", "refuse"};
  printf("safety: rule 6 %s (gap %.1f ms): checked %u, no read %u, short gap %u, refused %u, finish with a write pending %u",
         s->Rule6Mode < 3 ? r6m[s->Rule6Mode] : "?", s->Rule6GapUs / 1000.0, (unsigned)s->Rule6Checks,
         (unsigned)s->Rule6NoRead, (unsigned)s->Rule6ShortGap, (unsigned)s->Rule6Refused, (unsigned)s->Rule6FinishPending);
  if (s->Rule6NoRead || s->Rule6ShortGap)
    printf("; last: write %04X then IOCTL function %03X", (unsigned)s->Rule6LastPort, (unsigned)s->Rule6LastFunction);
  printf("%s\n", (s->Flags & IT8888_SAFETY_F_RULE6_PENDING) ? "; a card write is pending now" : "");
  printf("safety: timing %s (slow at %.1f ms): accesses %u, slowest %u us (%s %04X), slow %u",
         s->SlowMode == IT8888_SLOW_LATCH ? "latch" : "record", s->SlowUs / 1000.0, (unsigned)s->Accesses,
         (unsigned)s->MaxUs, acc_kind(s->MaxKind), (unsigned)s->MaxWhere, (unsigned)s->SlowCount);
  if (s->SlowCount)
    printf(" (last %u us, %s %04X)", (unsigned)s->SlowLastUs, acc_kind(s->SlowLastKind), (unsigned)s->SlowLastWhere);
  printf(", slow gate %u, refused while stopped %u, stopped %u times; %s\n", (unsigned)s->GateStops,
         (unsigned)s->SlowRefused, (unsigned)s->LatchCount,
         (s->Flags & IT8888_SAFETY_F_LATCHED) ? "STOPPED NOW (power off before the next card use)" : "not stopped");
  if (s->Reserved[0] & IT8888_CFGLOCK_PRESENT) {
    static const char *const clm[] = {"auto", "off", "on"};
    unsigned m = (s->Reserved[0] >> 8) & 0xFF;
    printf("safety: config lock %s (bridge above the IT8888 %s an ASM1083/1085): %s; reads from the copy %u, "
           "no-change writes skipped %u, refused %u\n",
           m < 3 ? clm[m] : "?", (s->Reserved[0] & IT8888_CFGLOCK_ASM108X) ? "is" : "is not",
           !(s->Reserved[0] & IT8888_CFGLOCK_LOCKED) ? "open (no card access yet, config cycles go to the bus)"
           : (s->Reserved[0] & IT8888_CFGLOCK_COPY_VALID) ? "CLOSED (a card was accessed: no config cycle goes to the IT8888's bus)"
           : "CLOSED, and the copy is not valid (the IT8888 did not answer when the lock closed)",
           (unsigned)s->Reserved[1], (unsigned)s->Reserved[3], (unsigned)s->Reserved[2]);    if (s->Reserved[0] & IT8888_CFGLOCK_SLOW_DECODE)
      printf("safety: slow decode (ASM1083/1085 only): %s; fast I/O windows written as slow so far: %u\n",
             (s->Reserved[0] & IT8888_CFGLOCK_ASM108X) ? "on, the config lock stays open in auto mode" : "not needed here",
             (unsigned)(s->Reserved[0] >> 16));
    else if (s->Reserved[0] & IT8888_CFGLOCK_ASM108X)
      printf("safety: this driver does not change fast I/O windows to slow: behind an ASM1083 set the windows with A.. values, "
             "not E.. (docs/isa8888/asm1083.md)\n");
  }
}
/* safety [rule6=off|count|refuse] [gap=ms] [slow=record|latch] [slowms=N]
          [clear=latch|counts|all]
   Changes the driver's checks only (Part E), never the bus.  Global until
   changed or the driver restarts.  Exit 0, 1 older driver or refused, 2 usage,
   6 the stop is latched. */
static int cmd_safety(HANDLE h, int ac, char **av) {
  IT8888_SAFETY s;
  DWORD r = 0;
  int i;
  if (drv_safety(h, &s) != 0) {
    printf("safety: this driver has no GET_SAFETY (older driver, before features 800h/1000h)\n");
    return 1;
  }
  memset(&s, 0, sizeof(s));
  s.Version = IT8888_SAFETY_VERSION;
  for (i = 2; i < ac; ++i) {
    const char *a = av[i];
    if (!strcmp(a, "rule6=off")) { s.Flags |= IT8888_SAFETY_SET_RULE6_MODE; s.Rule6Mode = IT8888_RULE6_OFF; }
    else if (!strcmp(a, "rule6=count")) { s.Flags |= IT8888_SAFETY_SET_RULE6_MODE; s.Rule6Mode = IT8888_RULE6_COUNT; }
    else if (!strcmp(a, "rule6=refuse")) { s.Flags |= IT8888_SAFETY_SET_RULE6_MODE; s.Rule6Mode = IT8888_RULE6_REFUSE; }
    else if (!strncmp(a, "gap=", 4)) { s.Flags |= IT8888_SAFETY_SET_RULE6_GAP; s.Rule6GapUs = (uint32_t)(atof(a + 4) * 1000.0); }
    else if (!strcmp(a, "slow=record")) { s.Flags |= IT8888_SAFETY_SET_SLOW_MODE; s.SlowMode = IT8888_SLOW_RECORD; }
    else if (!strcmp(a, "slow=latch")) { s.Flags |= IT8888_SAFETY_SET_SLOW_MODE; s.SlowMode = IT8888_SLOW_LATCH; }
    else if (!strncmp(a, "slowms=", 7)) { s.Flags |= IT8888_SAFETY_SET_SLOW_US; s.SlowUs = (uint32_t)(atof(a + 7) * 1000.0); }
    else if (!strcmp(a, "cfglock=auto")) { s.Flags |= IT8888_SAFETY_SET_CFGLOCK; s.Reserved[0] = IT8888_CFGLOCK_MODE_AUTO; }
    else if (!strcmp(a, "cfglock=off")) { s.Flags |= IT8888_SAFETY_SET_CFGLOCK; s.Reserved[0] = IT8888_CFGLOCK_MODE_OFF; }
    else if (!strcmp(a, "cfglock=on")) { s.Flags |= IT8888_SAFETY_SET_CFGLOCK; s.Reserved[0] = IT8888_CFGLOCK_MODE_ON; }
    else if (!strcmp(a, "clear=latch")) s.Flags |= IT8888_SAFETY_CLEAR_LATCH;
    else if (!strcmp(a, "clear=counts")) s.Flags |= IT8888_SAFETY_CLEAR_COUNTS;
    else if (!strcmp(a, "clear=all")) s.Flags |= IT8888_SAFETY_CLEAR_LATCH | IT8888_SAFETY_CLEAR_COUNTS;
    else {
      printf("safety: unknown option %s\n"
             "usage: safety [rule6=off|count|refuse] [gap=ms 0-100] [slow=record|latch] [slowms=1-100] [clear=latch|counts|all] [cfglock=auto|off|on]\n", a);
      return 2;
    }
  }
  if (s.Flags) {
    if ((s.Flags & IT8888_SAFETY_SET_CFGLOCK) && s.Reserved[0] == IT8888_CFGLOCK_MODE_OFF)
      printf("safety: config lock off. Behind an ASM1083, a cycle through a fast-decode I/O window followed by a config cycle freezes the PC.\n");
    if (s.Flags & IT8888_SAFETY_CLEAR_LATCH)
      printf("safety: clearing the driver's slow stop. It does not make the card safe: after a real slow access, power off.\n");
    if (!ioctl(h, IOCTL_IT8888_SET_SAFETY, &s, sizeof(s), &s, sizeof(s), &r) || r < sizeof(s))
      return 1;
  } else if (drv_safety(h, &s) != 0) {
    return 1;
  }
  print_safety(&s);
  return (s.Flags & IT8888_SAFETY_F_LATCHED) ? 6 : 0;
}
/* The first config cycle to the IT8888 after any I/O cycle to it returns
   all-ones (writes: see ddma-precheck first-read2), the next one works
   (first-read, 2026-12-12).  One throw-away driver-path read of 00h before
   config reads or writes that matter. */
static void cfg_settle(HANDLE h) {
  IT8888_CFG_ACCESS a = {0x00, 4, 0, 0};
  DWORD r = 0;
  (void)DeviceIoControl(h, IOCTL_IT8888_CFG_READ, &a, sizeof(a), &a, sizeof(a), &r, NULL);
}
static void print_info(IT8888_INFO *i) {
  printf("IT8888 info\n vendor:device %04x:%04x rev %02x started %u\n",
         i->VendorId, i->DeviceId, i->RevisionId, i->Started);
  printf(" cmd/status 0x%08x pci_status 0x%04x\n", i->PciCommandStatus,
         i->LastPciStatus);
  printf(" cfg40=%08x cfg44=%08x cfg48=%08x cfg4c=%08x cfg50=%08x cfg54=%08x\n",
         i->Cfg40, i->Cfg44, i->Cfg48, i->Cfg4C, i->Cfg50, i->Cfg54);
  printf(" ddma bases: ");
  for (int n = 0; n < 8; n++)
    printf("ch%d=%04x ", n, i->DdmaBase[n]);
  printf("\n");
  printf(" dma logical=0x%llx size=%u irq_count=%u\n",
         (unsigned long long)i->DmaLogicalAddress, i->DmaSize, i->IrqCount);
}
static int cmd_info(HANDLE h) {
  IT8888_INFO i;
  DWORD r;
  cfg_settle(h);
  if (!ioctl(h, IOCTL_IT8888_GET_INFO, NULL, 0, &i, sizeof(i), &r))
    return 1;
  print_info(&i);
  return 0;
}
static int cmd_dumpcfg(HANDLE h) {
  cfg_settle(h);
  for (int off = 0; off < 256; off += 16) {
    printf("%02x: ", off);
    for (int j = 0; j < 16; j += 4) {
      IT8888_CFG_ACCESS a = {0};
      a.Offset = (uint16_t)(off + j);
      a.Width = 4;
      DWORD r;
      if (!ioctl(h, IOCTL_IT8888_CFG_READ, &a, sizeof(a), &a, sizeof(a), &r))
        return 1;
      printf("%08x ", a.Value);
    }
    printf("\n");
  }
  return 0;
}
static int cmd_cfgread(HANDLE h, int ac, char **av) {
  if (ac < 4) {
    puts("cfgread <off> <width>");
    return 2;
  }
  IT8888_CFG_ACCESS a = {0};
  a.Offset = (uint16_t)u32(av[2]);
  a.Width = (uint8_t)u32(av[3]);
  DWORD r;
  cfg_settle(h);
  if (!ioctl(h, IOCTL_IT8888_CFG_READ, &a, sizeof(a), &a, sizeof(a), &r))
    return 1;
  printf("cfg[%x/%u]=0x%x\n", a.Offset, a.Width, a.Value);
  return 0;
}
static int cmd_cfgwrite(HANDLE h, int ac, char **av) {
  if (ac < 5) {
    puts("cfgwrite <off> <width> <value> [fast]   fast: keep a fast window behind an ASM1083 (recovery test only: the next\n"
         "                                          config read after a card access through it times out)");
    return 2;
  }
  IT8888_CFG_ACCESS a = {0};
  a.Offset = (uint16_t)u32(av[2]);
  a.Width = (uint8_t)u32(av[3]);
  a.Value = u32(av[4]);
  DWORD r;
  if (ac > 5) {
    if (strcmp(av[5], "fast")) { fprintf(stderr, "cfgwrite: what is '%s'?\n", av[5]); return 2; }
    a.Reserved = IT8888_CFG_FLAG_KEEP_SPEED;
  }
  cfg_settle(h);
  if (!ioctl(h, IOCTL_IT8888_CFG_WRITE, &a, sizeof(a), NULL, 0, &r))
    return 1;
  return 0;
}
/*
 * window <reg> <base> <bytes> [fast|medium|slow]
 * One IT8888 positive decode window (58h-6Ch) from core isa8888_cfg_pos_decode,
 * written as cfgwrite <reg> 4 <word> would (the driver writes fast as slow
 * behind an ASM1083).  `window 0x60 0x87F0 8` is cfgwrite 0x60 4 0xE30087F0.
 */
static int cmd_window(HANDLE h, int ac, char **av) {
  uint32_t reg, base, bytes, word;
  uint8_t sz = 0, speed = ISA8888_POS_IO_SPEED_FAST;
  char *w[5], val[16];
  if (ac < 5) {
    puts("window <reg 58|5C|60|64|68|6C> <base> <bytes 1-128, power of 2> [fast|medium|slow]");
    puts("example: window 0x60 0x87F0 8   (FDC 3F0h-3F7h at 87F0h: cfgwrite 0x60 4 0xE30087F0)");
    return 2;
  }
  reg = u32(av[2]); base = u32(av[3]); bytes = u32(av[4]);
  if (ac > 5) {
    if (!_stricmp(av[5], "fast")) speed = 3;
    else if (!_stricmp(av[5], "medium")) speed = 2;
    else if (!_stricmp(av[5], "slow")) speed = 1;
    else { fprintf(stderr, "speed must be fast, medium or slow, got '%s'\n", av[5]); return 2; }
  }
  while (sz < 16 && (1ul << sz) < bytes) sz++;
  if (reg < 0x58 || reg > 0x6C || (reg & 3) || base > 0xFFFF || bytes == 0 || bytes > 128 ||
      (1ul << sz) != bytes || (base & (bytes - 1))) {
    fprintf(stderr, "window: reg must be 58h-6Ch (dword), bytes a power of 2 up to 128, base a multiple of bytes\n");
    return 2;
  }
  word = isa8888_cfg_pos_decode((uint16_t)base, sz, speed, 0);
  printf("window %02X: %04X-%04X %s -> %08X\n", (unsigned)reg, (unsigned)base,
         (unsigned)(base + bytes - 1), speed == 3 ? "fast" : speed == 2 ? "medium" : "slow", (unsigned)word);
  snprintf(val, sizeof val, "0x%08X", (unsigned)word);
  w[0] = av[0]; w[1] = "cfgwrite"; w[2] = av[2]; w[3] = "4"; w[4] = val;
  return cmd_cfgwrite(h, 5, w);
}
static int cmd_in(HANDLE h, int ac, char **av) {
  if (ac < 4) {
    puts("in <port> <width>");
    return 2;
  }
  IT8888_PORT_ACCESS a = {0};
  a.Port = (uint16_t)u32(av[2]);
  a.Width = (uint8_t)u32(av[3]);
  DWORD r;
  if (!ioctl(h, IOCTL_IT8888_PORT_READ, &a, sizeof(a), &a, sizeof(a), &r))
    return 1;
  printf("in[%x/%u]=0x%x\n", a.Port, a.Width, a.Value);
  return 0;
}
static int cmd_out(HANDLE h, int ac, char **av) {
  if (ac < 5) {
    puts("out <port> <width> <value>");
    return 2;
  }
  IT8888_PORT_ACCESS a = {0};
  a.Port = (uint16_t)u32(av[2]);
  a.Width = (uint8_t)u32(av[3]);
  a.Value = u32(av[4]);
  DWORD r;
  if (!ioctl(h, IOCTL_IT8888_PORT_WRITE, &a, sizeof(a), NULL, 0, &r))
    return 1;
  return 0;
}
static int alias_auto(HANDLE h, int verbose);   /* bridge section */
static int cmd_init(HANDLE h) {
  DWORD r;
  /* the alias block first: INIT_DEFAULT places the DDMA windows in it */
  if (alias_auto(h, 1) < 0) return 1;
  cfg_settle(h);   /* init starts with a read-modify-write of the command register */
  return ioctl(h, IOCTL_IT8888_INIT_DEFAULT, NULL, 0, NULL, 0, &r) ? 0 : 1;
}
static int cmd_dma_alloc(HANDLE h, int ac, char **av) {
  if (ac < 3) {
    puts("dma-alloc <bytes> [flags]");
    puts("  flags: 0x1 = below 16 MiB contiguous physical memory");
    return 2;
  }
  IT8888_DMA_ALLOC_REQUEST in = {0};
  in.Size = u32(av[2]);
  in.Reserved = (ac > 3) ? u32(av[3]) : 0;
  IT8888_DMA_INFO out;
  DWORD r;
  if (!ioctl(h, IOCTL_IT8888_DMA_ALLOC, &in, sizeof(in), &out, sizeof(out), &r))
    return 1;
  printf("buf %u size %u logical 0x%llx kva 0x%llx%s\n",
         out.BufferId, out.Size,
         (unsigned long long)out.LogicalAddress,
         (unsigned long long)out.KernelVaForDebug,
         (in.Reserved & IT8888_DMA_ALLOC_FLAG_BELOW_16M) ?
           ((out.LogicalAddress < 0x01000000ULL) ? " OK<16M" : " BAD>=16M") : "");
  return 0;
}

static int cmd_dma_alloc_low(HANDLE h, int ac, char **av) {
  if (ac < 3) {
    puts("dma-alloc-low <bytes>");
    return 2;
  }
  IT8888_DMA_ALLOC_REQUEST in = {0};
  in.Size = u32(av[2]);
  in.Reserved = IT8888_DMA_ALLOC_FLAG_BELOW_16M;
  IT8888_DMA_INFO out;
  DWORD r;
  if (!ioctl(h, IOCTL_IT8888_DMA_ALLOC, &in, sizeof(in), &out, sizeof(out), &r))
    return 1;
  printf("LOW buf %u size %u logical 0x%llx kva 0x%llx %s\n",
         out.BufferId, out.Size,
         (unsigned long long)out.LogicalAddress,
         (unsigned long long)out.KernelVaForDebug,
         (out.LogicalAddress < 0x01000000ULL) ? "OK<16M" : "BAD>=16M");
  return (out.LogicalAddress < 0x01000000ULL) ? 0 : 3;
}

static int cmd_dma_ramp(HANDLE h, int ac, char **av) {
  if (ac < 4) {
    puts("dma-ramp <offset> <count> [start] [step]");
    puts("fills host DMA buffer through IOCTL_IT8888_DMA_WRITE with byte ramp");
    puts("example: dma-ramp 0 4096");
    return 2;
  }

  uint32_t offset = u32(av[2]);
  uint32_t count = u32(av[3]);
  uint8_t start = (ac > 4) ? (uint8_t)u32(av[4]) : 0x00;
  uint8_t step = (ac > 5) ? (uint8_t)u32(av[5]) : 0x01;

  if (count == 0 || count > IT8888_DMA_WRITE_MAX) {
    fprintf(stderr, "count must be 1..%u\n", (unsigned)IT8888_DMA_WRITE_MAX);
    return 2;
  }

  IT8888_DMA_WRITE *wr = (IT8888_DMA_WRITE*)calloc(1, sizeof(*wr));
  if (!wr) {
    fprintf(stderr, "out of memory\n");
    return 1;
  }

  wr->Offset = offset;
  wr->Count = count;

  uint8_t v = start;
  for (uint32_t i = 0; i < count; ++i) {
    wr->Data[i] = v;
    v = (uint8_t)(v + step);
  }

  DWORD r;
  int ok = ioctl(h, IOCTL_IT8888_DMA_WRITE, wr, sizeof(*wr), NULL, 0, &r);
  free(wr);

  if (!ok)
    return 1;

  printf("dma-ramp offset=0x%x count=%u start=0x%02x step=0x%02x\n",
         offset, count, start, step);
  return 0;
}
static int cmd_dma_info(HANDLE h) {
  IT8888_DMA_INFO out;
  DWORD r;
  if (!ioctl(h, IOCTL_IT8888_DMA_INFO, NULL, 0, &out, sizeof(out), &r))
    return 1;
  printf("buf %u size %u logical 0x%llx kva 0x%llx\n", out.BufferId, out.Size,
         (unsigned long long)out.LogicalAddress,
         (unsigned long long)out.KernelVaForDebug);
  return 0;
}

static int cmd_dma_fill(HANDLE h, int ac, char **av)
{
    if (ac < 5) {
        puts("dma-fill <offset> <count> <byte>");
        return 2;
    }

    IT8888_DMA_MEMOP op;
    memset(&op, 0, sizeof(op));
    op.Offset = u32(av[2]);
    op.Count = u32(av[3]);
    op.Value = (uint8_t)u32(av[4]);

    DWORD r;
    if (!ioctl(h, IOCTL_IT8888_DMA_FILL, &op, sizeof(op), NULL, 0, &r))
        return 1;

    printf("filled offset=0x%x count=%u value=0x%02x\n",
           op.Offset, op.Count, op.Value);
    return 0;
}

static void print_hex_ascii(uint32_t base, const uint8_t *p, uint32_t n)
{
    for (uint32_t i = 0; i < n; i += 16) {
        printf("%08x: ", base + i);

        for (uint32_t j = 0; j < 16; ++j) {
            if (i + j < n)
                printf("%02x ", p[i + j]);
            else
                printf("   ");
        }

        printf(" |");

        for (uint32_t j = 0; j < 16 && i + j < n; ++j) {
            uint8_t c = p[i + j];
            putchar((c >= 32 && c <= 126) ? c : '.');
        }

        printf("|\n");
    }
}

static int cmd_dma_dump(HANDLE h, int ac, char **av)
{
    if (ac < 4) {
        puts("dma-dump <offset> <count>");
        return 2;
    }

    IT8888_DMA_DUMP d;
    memset(&d, 0, sizeof(d));
    d.Offset = u32(av[2]);
    d.Count = u32(av[3]);

    if (d.Count > IT8888_DMA_DUMP_MAX) {
        fprintf(stderr, "count too large, max %u\n", IT8888_DMA_DUMP_MAX);
        return 2;
    }

    DWORD r;
    if (!ioctl(h, IOCTL_IT8888_DMA_DUMP, &d, sizeof(d), &d, sizeof(d), &r))
        return 1;

    printf("dump offset=0x%x count=%u\n", d.Offset, d.Count);
    print_hex_ascii(d.Offset, d.Data, d.Count);
    return 0;
}

static int cmd_dma_check(HANDLE h, int ac, char **av)
{
    if (ac < 5) {
        puts("dma-check <offset> <count> <byte>");
        return 2;
    }

    IT8888_DMA_CHECK c;
    memset(&c, 0, sizeof(c));
    c.Offset = u32(av[2]);
    c.Count = u32(av[3]);
    c.Expected = (uint8_t)u32(av[4]);

    DWORD r;
    if (!ioctl(h, IOCTL_IT8888_DMA_CHECK, &c, sizeof(c), &c, sizeof(c), &r))
        return 1;

    printf("check offset=0x%x count=%u expected=0x%02x mismatches=%u",
           c.Offset, c.Count, c.Expected, c.MismatchCount);

    if (c.MismatchCount)
        printf(" first_mismatch=0x%x actual=0x%02x",
               c.FirstMismatchOffset, c.FirstActual);

    printf("\n");
    return c.MismatchCount ? 3 : 0;
}

static int cmd_ddma_r8(HANDLE h, int ac, char **av)
{
    if (ac < 4) {
        puts("ddma-r8 <channel> <offset>");
        return 2;
    }

    IT8888_DDMA_REG8 op;
    memset(&op, 0, sizeof(op));
    op.Channel = (uint8_t)u32(av[2]);
    op.Offset = (uint8_t)u32(av[3]);

    DWORD r;
    if (!ioctl(h, IOCTL_IT8888_DDMA_R8, &op, sizeof(op), &op, sizeof(op), &r))
        return 1;

    printf("ddma-r8 ch=%u off=0x%02x base=0x%04x port=0x%04x value=0x%02x\n",
           op.Channel, op.Offset, op.Base, op.Port, op.Value);
    return 0;
}

static int cmd_ddma_w8(HANDLE h, int ac, char **av)
{
    if (ac < 5) {
        puts("ddma-w8 <channel> <offset> <value>");
        return 2;
    }

    IT8888_DDMA_REG8 op;
    memset(&op, 0, sizeof(op));
    op.Channel = (uint8_t)u32(av[2]);
    op.Offset = (uint8_t)u32(av[3]);
    op.Value = (uint8_t)u32(av[4]);

    DWORD r;
    if (!ioctl(h, IOCTL_IT8888_DDMA_W8, &op, sizeof(op), &op, sizeof(op), &r))
        return 1;

    printf("ddma-w8 ch=%u off=0x%02x base=0x%04x port=0x%04x value=0x%02x\n",
           op.Channel, op.Offset, op.Base, op.Port, op.Value);
    return 0;
}

enum {
    IT8888CTL_DDMA_REG_ADDR0     = 0x00,
    IT8888CTL_DDMA_REG_ADDR1     = 0x01,
    IT8888CTL_DDMA_REG_ADDR2     = 0x02,
    IT8888CTL_DDMA_REG_ADDR3     = 0x03,
    IT8888CTL_DDMA_REG_COUNT0    = 0x04,
    IT8888CTL_DDMA_REG_COUNT1    = 0x05,
    IT8888CTL_DDMA_REG_COMMAND   = 0x08,
    IT8888CTL_DDMA_REG_REQUEST   = 0x09,
    IT8888CTL_DDMA_REG_MODE      = 0x0B,
    IT8888CTL_DDMA_REG_MASTERCLR = 0x0D,
    IT8888CTL_DDMA_REG_MASK      = 0x0F
};

static uint16_t rd16u(const uint8_t *p, uint32_t off)
{
    return (uint16_t)(p[off] | ((uint16_t)p[off + 1] << 8));
}

static uint32_t rd32u(const uint8_t *p, uint32_t off)
{
    return (uint32_t)p[off] |
           ((uint32_t)p[off + 1] << 8) |
           ((uint32_t)p[off + 2] << 16) |
           ((uint32_t)p[off + 3] << 24);
}

static void print_pci_cfg_hex(const uint8_t *p)
{
    for (uint32_t off = 0; off < 256; off += 16) {
        printf("%02x:", off);
        for (uint32_t i = 0; i < 16; i += 4) {
            printf(" %08x", rd32u(p, off + i));
        }
        printf("\n");
    }
}

static void print_bridge_decode(const uint8_t *p)
{
    uint8_t baseClass = p[0x0B];
    uint8_t subClass  = p[0x0A];
    uint8_t progIf    = p[0x09];

    printf("\nclass=%02x subclass=%02x progif=%02x\n", baseClass, subClass, progIf);

    if (baseClass != 0x06 || subClass != 0x04) {
        printf("not a PCI-to-PCI bridge Type-1 decode target\n");
        return;
    }

    uint8_t pri = p[0x18];
    uint8_t sec = p[0x19];
    uint8_t sub = p[0x1A];
    uint8_t secLat = p[0x1B];

    uint8_t ioBaseRaw = p[0x1C];
    uint8_t ioLimitRaw = p[0x1D];
    uint16_t secStatus = rd16u(p, 0x1E);

    uint16_t memBaseRaw = rd16u(p, 0x20);
    uint16_t memLimitRaw = rd16u(p, 0x22);
    uint16_t preBaseRaw = rd16u(p, 0x24);
    uint16_t preLimitRaw = rd16u(p, 0x26);
    uint32_t preBaseUpper = rd32u(p, 0x28);
    uint32_t preLimitUpper = rd32u(p, 0x2C);

    uint16_t ioBaseUpper = rd16u(p, 0x30);
    uint16_t ioLimitUpper = rd16u(p, 0x32);
    uint16_t bridgeCtl = rd16u(p, 0x3E);

    printf("bridge buses: primary=%u secondary=%u subordinate=%u sec_latency=%u\n",
           pri, sec, sub, secLat);

    printf("secondary_status=0x%04x bridge_control=0x%04x\n", secStatus, bridgeCtl);

    printf("raw io_base=0x%02x io_limit=0x%02x io_base_upper=0x%04x io_limit_upper=0x%04x\n",
           ioBaseRaw, ioLimitRaw, ioBaseUpper, ioLimitUpper);

    if ((ioBaseRaw & 0x0F) == 0x01 || (ioLimitRaw & 0x0F) == 0x01) {
        uint32_t ioBase = ((uint32_t)ioBaseUpper << 16) | ((uint32_t)(ioBaseRaw & 0xF0) << 8);
        uint32_t ioLimit = ((uint32_t)ioLimitUpper << 16) | ((uint32_t)(ioLimitRaw & 0xF0) << 8) | 0x0FFFu;

        if ((ioBaseRaw & 0xF0) > (ioLimitRaw & 0xF0) && ioBaseUpper == ioLimitUpper) {
            printf("I/O window appears disabled or inverted: base=0x%08x limit=0x%08x\n", ioBase, ioLimit);
        } else {
            printf("I/O window decoded: 0x%08x-0x%08x\n", ioBase, ioLimit);
            printf("contains 0x0220: %s\n", (ioBase <= 0x220 && 0x220 <= ioLimit) ? "YES" : "NO");
            printf("contains 0x0330: %s\n", (ioBase <= 0x330 && 0x330 <= ioLimit) ? "YES" : "NO");
            printf("contains 0x0388: %s\n", (ioBase <= 0x388 && 0x388 <= ioLimit) ? "YES" : "NO");
            printf("contains 0x8390: %s\n", (ioBase <= 0x8390 && 0x8390 <= ioLimit) ? "YES" : "NO");
        }
    } else {
        uint32_t ioBase = ((uint32_t)(ioBaseRaw & 0xF0) << 8);
        uint32_t ioLimit = ((uint32_t)(ioLimitRaw & 0xF0) << 8) | 0x0FFFu;

        if ((ioBaseRaw & 0xF0) > (ioLimitRaw & 0xF0)) {
            printf("I/O window appears disabled or inverted: base=0x%08x limit=0x%08x\n", ioBase, ioLimit);
        } else {
            printf("I/O window decoded: 0x%08x-0x%08x\n", ioBase, ioLimit);
            printf("contains 0x0220: %s\n", (ioBase <= 0x220 && 0x220 <= ioLimit) ? "YES" : "NO");
            printf("contains 0x0330: %s\n", (ioBase <= 0x330 && 0x330 <= ioLimit) ? "YES" : "NO");
            printf("contains 0x0388: %s\n", (ioBase <= 0x388 && 0x388 <= ioLimit) ? "YES" : "NO");
            printf("contains 0x8390: %s\n", (ioBase <= 0x8390 && 0x8390 <= ioLimit) ? "YES" : "NO");
        }
    }

    uint32_t memBase = ((uint32_t)(memBaseRaw & 0xFFF0) << 16);
    uint32_t memLimit = ((uint32_t)(memLimitRaw & 0xFFF0) << 16) | 0x000FFFFFu;
    printf("memory window decoded: 0x%08x-0x%08x\n", memBase, memLimit);

    printf("prefetch raw base=0x%04x limit=0x%04x upper_base=0x%08x upper_limit=0x%08x\n",
           preBaseRaw, preLimitRaw, preBaseUpper, preLimitUpper);
}

static int cmd_pci_dumpcfg(HANDLE h, int ac, char **av)
{
    if (ac < 5) {
        puts("pci-dumpcfg <bus> <device> <function>");
        return 2;
    }

    IT8888_PCI_CFG_DUMP d;
    memset(&d, 0, sizeof(d));
    d.Bus = (uint8_t)u32(av[2]);
    d.Device = (uint8_t)u32(av[3]);
    d.Function = (uint8_t)u32(av[4]);

    DWORD r;
    if (!ioctl(h, IOCTL_IT8888_PCI_DUMPCFG, &d, sizeof(d), &d, sizeof(d), &r))
        return 1;

    printf("pci-dumpcfg bus=%u dev=%u func=%u bytes=%u status=%u\n",
           d.Bus, d.Device, d.Function, d.BytesRead, d.Status);

    if (d.BytesRead < 64) {
        printf("short PCI config read; device may not exist or HalGetBusDataByOffset could not access it\n");
        return 1;
    }

    printf("vendor:device %04x:%04x command/status %08x class %02x%02x%02x rev %02x\n",
           rd16u(d.Data, 0x00),
           rd16u(d.Data, 0x02),
           rd32u(d.Data, 0x04),
           d.Data[0x0B], d.Data[0x0A], d.Data[0x09], d.Data[0x08]);

    print_pci_cfg_hex(d.Data);
    print_bridge_decode(d.Data);

    return 0;
}

static int cmd_pci_cfgread(HANDLE h, int ac, char **av)
{
    if (ac < 7) { puts("pci-cfgread <bus> <device> <function> <offset> <width>"); return 2; }
    IT8888_PCI_CFG_RW rw; memset(&rw,0,sizeof(rw));
    rw.Bus=(uint8_t)u32(av[2]); rw.Device=(uint8_t)u32(av[3]); rw.Function=(uint8_t)u32(av[4]); rw.Offset=(uint8_t)u32(av[5]); rw.Width=(uint8_t)u32(av[6]);
    DWORD r; if(!ioctl(h,IOCTL_IT8888_PCI_CFGRW,&rw,sizeof(rw),&rw,sizeof(rw),&r)) return 1;
    printf("pci-cfgread %u:%u.%u off=0x%02x width=%u value=0x%0*x bytes=%u status=%u\n", rw.Bus,rw.Device,rw.Function,rw.Offset,rw.Width,rw.Width*2,rw.Value,rw.Bytes,rw.Status);
    return 0;
}

static int cmd_pci_cfgwrite(HANDLE h, int ac, char **av)
{
    if (ac < 8) { puts("pci-cfgwrite <bus> <device> <function> <offset> <width> <value>"); return 2; }
    IT8888_PCI_CFG_RW rw; memset(&rw,0,sizeof(rw));
    rw.Bus=(uint8_t)u32(av[2]); rw.Device=(uint8_t)u32(av[3]); rw.Function=(uint8_t)u32(av[4]); rw.Offset=(uint8_t)u32(av[5]); rw.Width=(uint8_t)u32(av[6]); rw.Value=u32(av[7]); rw.Write=1;
    DWORD r; if(!ioctl(h,IOCTL_IT8888_PCI_CFGRW,&rw,sizeof(rw),&rw,sizeof(rw),&r)) return 1;
    printf("pci-cfgwrite %u:%u.%u off=0x%02x width=%u value=0x%x bytes=%u status=%u\n", rw.Bus,rw.Device,rw.Function,rw.Offset,rw.Width,rw.Value,rw.Bytes,rw.Status);
    return 0;
}

static int cmd_bridge_iowin(HANDLE h, int ac, char **av)
{
    if (ac < 7) { puts("bridge-iowin <bus> <device> <function> <base> <limit>"); return 2; }
    IT8888_BRIDGE_IOWIN w; memset(&w,0,sizeof(w));
    w.Bus=(uint8_t)u32(av[2]); w.Device=(uint8_t)u32(av[3]); w.Function=(uint8_t)u32(av[4]); w.Base=u32(av[5]); w.Limit=u32(av[6]);
    DWORD r; if(!ioctl(h,IOCTL_IT8888_BRIDGE_IOWIN,&w,sizeof(w),&w,sizeof(w),&r)) return 1;
    printf("bridge-iowin %u:%u.%u 0x%04x-0x%04x\n", w.Bus,w.Device,w.Function,w.Base,w.Limit);
    printf("  command old=0x%04x new=0x%04x\n", w.OldCommand,w.NewCommand);
    printf("  io base  old=0x%02x upper=0x%04x  new=0x%02x upper=0x%04x\n", w.OldIoBase,w.OldIoBaseUpper,w.NewIoBase,w.NewIoBaseUpper);
    printf("  io limit old=0x%02x upper=0x%04x  new=0x%02x upper=0x%04x\n", w.OldIoLimit,w.OldIoLimitUpper,w.NewIoLimit,w.NewIoLimitUpper);
    printf("  status=%u\n", w.Status);
    return 0;
}
/* ------------------------------------------------------------------------- */
/* PicoGUS helpers                                                            */
/* ------------------------------------------------------------------------- */

#define PGUS_DEFAULT_CTRL_ALIAS 0x81D0u

#define PGUS_CMD_MAGIC    0x00u
#define PGUS_CMD_PROTOCOL 0x01u
#define PGUS_CMD_FWSTRING 0x02u
#define PGUS_CMD_BOOTMODE 0x03u
#define PGUS_CMD_GUSPORT  0x04u
#define PGUS_CMD_GUSBUF   0x10u
#define PGUS_CMD_GUSDMA   0x11u
#define PGUS_CMD_GUS44K   0x12u
#define PGUS_CMD_MAINVOL  0x70u
#define PGUS_CMD_GUSVOL   0x74u

static uint16_t pgus_ctrl_alias(int ac, char **av, int idx)
{
    return (uint16_t)((ac > idx) ? u32(av[idx]) : PGUS_DEFAULT_CTRL_ALIAS);
}

static int port_out8(HANDLE h, uint16_t port, uint8_t value)
{
    IT8888_PORT_ACCESS a;
    DWORD r;
    memset(&a, 0, sizeof(a));
    a.Port = port;
    a.Width = 1;
    a.Value = value;
    return ioctl(h, IOCTL_IT8888_PORT_WRITE, &a, sizeof(a), NULL, 0, &r) ? 0 : 1;
}

static int port_in8(HANDLE h, uint16_t port, uint8_t *value)
{
    IT8888_PORT_ACCESS a;
    DWORD r;
    memset(&a, 0, sizeof(a));
    a.Port = port;
    a.Width = 1;
    if (!ioctl(h, IOCTL_IT8888_PORT_READ, &a, sizeof(a), &a, sizeof(a), &r))
        return 1;
    *value = (uint8_t)(a.Value & 0xFFu);
    return 0;
}

/* The service contract for core cards/isa8888_gf1.c on handle h: byte port
   I/O through IOCTL_IT8888_PORT_READ/WRITE (port_in8/port_out8, 1 = failed). */
static int gb_rd(void *c, uint16_t port, uint8_t *v) { return port_in8((HANDLE)c, port, v); }
static int gb_wr(void *c, uint16_t port, uint8_t v) { return port_out8((HANDLE)c, port, v); }
static const isa8888_backend *gb(HANDLE h)
{
    static isa8888_backend be;
    be.ctx = h;
    be.port_read = gb_rd;
    be.port_write = gb_wr;
    return &be;
}

static int pgus_print_string(HANDLE h, uint16_t ctrl, uint8_t cmd, uint32_t count)
{
    char s[260];
    uint32_t n = count;
    if (n > 255) n = 255;
    memset(s, 0, sizeof(s));

    if (isa8888_pgus_select(gb(h), ctrl, cmd)) return 1;

    printf("pgus string cmd=0x%02x ctrl=0x%04x count=%u\n", cmd, ctrl, n);
    printf("hex:");
    for (uint32_t i = 0; i < n; i++) {
        uint8_t b = 0;
        if (port_in8(h, (uint16_t)(ctrl + 2), &b)) return 1;
        printf(" %02x", b);
        s[i] = (b >= 32 && b < 127) ? (char)b : '.';
        if (b == 0) break;
    }
    printf("\nascii: %s\n", s);
    return 0;
}


static int cmd_pgus_fwstring(HANDLE h, int ac, char **av)
{
    uint32_t count = (ac > 2) ? u32(av[2]) : 64;
    uint16_t ctrl = pgus_ctrl_alias(ac, av, 3);
    return pgus_print_string(h, ctrl, PGUS_CMD_FWSTRING, count);
}


static int cmd_pgus_read8(HANDLE h, int ac, char **av)
{
    if (ac < 3) {
        puts("pgus-read8 <cmd> [count] [ctrl_alias]");
        return 2;
    }

    uint8_t cmd = (uint8_t)u32(av[2]);
    uint32_t count = (ac > 3) ? u32(av[3]) : 1;
    uint16_t ctrl = pgus_ctrl_alias(ac, av, 4);

    if (isa8888_pgus_select(gb(h), ctrl, cmd)) return 1;

    printf("pgus-read8 cmd=0x%02x ctrl=0x%04x count=%u\n", cmd, ctrl, count);
    for (uint32_t i = 0; i < count; i++) {
        uint8_t b = 0;
        if (port_in8(h, (uint16_t)(ctrl + 2), &b)) return 1;
        printf("[%u]=0x%02x", i, b);
        if (b >= 32 && b < 127) printf(" '%c'", b);
        printf("\n");
    }

    return 0;
}

static int cmd_pgus_write8(HANDLE h, int ac, char **av)
{
    if (ac < 4) {
        puts("pgus-write8 <cmd> <value> [ctrl_alias]");
        return 2;
    }

    uint8_t cmd = (uint8_t)u32(av[2]);
    uint8_t value = (uint8_t)u32(av[3]);
    uint16_t ctrl = pgus_ctrl_alias(ac, av, 4);

    if (isa8888_pgus_write8(gb(h), ctrl, cmd, value)) return 1;
    printf("pgus-write8 cmd=0x%02x value=0x%02x ctrl=0x%04x\n", cmd, value, ctrl);
    return 0;
}







/* ------------------------------------------------------------------------- */
/* Safer GUS register helpers                                                 */
/* ------------------------------------------------------------------------- */









/* ------------------------------------------------------------------------- */
/* GUS DMA-oriented selected register helpers                                 */
/* ------------------------------------------------------------------------- */







/* A read of 41h clears its TC bit (40h).  A transfer that ends within settle_ms shows it only in
   the read after the settle, so that value goes back in *ctrl_seen, for gus_wait_dma_tc. */
static int gus_dma_kick_once(HANDLE h, uint16_t base, uint16_t dram_addr, uint8_t ctrl, uint32_t settle_ms, uint8_t *ctrl_seen)
{
    uint16_t addr_back_before = 0;
    uint16_t addr_back_after = 0;
    uint8_t ctrl_before = 0;
    uint8_t ctrl_after = 0;

    /*
        Minimal GUS DMA kick:
          reg 0x42 = DRAM DMA address, 16-bit selected register
          reg 0x41 = DMA control/status, 8-bit selected register

        This does NOT touch IT8888/DDMA directly. Arm DDMA first using ddma-arm.
    */
    if (isa8888_gf1_write16(gb(h), base, 0x42, dram_addr)) return 1;
    if (isa8888_gf1_read16(gb(h), base, 0x42, &addr_back_before)) return 1;
    if (isa8888_gf1_read8(gb(h), base, 0x41, &ctrl_before)) return 1;

    if (isa8888_gf1_write8(gb(h), base, 0x41, ctrl)) return 1;

    if (settle_ms)
        Sleep(settle_ms);

    if (isa8888_gf1_read8(gb(h), base, 0x41, &ctrl_after)) return 1;
    if (ctrl_seen) *ctrl_seen = ctrl_after;
    if (isa8888_gf1_read16(gb(h), base, 0x42, &addr_back_after)) return 1;

    printf("gus-dma-kick base=0x%04x dram=0x%04x ctrl=0x%02x settle=%ums\n",
           base, dram_addr, ctrl, settle_ms);
    printf("  addr_before=0x%04x ctrl_before=0x%02x\n",
           addr_back_before, ctrl_before);
    printf("  addr_after =0x%04x ctrl_after =0x%02x\n",
           addr_back_after, ctrl_after);

    return 0;
}

static int cmd_gus_dma_kick(HANDLE h, int ac, char **av)
{
    if (ac < 5) {
        puts("gus-dma-kick <gus_alias_base> <dram_addr16> <ctrl> [settle_ms]");
        return 2;
    }

    uint16_t base = (uint16_t)u32(av[2]);
    uint16_t dram_addr = (uint16_t)u32(av[3]);
    uint8_t ctrl = (uint8_t)u32(av[4]);
    uint32_t settle_ms = (ac > 5) ? u32(av[5]) : 100;

    return gus_dma_kick_once(h, base, dram_addr, ctrl, settle_ms, NULL);
}


/* ------------------------------------------------------------------------- */
/* DDMA/GUS DMA observability helpers                                         */







/* ------------------------------------------------------------------------- */
/* Safe channel-only DDMA observability                                       */




/* ------------------------------------------------------------------------- */
/* GUS DRAM and simple voice test helpers                                     */
/* ------------------------------------------------------------------------- */










static int cmd_gus_dram_dump(HANDLE h, int ac, char **av)
{
    if (ac < 5) { puts("gus-dram-dump <gus_alias_base> <addr> <count>"); return 2; }
    uint16_t base = (uint16_t)u32(av[2]);
    uint32_t addr = u32(av[3]);
    uint32_t count = u32(av[4]);
    if (count > 4096) count = 4096;
    printf("gus-dram-dump base=0x%04x addr=0x%06x count=%u\n", base, addr, count);
    for (uint32_t row = 0; row < count; row += 16) {
        printf("%06x:", addr + row);
        char ascii[17]; memset(ascii, 0, sizeof(ascii));
        for (uint32_t i = 0; i < 16 && row + i < count; i++) {
            uint8_t v = 0;
            if (isa8888_gf1_peek(gb(h), base, addr + row + i, &v)) return 1;
            printf(" %02x", v);
            ascii[i] = (v >= 32 && v < 127) ? (char)v : '.';
        }
        printf("  |%s|\n", ascii);
    }
    return 0;
}





/* ------------------------------------------------------------------------- */
/* Stronger GUS voice loop / audible square-wave tests                        */
/* ------------------------------------------------------------------------- */


/* ------------------------------------------------------------------------- */
/* VOICE_MISSING_HELPERS_FIX: helper definitions required by voice loop test   */
/* ------------------------------------------------------------------------- */

/* GUS_DRAM_20BIT_ADDR_PATCH */






static int gus_enable_dac_sequence(HANDLE h, uint16_t base)
{
    uint8_t v = 0;

    if (isa8888_gf1_write8(gb(h), base, 0x4C, 0x00)) return 1;
    Sleep(20);

    if (isa8888_gf1_write8(gb(h), base, 0x0E, 0x0D)) return 1;

    if (isa8888_gf1_write8(gb(h), base, 0x4C, 0x01)) return 1;
    Sleep(20);
    if (isa8888_gf1_write8(gb(h), base, 0x4C, 0x07)) return 1;

    if (port_out8(h, (uint16_t)(base + 0x103), 0x4C)) return 1;
    if (port_in8(h, (uint16_t)(base + 0x105), &v)) return 1;

    printf("gus-enable-dac reset-readback=0x%02x\n", v);
    return 0;
}




static int cmd_gus_voice_stop(HANDLE h, int ac, char **av)
{
    if (ac < 3) {
        puts("gus-voice-stop <base> [voice]");
        return 2;
    }

    uint16_t base = (uint16_t)u32(av[2]);
    uint8_t voice = (ac > 3) ? (uint8_t)u32(av[3]) : 0;

    if (isa8888_gf1_voice(gb(h), base, voice)) return 1;
    if (isa8888_gf1_write8(gb(h), base, 0x00, 0x03)) return 1;
    if (isa8888_gf1_write8(gb(h), base, 0x0D, 0x03)) return 1;

    printf("gus-voice-stop base=0x%04x voice=%u\n", base, voice);
    return 0;
}


/* ------------------------------------------------------------------------- */
/* Known-good audible PicoGUS voice test                                      */

/* ------------------------------------------------------------------------- */
/* Tiny WAV loader/player for PicoGUS                                         */
/* ------------------------------------------------------------------------- */

typedef struct GUS_WAV_INFO_ {
    uint16_t format_tag;
    uint16_t channels;
    uint32_t sample_rate;
    uint16_t bits_per_sample;
    uint32_t data_offset;
    uint32_t data_size;
} GUS_WAV_INFO;

static uint16_t rd_le16(const uint8_t *p)
{
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd_le32(const uint8_t *p)
{
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static int wav_read_info(const char *path, GUS_WAV_INFO *wi)
{
    FILE *f = NULL;
    uint8_t hdr[12];

    memset(wi, 0, sizeof(*wi));

    f = isa8888_fopen(path, "rb");
    if (!f) {
        printf("open wav failed: %s\n", path);
        return 1;
    }

    if (fread(hdr, 1, 12, f) != 12) {
        fclose(f);
        puts("wav: short RIFF header");
        return 1;
    }

    if (memcmp(hdr + 0, "RIFF", 4) || memcmp(hdr + 8, "WAVE", 4)) {
        fclose(f);
        puts("wav: not RIFF/WAVE");
        return 1;
    }

    int have_fmt = 0;
    int have_data = 0;

    for (;;) {
        uint8_t chdr[8];
        uint32_t csz;
        long payload_pos;

        if (fread(chdr, 1, 8, f) != 8) break;

        csz = rd_le32(chdr + 4);
        payload_pos = ftell(f);

        if (!memcmp(chdr, "fmt ", 4)) {
            uint8_t fmt[40];
            uint32_t take = csz < sizeof(fmt) ? csz : (uint32_t)sizeof(fmt);
            memset(fmt, 0, sizeof(fmt));
            if (fread(fmt, 1, take, f) != take) {
                fclose(f);
                puts("wav: short fmt chunk");
                return 1;
            }

            wi->format_tag = rd_le16(fmt + 0);
            wi->channels = rd_le16(fmt + 2);
            wi->sample_rate = rd_le32(fmt + 4);
            wi->bits_per_sample = rd_le16(fmt + 14);
            have_fmt = 1;
        } else if (!memcmp(chdr, "data", 4)) {
            wi->data_offset = (uint32_t)payload_pos;
            wi->data_size = csz;
            have_data = 1;
        }

        if (fseek(f, payload_pos + (long)csz + (long)(csz & 1u), SEEK_SET) != 0) {
            fclose(f);
            puts("wav: seek failed");
            return 1;
        }

        if (have_fmt && have_data) break;
    }

    fclose(f);

    if (!have_fmt || !have_data) {
        puts("wav: missing fmt or data chunk");
        return 1;
    }

    if (wi->format_tag != 1) {
        printf("wav: unsupported format tag %u; only PCM=1 supported\n", wi->format_tag);
        return 1;
    }

    if (!(wi->channels == 1 || wi->channels == 2)) {
        printf("wav: unsupported channel count %u; only mono/stereo supported\n", wi->channels);
        return 1;
    }

    if (!(wi->bits_per_sample == 8 || wi->bits_per_sample == 16)) {
        printf("wav: unsupported bits/sample %u; only 8/16 supported\n", wi->bits_per_sample);
        return 1;
    }

    return 0;
}









/* ------------------------------------------------------------------------- */

/* ------------------------------------------------------------------------- */
/* Safe per-byte GUS DRAM upload helpers                                      */
/* ------------------------------------------------------------------------- */


static int cmd_gus_dram_fill_safe(HANDLE h, int ac, char **av)
{
    if (ac < 6) {
        puts("gus-dram-fill-safe <base> <addr> <count> <value>");
        return 2;
    }

    uint16_t base = (uint16_t)u32(av[2]);
    uint32_t addr = u32(av[3]);
    uint32_t count = u32(av[4]);
    uint8_t value = (uint8_t)u32(av[5]);

    if (count > 262144) count = 262144;

    for (uint32_t i = 0; i < count; i++) {
        if (isa8888_gf1_dram_addr(gb(h), base, addr + i)) return 1;
        if (port_out8(h, (uint16_t)(base + 0x107), value)) return 1;
    }

    printf("gus-dram-fill-safe base=0x%04x addr=0x%06x count=%u value=0x%02x\n",
           base, addr, count, value);
    return 0;
}




/* ------------------------------------------------------------------------- */
/* Explicit safe WAV one-shot / loop playback modes                           */




/* ------------------------------------------------------------------------- */
/* WAV source-window + gain conversion/playback                               */





/* ------------------------------------------------------------------------- */
/* Signed 8-bit GUS sample-mode experiments                                   */


/* ------------------------------------------------------------------------- */
/* SIGNED_MISSING_DRAM_RW_FIX: safe single-byte GUS DRAM read/write wrappers   */
/* ------------------------------------------------------------------------- */





/* ------------------------------------------------------------------------- */
/* Generated waveform tests for PicoGUS voice path                            */
/* ------------------------------------------------------------------------- */

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif




/* ------------------------------------------------------------------------- */
/* GF1 voice address-packing experiments                                      */





/* ------------------------------------------------------------------------- */

/* ------------------------------------------------------------------------- */
/* Guarded one-shot WAV playback with current-address polling                 */




/* ------------------------------------------------------------------------- */
/* Calibrated guarded one-shot WAV playback                                   */
/* ------------------------------------------------------------------------- */

#ifndef gus_fill_guard_region_80_calibrated_DEFINED
#define gus_fill_guard_region_80_calibrated_DEFINED
#endif






/* ------------------------------------------------------------------------- */
/* Output/mixer/voice-control sweep                                           */



/* ------------------------------------------------------------------------- */





/* ------------------------------------------------------------------------- */
/* Old-loud loop-mode WAV diagnostic                                          */



/* ------------------------------------------------------------------------- */
/* GF1-correct address-pack test                                              */
/* ------------------------------------------------------------------------- */






static int gus_start_voice_gf1addr(
    HANDLE h,
    uint16_t base,
    uint32_t addr,
    uint32_t count,
    uint16_t freq,
    uint8_t ctrl,
    uint8_t active,
    uint16_t vol,
    uint8_t volctrl,
    uint8_t pan)
{
    uint32_t end = addr + count - 1;

    uint16_t smsw = isa8888_gf1_voice_addr_hi(addr);
    uint16_t slsw = isa8888_gf1_voice_addr_lo(addr);
    uint16_t emsw = isa8888_gf1_voice_addr_hi(end);
    uint16_t elsw = isa8888_gf1_voice_addr_lo(end);

    if (isa8888_gf1_voice(gb(h), base, 0)) return 1;

    if (isa8888_gf1_write8(gb(h), base, 0x00, 0x03)) return 1; /* stop voice */
    if (isa8888_gf1_write8(gb(h), base, 0x0D, 0x03)) return 1; /* stop ramp */

    if (isa8888_gf1_write8(gb(h), base, 0x0E, active)) return 1;

    if (isa8888_gf1_write16(gb(h), base, 0x02, smsw)) return 1;
    if (isa8888_gf1_write16(gb(h), base, 0x03, slsw)) return 1;
    if (isa8888_gf1_write16(gb(h), base, 0x04, emsw)) return 1;
    if (isa8888_gf1_write16(gb(h), base, 0x05, elsw)) return 1;

    if (isa8888_gf1_write16(gb(h), base, 0x0A, smsw)) return 1;
    if (isa8888_gf1_write16(gb(h), base, 0x0B, slsw)) return 1;

    if (isa8888_gf1_write16(gb(h), base, 0x01, freq)) return 1;
    if (isa8888_gf1_write8(gb(h), base, 0x0C, pan)) return 1;

    if (isa8888_gf1_write16(gb(h), base, 0x07, vol)) return 1;
    if (isa8888_gf1_write16(gb(h), base, 0x08, vol)) return 1;
    if (isa8888_gf1_write16(gb(h), base, 0x09, vol)) return 1;
    if (isa8888_gf1_write8(gb(h), base, 0x0D, volctrl)) return 1;

    if (isa8888_gf1_write8(gb(h), base, 0x00, ctrl)) return 1;

    printf("GF1 addr pack: start byte=0x%06x -> %04x:%04x, end byte=0x%06x -> %04x:%04x\n",
           addr, smsw, slsw, end, emsw, elsw);

    return 0;
}


/* ------------------------------------------------------------------------- */
/* GF1-address-correct WAV playback                                           */

/* ------------------------------------------------------------------------- */


/* ------------------------------------------------------------------------- */
/* 64 KiB-aperture GF1-address-correct WAV playback                           */

/* ------------------------------------------------------------------------- */
/* 64 KiB GF1 WAV audition: no readback/polling while audio plays             */

/* ------------------------------------------------------------------------- */
/* 64 KiB GF1 WAV quality audition matrix                                     */

/* ------------------------------------------------------------------------- */
/* 64 KiB GF1 WAV encoding audition                                           */



/* ------------------------------------------------------------------------- */
/* Clean 64 KiB GF1 WAV playback: xor80/signed-style default                  */


/* ------------------------------------------------------------------------- */






/* ------------------------------------------------------------------------- */
/* Full/high-DRAM GF1 clean WAV playback                                      */
/* ------------------------------------------------------------------------- */

#ifndef GUS_FULL_CLEAN_MAX_UPLOAD
#define GUS_FULL_CLEAN_MAX_UPLOAD (512u * 1024u)
#endif




/* ------------------------------------------------------------------------- */
/* Full WAV upload + verify, no 262144 clamp                                  */
/* ------------------------------------------------------------------------- */

static uint8_t gus_clip_u8_fullverify(int v)
{
    if (v < 0) return 0;
    if (v > 255) return 255;
    return (uint8_t)v;
}

static uint8_t gus_apply_gain_u8_fullverify(uint8_t u, uint32_t gain_x100)
{
    int centered = (int)u - 128;
    int scaled = (centered * (int)gain_x100) / 100;
    return gus_clip_u8_fullverify(128 + scaled);
}

static uint32_t gus_hash32_fullverify(const uint8_t *p, uint32_t n)
{
    uint32_t h = 2166136261u;
    for (uint32_t i = 0; i < n; i++) {
        h ^= p[i];
        h *= 16777619u;
    }
    return h;
}

static int gus_wav_convert_window_to_xor80_noclamp_fullverify(
    const char *path,
    const GUS_WAV_INFO *wi,
    uint32_t sample_offset,
    uint32_t sample_count,
    uint32_t gain_x100,
    uint8_t **out_buf,
    uint32_t *out_n)
{
    FILE *f = NULL;
    uint8_t *buf = NULL;
    uint32_t bytes_per_sample = 0;
    uint32_t bytes_per_frame = 0;
    uint32_t total_frames = 0;
    uint32_t n = 0;

    *out_buf = NULL;
    *out_n = 0;

    bytes_per_sample = (uint32_t)(wi->bits_per_sample / 8);
    if (bytes_per_sample == 0) bytes_per_sample = 1;
    bytes_per_frame = (uint32_t)wi->channels * bytes_per_sample;
    if (bytes_per_frame == 0) bytes_per_frame = 1;

    total_frames = (uint32_t)(wi->data_size / bytes_per_frame);

    if (sample_offset >= total_frames) {
        printf("wav-noclamp: sample_offset %u >= frames %u\n", sample_offset, total_frames);
        return 1;
    }

    if (sample_count == 0 || sample_count > total_frames - sample_offset) {
        sample_count = total_frames - sample_offset;
    }

    if (sample_count == 0) {
        puts("wav-noclamp: no samples requested");
        return 1;
    }

    if (sample_count > (1024u * 1024u)) {
        printf("wav-noclamp: sample_count %u too large for this safety command; clamp manually <=1048576\n", sample_count);
        return 1;
    }

    buf = (uint8_t *)malloc(sample_count);
    if (!buf) {
        puts("wav-noclamp: malloc failed");
        return 1;
    }

    f = isa8888_fopen(path, "rb");
    if (!f) {
        free(buf);
        printf("wav-noclamp: open failed: %s\n", path);
        return 1;
    }

    if (fseek(f, (long)(wi->data_offset + (uint64_t)sample_offset * bytes_per_frame), SEEK_SET)) {
        fclose(f);
        free(buf);
        puts("wav-noclamp: seek failed");
        return 1;
    }

    for (n = 0; n < sample_count; n++) {
        int mono = 0;
        uint8_t u8 = 0x80;

        if (wi->bits_per_sample == 8) {
            int accum = 0;
            for (uint16_t ch = 0; ch < wi->channels; ch++) {
                int c = fgetc(f);
                if (c < 0) goto done_reading_fullverify;
                accum += c & 0xff;
            }
            mono = accum / (int)wi->channels;
            u8 = (uint8_t)mono;
        } else if (wi->bits_per_sample == 16) {
            int accum = 0;
            for (uint16_t ch = 0; ch < wi->channels; ch++) {
                int lo = fgetc(f);
                int hi = fgetc(f);
                int16_t s;
                if (lo < 0 || hi < 0) goto done_reading_fullverify;
                s = (int16_t)((lo & 0xff) | ((hi & 0xff) << 8));
                accum += (int)s;
            }
            mono = accum / (int)wi->channels;
            u8 = gus_clip_u8_fullverify(128 + (mono / 256));
        } else {
            printf("wav-noclamp: unsupported bits_per_sample=%u\n", wi->bits_per_sample);
            fclose(f);
            free(buf);
            return 1;
        }

        u8 = gus_apply_gain_u8_fullverify(u8, gain_x100);

        /* Critical clean-path encoding: unsigned WAV -> signed-style GF1/PicoGUS */
        buf[n] = (uint8_t)(u8 ^ 0x80);
    }

done_reading_fullverify:
    fclose(f);

    if (n < 64) {
        free(buf);
        printf("wav-noclamp: too few samples read: %u\n", n);
        return 1;
    }

    *out_buf = buf;
    *out_n = n;
    return 0;
}

static int gus_read_dram_bytes_fullverify(HANDLE h, uint16_t base, uint32_t addr, uint8_t *dst, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++) {
        if (isa8888_gf1_dram_addr(gb(h), base, addr + i)) return 1;
        if (port_in8(h, (uint16_t)(base + 0x107), &dst[i])) return 1;
    }
    return 0;
}

static int gus_verify_dram_pages_fullverify(HANDLE h, uint16_t base, uint32_t dram_addr, const uint8_t *buf, uint32_t n)
{
    uint8_t tmp[4096];
    uint32_t pos = 0;
    uint32_t total_bad = 0;
    uint32_t page_no = 0;

    puts("verify: per-64KiB page, reading first/mid/last 4096-byte windows when present");

    while (pos < n) {
        uint32_t page_left = n - pos;
        uint32_t page_n = page_left > 65536u ? 65536u : page_left;
        uint32_t checks[3];
        uint32_t check_count = 0;

        checks[check_count++] = 0;
        if (page_n > 8192) checks[check_count++] = page_n / 2;
        if (page_n > 4096) checks[check_count++] = page_n - 4096;

        printf("  page %u dram=0x%06x bytes=%u\n", page_no, dram_addr + pos, page_n);

        for (uint32_t ci = 0; ci < check_count; ci++) {
            uint32_t off = checks[ci];
            uint32_t cn = page_n - off;
        uint32_t bad = 0;
            if (cn > sizeof(tmp)) cn = sizeof(tmp);

            if (gus_read_dram_bytes_fullverify(h, base, dram_addr + pos + off, tmp, cn)) return 1;

            for (uint32_t i = 0; i < cn; i++) {
                if (tmp[i] != buf[pos + off + i]) {
                    bad++;
                    if (bad <= 4) {
                        printf("    mismatch +0x%05x got=%02x exp=%02x\n",
                               off + i, tmp[i], buf[pos + off + i]);
                    }
                }
            }

            printf("    win +0x%05x len=%u exp_hash=%08x got_hash=%08x bad=%u\n",
                   off, cn,
                   gus_hash32_fullverify(buf + pos + off, cn),
                   gus_hash32_fullverify(tmp, cn),
                   bad);

            total_bad += bad;
        }

        pos += page_n;
        page_no++;
    }

    printf("verify total_bad=%u\n", total_bad);
    return total_bad ? 2 : 0;
}



/* ------------------------------------------------------------------------- */
/* Official known-good GUS WAV player                                         */


/* ------------------------------------------------------------------------- */
/* Known-good GUS self-test                                                   */
/* ------------------------------------------------------------------------- */

static int gus_selftest_write_byte_run(HANDLE h, uint16_t base, uint32_t addr, uint8_t value, uint32_t count)
{
    for (uint32_t i = 0; i < count; i++) {
        if (isa8888_gf1_dram_addr(gb(h), base, addr + i)) return 1;
        if (port_out8(h, (uint16_t)(base + 0x107), value)) return 1;
    }
    return 0;
}

static int gus_selftest_read_byte_run(HANDLE h, uint16_t base, uint32_t addr, uint8_t *out, uint32_t count)
{
    for (uint32_t i = 0; i < count; i++) {
        if (isa8888_gf1_dram_addr(gb(h), base, addr + i)) return 1;
        if (port_in8(h, (uint16_t)(base + 0x107), &out[i])) return 1;
    }
    return 0;
}

static int gus_selftest_high_dram_markers(HANDLE h, uint16_t base)
{
    uint8_t tmp[16];
    struct marker_s {
        uint32_t addr;
        uint8_t value;
    } markers[] = {
        { 0x00000, 0x11 },
        { 0x08000, 0x22 },
        { 0x10000, 0x33 },
        { 0x18000, 0x44 },
        { 0x20000, 0x55 },
    };

    puts("[1/3] high-DRAM marker test");

    for (unsigned i = 0; i < sizeof(markers) / sizeof(markers[0]); i++) {
        if (gus_selftest_write_byte_run(h, base, markers[i].addr, markers[i].value, 32)) return 1;
    }

    for (unsigned i = 0; i < sizeof(markers) / sizeof(markers[0]); i++) {
        uint32_t bad = 0;
        if (gus_selftest_read_byte_run(h, base, markers[i].addr, tmp, sizeof(tmp))) return 1;

        printf("  %06x:", markers[i].addr);
        for (unsigned j = 0; j < sizeof(tmp); j++) {
            printf(" %02x", tmp[j]);
            if (tmp[j] != markers[i].value) bad++;
        }
        printf("  %s\n", bad ? "BAD" : "OK");

        if (bad) return 2;
    }

    puts("  high-DRAM markers OK");
    return 0;
}

static int gus_selftest_upload_verify(HANDLE h, uint16_t base)
{
    enum { N = 65536 };
    uint8_t *buf = (uint8_t *)malloc(N);
    int rc = 0;

    puts("[2/3] upload/readback verify at 0x10000");

    if (!buf) {
        puts("  malloc failed");
        return 1;
    }

    for (uint32_t i = 0; i < N; i++) {
        /*
            Signed-style/xor80-ish deterministic stress pattern:
              not all zero, crosses 0x80, no trivial 64K mirror assumptions.
        */
        buf[i] = (uint8_t)(((i * 37u) ^ (i >> 3) ^ 0x5au) & 0xffu);
    }

    if (isa8888_gf1_dram_write(gb(h), base, 0x10000, buf, N)) {
        free(buf);
        return 1;
    }

    rc = gus_verify_dram_pages_fullverify(h, base, 0x10000, buf, N);
    free(buf);

    if (rc == 0) {
        puts("  upload/readback verify OK");
    } else {
        printf("  upload/readback verify FAILED rc=%d\n", rc);
    }

    return rc;
}

static int gus_selftest_optional_wav(HANDLE h, uint16_t base, const char *path)
{
    GUS_WAV_INFO wi;
    uint8_t *buf = NULL;
    uint32_t n = 0;

    puts("[3/3] optional WAV playback check");

    if (!path || !path[0]) {
        puts("  skipped: no wavfile provided");
        return 0;
    }

    if (wav_read_info(path, &wi)) return 1;

    /*
        Keep the self-test short. The official command handles full files.
        Use the known-good conversion settings:
          xor80, gain 400, freq 0x0400.
    */
    if (gus_wav_convert_window_to_xor80_noclamp_fullverify(path, &wi, 0, 65536, 400, &buf, &n)) {
        return 1;
    }

    printf("  wav=%s samples=%u src_rate=%u bits=%u ch=%u\n",
           path, n, wi.sample_rate, wi.bits_per_sample, wi.channels);

    if (isa8888_gf1_dram_write(gb(h), base, 0x10000, buf, n)) {
        free(buf);
        return 1;
    }

    {
        int vrc = gus_verify_dram_pages_fullverify(h, base, 0x10000, buf, n);
        if (vrc) {
            free(buf);
            printf("  WAV upload verify failed rc=%d\n", vrc);
            return vrc;
        }
    }

    free(buf);

    if (gus_enable_dac_sequence(h, base)) return 1;

    if (gus_start_voice_gf1addr(h, base, 0x10000, n,
                                0x0400,
                                0x00,
                                0x0d,
                                0xf000,
                                0x00,
                                0x08)) {
        return 1;
    }

    puts("  playing ~1.6s known-good WAV chunk...");
    Sleep(1600);
    if (isa8888_gf1_write8(gb(h), base, 0x00, 0x03)) return 1;
    puts("  WAV playback check done");

    return 0;
}

static int cmd_gus_known_good_selftest_safe(HANDLE h, int ac, char **av)
{
    if (ac < 3) {
        puts("gus-known-good-selftest-safe <base> [wavfile]");
        return 2;
    }

    uint16_t base = (uint16_t)u32(av[2]);
    const char *wav = (ac > 3) ? av[3] : NULL;

    puts("============================================================");
    puts("GUS known-good self-test");
    puts("Expected fixed stack:");
    puts("  high DRAM mode3");
    puts("  GF1 packed voice addresses");
    puts("  xor80/signed-style sample data");
    puts("  gain 400 / freq 0x0400");
    puts("============================================================");

    {
        int rc = gus_selftest_high_dram_markers(h, base);
        if (rc) return rc;
    }

    {
        int rc = gus_selftest_upload_verify(h, base);
        if (rc) return rc;
    }

    {
        int rc = gus_selftest_optional_wav(h, base, wav);
        if (rc) return rc;
    }

    puts("============================================================");
    puts("GUS known-good self-test PASSED");
    puts("============================================================");
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Conservative GUS DMA kick debugger                                         */






/* ------------------------------------------------------------------------- */
/* Safe GUS DMA state/probe                                                   */
/* ------------------------------------------------------------------------- */







static void gus_decode_dma_ctrl41(uint8_t v)
{
    printf("    decode-ish:");
    if (v & 0x01) printf(" bit0");
    if (v & 0x02) printf(" bit1");
    if (v & 0x04) printf(" bit2");
    if (v & 0x08) printf(" bit3");
    if (v & 0x10) printf(" bit4");
    if (v & 0x20) printf(" bit5");
    if (v & 0x40) printf(" bit6/status_or_tc");
    if (v & 0x80) printf(" bit7");
    if (!v) printf(" zero");
    printf("\n");
}

static int gus_dump_dma_related_state(HANDLE h, uint16_t base, const char *tag)
{
    uint16_t r40 = 0, r42 = 0, r43 = 0, r44 = 0, r45 = 0, r46 = 0, r47 = 0;
    uint16_t r48 = 0, r49 = 0, r4a = 0, r4b = 0, r4c = 0, r4d = 0, r4e = 0, r4f = 0;
    uint8_t ctrl41 = 0;
    uint8_t sel = 0, data_lo = 0, data_hi = 0;

    printf("---- GUS DMA state: %s ----\n", tag ? tag : "");

    if (isa8888_gf1_read16(gb(h), base, 0x40, &r40)) return 1;
    if (isa8888_gf1_read8(gb(h), base, 0x41, &ctrl41)) return 1;
    if (isa8888_gf1_read16(gb(h), base, 0x42, &r42)) return 1;
    if (isa8888_gf1_read16(gb(h), base, 0x43, &r43)) return 1;
    if (isa8888_gf1_read16(gb(h), base, 0x44, &r44)) return 1;
    if (isa8888_gf1_read16(gb(h), base, 0x45, &r45)) return 1;
    if (isa8888_gf1_read16(gb(h), base, 0x46, &r46)) return 1;
    if (isa8888_gf1_read16(gb(h), base, 0x47, &r47)) return 1;
    if (isa8888_gf1_read16(gb(h), base, 0x48, &r48)) return 1;
    if (isa8888_gf1_read16(gb(h), base, 0x49, &r49)) return 1;
    if (isa8888_gf1_read16(gb(h), base, 0x4a, &r4a)) return 1;
    if (isa8888_gf1_read16(gb(h), base, 0x4b, &r4b)) return 1;
    if (isa8888_gf1_read16(gb(h), base, 0x4c, &r4c)) return 1;
    if (isa8888_gf1_read16(gb(h), base, 0x4d, &r4d)) return 1;
    if (isa8888_gf1_read16(gb(h), base, 0x4e, &r4e)) return 1;
    if (isa8888_gf1_read16(gb(h), base, 0x4f, &r4f)) return 1;

    /*
        These selector/data ports are useful for sanity when traces show access
        to 0x18343/0x18344/0x18345.
    */
    if (port_in8(h, (uint16_t)(base + 0x103), &sel)) return 1;
    if (port_in8(h, (uint16_t)(base + 0x104), &data_lo)) return 1;
    if (port_in8(h, (uint16_t)(base + 0x105), &data_hi)) return 1;

    printf("  base=0x%04x selector_port=0x%02x data_lo=0x%02x data_hi=0x%02x\n",
           base, sel, data_lo, data_hi);

    printf("  reg40=0x%04x\n", r40);
    printf("  reg41_hi_dma_ctrl_status=0x%02x\n", ctrl41);
    gus_decode_dma_ctrl41(ctrl41);
    printf("  reg42_dma_addr?       =0x%04x\n", r42);
    printf("  reg43_dram_addr_low?  =0x%04x\n", r43);
    printf("  reg44_dram_addr_high? =0x%04x\n", r44);
    printf("  reg45=0x%04x reg46=0x%04x reg47=0x%04x\n", r45, r46, r47);
    printf("  reg48=0x%04x reg49=0x%04x reg4a=0x%04x reg4b=0x%04x\n", r48, r49, r4a, r4b);
    printf("  reg4c=0x%04x reg4d=0x%04x reg4e=0x%04x reg4f=0x%04x\n", r4c, r4d, r4e, r4f);

    /*
        For our current tests:
          reg42 moving to 0x00fd/0x00fe and reg41_hi becoming 0x40 is the
          signature we keep seeing: GF1/PicoGUS state changes but no DDMA data moves.
    */
    return 0;
}

static int cmd_gus_dma_state_safe(HANDLE h, int ac, char **av)
{
    if (ac < 3) {
        puts("gus-dma-state-safe <base>");
        return 2;
    }

    uint16_t base = (uint16_t)u32(av[2]);
    return gus_dump_dma_related_state(h, base, "snapshot");
}


/* ------------------------------------------------------------------------- */






/* DDMA safe register probing: only safe read offsets */
static uint16_t ddma_tool_base_for_channel_safe(unsigned ch)
{
    switch (ch) {
    case 0: return 0x8380;
    case 1: return 0x8390;
    case 2: return 0x83a0;
    case 3: return 0x83b0;
    case 5: return 0x83d0;
    case 6: return 0x83e0;
    case 7: return 0x83f0;
    default: return 0;
    }
}

static int ddma_tool_read_port8(HANDLE h, uint16_t port, uint8_t *out)
{
    IT8888_PORT_ACCESS a;
    DWORD r;
    memset(&a, 0, sizeof(a));
    a.Port = port;
    a.Width = 1;
    if (!ioctl(h, IOCTL_IT8888_PORT_READ, &a, sizeof(a), &a, sizeof(a), &r))
        return 1;
    *out = (uint8_t)a.Value;
    return 0;
}


static int cmd_ddma_probe_ch_safe_defined(HANDLE h, int ac, char **av)
{
    if (ac < 3) {
        puts("ddma-probe-ch-safe <channel>");
        return 2;
    }

    unsigned ch = (unsigned)u32(av[2]);
    uint16_t base = ddma_tool_base_for_channel_safe(ch);
    uint8_t status = 0, mask = 0;

    if (!base) {
        printf("ddma-probe-ch-safe: unsupported channel %u\n", ch);
        return 2;
    }

    if (ddma_tool_read_port8(h, (uint16_t)(base + 0x08), &status)) return 1;
    if (ddma_tool_read_port8(h, (uint16_t)(base + 0x0f), &mask)) return 1;

    printf("ddma-ch%u base=0x%04x status[08]=0x%02x mask[0f]=0x%02x\n",
           ch, base, status, mask);
    printf("note: +09 request and +0b mode are undefined/write-only on read; skipped.\n");
    return 0;
}
static int cmd_simple(HANDLE h, DWORD code) {
  DWORD r;
  return ioctl(h, code, NULL, 0, NULL, 0, &r) ? 0 : 1;
}
static int cmd_vout(HANDLE h, int ac, char **av) {
  if (ac < 4) {
    puts("vout <port> <value>");
    return 2;
  }
  IT8888_8237_PORT_OP op = {0};
  op.Port = (uint16_t)u32(av[2]);
  op.Value = (uint8_t)u32(av[3]);
  DWORD r;
  return ioctl(h, IOCTL_IT8888_8237_OUT, &op, sizeof(op), NULL, 0, &r) ? 0 : 1;
}
static int cmd_vin(HANDLE h, int ac, char **av) {
  if (ac < 3) {
    puts("vin <port>");
    return 2;
  }
  IT8888_8237_PORT_OP op = {0};
  op.Port = (uint16_t)u32(av[2]);
  DWORD r;
  if (!ioctl(h, IOCTL_IT8888_8237_IN, &op, sizeof(op), &op, sizeof(op), &r))
    return 1;
  printf("vin[%x]=0x%02x\n", op.Port, op.Value);
  return 0;
}
static int cmd_vsnap(HANDLE h) {
  IT8888_8237_SNAPSHOT s;
  DWORD r;
  if (!ioctl(h, IOCTL_IT8888_8237_SNAPSHOT, NULL, 0, &s, sizeof(s), &r))
    return 1;
  for (int i = 0; i < 8; i++) {
    printf("ch%d base=%04x cur=%04x count=%04x page=%02x mode=%02x mask=%u "
           "tc=%u addr=%08x bytes=%u dir=%u 16=%u\n",
           i, s.Ch[i].BaseAddr, s.Ch[i].CurAddr, s.Ch[i].CurCount, s.Ch[i].Page,
           s.Ch[i].Mode, s.Ch[i].Masked, s.Ch[i].TerminalCount,
           s.Ch[i].LegacyAddress, s.Ch[i].ByteCount, s.Ch[i].Direction,
           s.Ch[i].Is16Bit);
  }
  printf("mask0=%02x mask1=%02x ff0=%u ff1=%u status0=%02x status1=%02x\n",
         s.Mask0, s.Mask1, s.FlipFlop0, s.FlipFlop1, s.Status0, s.Status1);
  return 0;
}
static int cmd_vprepare(HANDLE h, int ac, char **av) {
  if (ac < 3) {
    puts("vprepare <ch>");
    return 2;
  }
  IT8888_8237_PREPARE p;
  memset(&p, 0, sizeof(p));
  p.Channel = (uint8_t)u32(av[2]);
  DWORD r;
  if (!ioctl(h, IOCTL_IT8888_8237_PREPARE, &p, sizeof(p), &p, sizeof(p), &r))
    return 1;
  printf("ch%u addr=%08x bytes=%u dir=%u mode=%02x masked=%u 16=%u\n",
         p.Channel, p.LegacyAddress, p.ByteCount, p.Direction, p.Mode, p.Masked,
         p.Is16Bit);
  return 0;
}
static void print_ddma(IT8888_DDMA_STATUS *s) {
  printf("armed=%u ch=%u dir=%u base=%04x logical=0x%llx count=%u flags=%08x "
         "cmd=%02x mode=%02x status=%02x pci=%04x complete=%u errors=%u\n",
         (unsigned)s->Armed, (unsigned)s->Channel, (unsigned)s->Direction,
         (unsigned)s->Base, (unsigned long long)s->LogicalAddress,
         (unsigned)s->Count, (unsigned)s->Flags, (unsigned)s->LastCommand,
         (unsigned)s->ModeReg, (unsigned)s->StatusReg,
         (unsigned)s->LastPciStatus, (unsigned)s->CompletionCount,
         (unsigned)s->ErrorCount);
}
static int cmd_ddma_arm(HANDLE h, int ac, char **av) {
  if (ac < 6) {
    puts("ddma-arm <ch> <dir:0/1/2> <buf-off> <count> [flags]");
    return 2;
  }
  IT8888_DDMA_REQUEST q = {0};
  q.Channel = (uint8_t)u32(av[2]);
  q.Direction = (uint8_t)u32(av[3]);
  q.BufferOffset = u32(av[4]);
  q.Count = u32(av[5]);
  q.Flags = ac > 6 ? u32(av[6]) : 0;
  IT8888_DDMA_STATUS s;
  DWORD r;
  if (!ioctl(h, IOCTL_IT8888_DDMA_ARM, &q, sizeof(q), &s, sizeof(s), &r))
    return 1;
  print_ddma(&s);
  return 0;
}
static int cmd_ddma_status(HANDLE h, DWORD code) {
  IT8888_DDMA_STATUS s;
  DWORD r;
  if (!ioctl(h, code, NULL, 0, &s, sizeof(s), &r))
    return 1;
  print_ddma(&s);
  return 0;
}
static int cmd_irq_status(HANDLE h) {
  IT8888_IRQ_STATUS s;
  DWORD r;
  if (!ioctl(h, IOCTL_IT8888_IRQ_STATUS, NULL, 0, &s, sizeof(s), &r))
    return 1;
  printf("irq_count=%u pending=%u vector=%u status=%08x\n", s.IrqCount,
         s.Pending, s.LastVector, s.LastStatus);
  return 0;
}
static int cmd_wait_irq(HANDLE h, int ac, char **av) {
  IT8888_WAIT_IRQ_REQUEST q = {0};
  q.TimeoutMs = ac > 2 ? u32(av[2]) : 5000;
  DWORD r;
  if (!ioctl(h, IOCTL_IT8888_WAIT_IRQ, &q, sizeof(q), NULL, 0, &r))
    return 1;
  puts("irq signaled");
  return 0;
}
static const char *tn(uint32_t t) {
  switch (t) {
  case IT8888_TRACE_INFO:
    return "INFO";
  case IT8888_TRACE_CFG_READ:
    return "CFGR";
  case IT8888_TRACE_CFG_WRITE:
    return "CFGW";
  case IT8888_TRACE_PORT_READ:
    return "IOR";
  case IT8888_TRACE_PORT_WRITE:
    return "IOW";
  case IT8888_TRACE_DMA:
    return "DMA";
  case IT8888_TRACE_VDMA:
    return "VDMA";
  case IT8888_TRACE_DDMA:
    return "DDMA";
  case IT8888_TRACE_IRQ:
    return "IRQ";
  case IT8888_TRACE_ERROR:
    return "ERR";
  default:
    return "?";
  }
}
static int cmd_trace(HANDLE h) {
  IT8888_TRACE_PACKET p;
  DWORD r;
  if (!ioctl(h, IOCTL_IT8888_TRACE_GET, NULL, 0, &p, sizeof(p), &r))
    return 1;
  printf("trace count=%u dropped=%u\n", p.Count, p.Dropped);
  for (uint32_t i = 0; i < p.Count; i++) {
    IT8888_TRACE_ENTRY *e = &p.Entries[i];
    printf("%llu %-5s a=%08x b=%llx c=%llx qpc=%llu\n",
           (unsigned long long)e->Sequence, tn(e->Type), e->A,
           (unsigned long long)e->B, (unsigned long long)e->C,
           (unsigned long long)e->Qpc);
  }
  return 0;
}

/* ------------------------------------------------------------------------- */
/* Official low-memory GUS DDMA landing test                                  */
/* ------------------------------------------------------------------------- */









/*
   GUS DMA address uses the observed GF1 DMA address register format:
     dram byte address 0x000000 -> reg42 0x0000
     dram byte address 0x000100 -> reg42 0x0010
   So program reg42 = dram >> 4 for the low part.  Keep reg44 as the high
   extension for larger addresses.  This matches the successful landing tests.
*/
static int land_gus_dma_kick_writeonly(HANDLE h, uint16_t base, uint32_t dram, uint8_t ctrl, uint32_t settle_ms)
{
    uint32_t gf1_dma_addr = dram >> 4;
    uint16_t lo = (uint16_t)(gf1_dma_addr & 0xffff);
    uint16_t hi = (uint16_t)((gf1_dma_addr >> 16) & 0xffff);

    if (isa8888_gf1_write8(gb(h), base, 0x41, 0x00)) return 1;
    if (isa8888_gf1_write16(gb(h), base, 0x42, lo)) return 1;
    if (isa8888_gf1_write16(gb(h), base, 0x44, hi)) return 1;
    if (isa8888_gf1_write8(gb(h), base, 0x41, ctrl)) return 1;

    Sleep(settle_ms);
    return 0;
}

static void land_print_first_bytes(uint32_t addr, const uint8_t *buf, uint32_t count)
{
    uint32_t n = count < 64 ? count : 64;
    for (uint32_t i = 0; i < n; i += 16) {
        printf("%06x: ", addr + i);
        for (uint32_t j = 0; j < 16 && i + j < n; ++j)
            printf("%02x ", buf[i + j]);
        printf("\n");
    }
}

static int cmd_gus_ddma_land_low_safe(HANDLE h, int ac, char **av)
{
    if (ac < 6) {
        puts("gus-ddma-land-low-safe <gus_base> <dram_addr> <count> <marker> [channel] [ctrl] [settle_ms]");
        puts("example: gus-ddma-land-low-safe 0x8240 0x0100 256 0x5A");
        puts("requires prior: dma-alloc-low 65536");
        return 2;
    }

    uint16_t base = (uint16_t)u32(av[2]);
    uint32_t dram = u32(av[3]);
    uint32_t count = u32(av[4]);
    uint8_t marker = (uint8_t)u32(av[5]);
    uint8_t ch = (ac > 6) ? (uint8_t)u32(av[6]) : 1;
    uint8_t ctrl = (ac > 7) ? (uint8_t)u32(av[7]) : 0x01;
    uint32_t settle_ms = (ac > 8) ? u32(av[8]) : 500;

    if (count == 0 || count > 4096) {
        fprintf(stderr, "count must be 1..4096 for safe bring-up\n");
        return 2;
    }
    if (settle_ms > 2000) settle_ms = 2000;

    printf("gus-ddma-land-low-safe gus-ddma-wav-load-low-safe base=0x%04x dram=0x%06x count=%u marker=0x%02x ch=%u ctrl=0x%02x settle=%ums\n",
           base, dram, count, marker, ch, ctrl, settle_ms);

    DWORD r;

    IT8888_DMA_INFO info;
    memset(&info, 0, sizeof(info));
    if (!ioctl(h, IOCTL_IT8888_DMA_INFO, NULL, 0, &info, sizeof(info), &r))
        return 1;

    printf("dma-info: logical=0x%llx size=%u kva=0x%llx\n",
           (unsigned long long)info.LogicalAddress,
           info.Size,
           (unsigned long long)info.KernelVaForDebug);

    if (info.Size < count || info.LogicalAddress >= 0x01000000ULL) {
        fprintf(stderr, "ERROR: need existing low DMA buffer below 16MiB; run dma-alloc-low 65536 first\n");
        return 3;
    }

    IT8888_DMA_MEMOP fill;
    memset(&fill, 0, sizeof(fill));
    fill.Offset = 0;
    fill.Count = count;
    fill.Value = marker;
    if (!ioctl(h, IOCTL_IT8888_DMA_FILL, &fill, sizeof(fill), NULL, 0, &r))
        return 1;
    printf("host dma filled offset=0 count=%u value=0x%02x\n", count, marker);

    printf("clearing GUS DRAM target with 0x00...\n");
    if (isa8888_gf1_dram_fill(gb(h), base, dram, count, 0x00))
        return 1;

    uint8_t pre[4096];
    memset(pre, 0, sizeof(pre));
    if (isa8888_gf1_dram_read(gb(h), base, dram, pre, count))
        return 1;

    uint32_t pre_bad = 0;
    for (uint32_t i = 0; i < count; ++i) {
        if (pre[i] != 0x00) pre_bad++;
    }
    printf("preclear verify bad=%u\n", pre_bad);
    if (pre_bad) {
        printf("preclear first bytes:\n");
        land_print_first_bytes(dram, pre, count);
        return 4;
    }

    if (!ioctl(h, IOCTL_IT8888_DDMA_CLEAR, NULL, 0, NULL, 0, &r))
        return 1;

    IT8888_DDMA_REQUEST q;
    IT8888_DDMA_STATUS s;
    memset(&q, 0, sizeof(q));
    memset(&s, 0, sizeof(s));
    q.Channel = ch;
    q.Direction = 2;       /* system low DMA buffer -> GUS/PicoGUS DRAM */
    q.BufferOffset = 0;
    q.Count = count;
    q.Flags = 0x280;

    if (!ioctl(h, IOCTL_IT8888_DDMA_ARM, &q, sizeof(q), &s, sizeof(s), &r))
        return 1;

    printf("ddma armed ch=%u dir=%u base=0x%04x logical=0x%llx count=%u cmd=0x%02x mode=0x%02x flags=0x%08x\n",
           s.Channel, s.Direction, s.Base,
           (unsigned long long)s.LogicalAddress,
           s.Count, s.LastCommand, s.ModeReg, s.Flags);

    printf("kicking GUS DMA write-only...\n");
    if (land_gus_dma_kick_writeonly(h, base, dram, ctrl, settle_ms))
        return 1;

    uint8_t got[4096];
    memset(got, 0, sizeof(got));
    if (isa8888_gf1_dram_read(gb(h), base, dram, got, count))
        return 1;
    uint32_t bad = 0;
    uint32_t first_bad = 0xffffffffu;
    uint8_t first_actual = 0;
    for (uint32_t i = 0; i < count; ++i) {
        if (got[i] != marker) {
            if (first_bad == 0xffffffffu) {
                first_bad = i;
                first_actual = got[i];
            }
            bad++;
        }
    }

    printf("GUS DRAM first bytes after landing:\n");
    land_print_first_bytes(dram, got, count);

    if (bad) {
        printf("verify FAILED total_bad=%u first_bad=0x%x actual=0x%02x expected=0x%02x\n",
               bad, first_bad, first_actual, marker);
        return 5;
    }

    printf("verify OK total_bad=0\n");
    return 0;
}

/* ------------------------------------------------------------------------- */
/* DMA-fed WAV -> low host DMA -> IT8888 DDMA -> GUS DRAM                     */
/* ------------------------------------------------------------------------- */

typedef struct WAV_LOW_INFO {
    uint8_t *data;
    uint32_t data_size;
    uint16_t channels;
    uint16_t bits;
    uint32_t rate;
    uint16_t block_align;
} WAV_LOW_INFO;

static uint16_t rd16le_low(const uint8_t *p)
{
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd32le_low(const uint8_t *p)
{
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static int wav_low_load(const char *path, WAV_LOW_INFO *w)
{
    memset(w, 0, sizeof(*w));

    FILE *f = isa8888_fopen(path, "rb");
    if (!f) {
        fprintf(stderr, "failed to open wav: %s\n", path);
        return 1;
    }

    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return 1; }
    long flen_l = ftell(f);
    if (flen_l < 44) { fclose(f); return 1; }
    if (fseek(f, 0, SEEK_SET) != 0) { fclose(f); return 1; }

    uint32_t flen = (uint32_t)flen_l;
    uint8_t *file = (uint8_t*)malloc(flen);
    if (!file) { fclose(f); return 1; }

    if (fread(file, 1, flen, f) != flen) {
        free(file);
        fclose(f);
        return 1;
    }
    fclose(f);

    if (memcmp(file, "RIFF", 4) != 0 || memcmp(file + 8, "WAVE", 4) != 0) {
        fprintf(stderr, "not RIFF/WAVE\n");
        free(file);
        return 1;
    }

    uint32_t pos = 12;
    int got_fmt = 0;
    int got_data = 0;
    uint8_t *pcm = NULL;
    uint32_t pcm_size = 0;

    while (pos + 8 <= flen) {
        uint8_t *ck = file + pos;
        uint32_t sz = rd32le_low(ck + 4);
        pos += 8;
        if (pos + sz > flen) break;

        if (memcmp(ck, "fmt ", 4) == 0 && sz >= 16) {
            uint16_t fmt = rd16le_low(file + pos + 0);
            w->channels = rd16le_low(file + pos + 2);
            w->rate = rd32le_low(file + pos + 4);
            w->block_align = rd16le_low(file + pos + 12);
            w->bits = rd16le_low(file + pos + 14);

            if (fmt != 1) {
                fprintf(stderr, "only PCM WAV supported, fmt=%u\n", fmt);
                free(file);
                return 1;
            }
            if (!(w->channels == 1 || w->channels == 2) ||
                !(w->bits == 8 || w->bits == 16) ||
                w->block_align == 0) {
                fprintf(stderr, "unsupported WAV: ch=%u bits=%u align=%u\n",
                        w->channels, w->bits, w->block_align);
                free(file);
                return 1;
            }
            got_fmt = 1;
        } else if (memcmp(ck, "data", 4) == 0) {
            pcm_size = sz;
            pcm = (uint8_t*)malloc(pcm_size);
            if (!pcm) { free(file); return 1; }
            memcpy(pcm, file + pos, pcm_size);
            got_data = 1;
        }

        pos += sz + (sz & 1);
    }

    free(file);

    if (!got_fmt || !got_data) {
        fprintf(stderr, "missing fmt/data chunk\n");
        if (pcm) free(pcm);
        return 1;
    }

    w->data = pcm;
    w->data_size = pcm_size;
    return 0;
}

static void wav_low_free(WAV_LOW_INFO *w)
{
    if (w->data) free(w->data);
    memset(w, 0, sizeof(*w));
}

static int clamp_i32_low(int v, int lo, int hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static int wav_low_decode_xor80(const WAV_LOW_INFO *w,
                                uint32_t src_offset_samples,
                                uint32_t requested_samples,
                                int gain_percent,
                                uint8_t *out,
                                uint32_t *out_count)
{
    uint32_t total_frames = w->data_size / w->block_align;
    if (src_offset_samples >= total_frames) {
        *out_count = 0;
        return 0;
    }

    uint32_t avail = total_frames - src_offset_samples;
    uint32_t n = requested_samples;
    if (n == 0 || n > avail) n = avail;
    if (n > IT8888_DMA_WRITE_MAX) n = IT8888_DMA_WRITE_MAX;

    for (uint32_t i = 0; i < n; ++i) {
        const uint8_t *p = w->data + (uint64_t)(src_offset_samples + i) * w->block_align;
        int sample = 0;

        if (w->bits == 8) {
            int s0 = (int)p[0] - 128;
            if (w->channels == 2) {
                int s1 = (int)p[1] - 128;
                sample = (s0 + s1) / 2;
            } else {
                sample = s0;
            }
        } else {
            int16_t s0 = (int16_t)rd16le_low(p);
            if (w->channels == 2) {
                int16_t s1 = (int16_t)rd16le_low(p + 2);
                sample = ((int)s0 + (int)s1) / 512; /* average then /256 */
            } else {
                sample = ((int)s0) / 256;
            }
        }

        sample = (sample * gain_percent) / 100;
        sample = clamp_i32_low(sample, -128, 127);

        uint8_t unsigned_u8 = (uint8_t)(sample + 128);
        out[i] = (uint8_t)(unsigned_u8 ^ 0x80);
    }

    *out_count = n;
    return 0;
}

static uint32_t fnv1a_low(const uint8_t *p, uint32_t n)
{
    uint32_t h = 2166136261u;
    for (uint32_t i = 0; i < n; ++i) {
        h ^= p[i];
        h *= 16777619u;
    }
    return h;
}

static int dma_write_low_buffer(HANDLE h, const uint8_t *buf, uint32_t count)
{
    if (count == 0 || count > IT8888_DMA_WRITE_MAX)
        return 1;

    IT8888_DMA_WRITE *wr = (IT8888_DMA_WRITE*)calloc(1, sizeof(IT8888_DMA_WRITE));
    if (!wr)
        return 1;

    wr->Offset = 0;
    wr->Count = count;
    memcpy(wr->Data, buf, count);

    DWORD r;
    int rc = ioctl(h, IOCTL_IT8888_DMA_WRITE, wr, sizeof(*wr), NULL, 0, &r) ? 0 : 1;
    free(wr);
    return rc;
}


/* ------------------------------------------------------------------------- */
/* Play already-DDMA-loaded GUS DRAM region using GF1 packed byte addresses    */



static int land_gus_voice_stop_local(HANDLE h, uint16_t base, uint8_t voice)
{
    if (isa8888_gf1_voice(gb(h), base, voice)) return 1;
    if (isa8888_gf1_write8(gb(h), base, 0x00, 0x03)) return 1; /* stop voice */
    if (isa8888_gf1_write8(gb(h), base, 0x0d, 0x03)) return 1; /* stop vol ramp */
    return 0;
}


static int land_gus_play_ddma_loaded_region(HANDLE h,
                                            uint16_t base,
                                            uint32_t dram,
                                            uint32_t count,
                                            uint16_t freq,
                                            uint32_t play_ms)
{
    /*
       Use the exact known-good playback stack.

       The experimental local voice setup was silent even though it programmed
       apparently reasonable registers and enabled DAC.  The known-good path
       used by gus-wav-play-full-gf1-clean-safe / gus-play-safe is:

         gus_enable_dac_sequence()
         gus_start_voice_gf1addr(... ctrl=0x00 active=0x0d
                                  vol=0xf000 volctrl=0x00 pan=0x08)

       That helper also writes the additional volume-related GF1 registers
       0x07 and 0x08 before 0x09, which the local helper did not.
    */
    if (count == 0)
        return 1;

    printf("playing DDMA-loaded region using known-good GF1 voice path: dram=0x%06x count=%u freq=0x%04x play_ms=%u\n",
           dram, count, freq, play_ms);

    if (gus_enable_dac_sequence(h, base))
        return 1;

    if (gus_start_voice_gf1addr(h,
                                base,
                                dram,
                                count,
                                freq,
                                0x00,   /* ctrl: clean xor80/signed-style one-shot */
                                0x0d,   /* active voices */
                                0xf000, /* volume */
                                0x00,   /* volume control: no ramp */
                                0x08))  /* center pan */
        return 1;

    if (play_ms > 0) {
        Sleep(play_ms);
        /*
           Prefer the established stop helper if present in this tree.
           land_gus_voice_stop_local remains as fallback.
        */
#ifdef __cplusplus
        /* unreachable in C build; keeps preprocessors quiet if imported elsewhere */
#endif
        if (land_gus_voice_stop_local(h, base, 0)) return 1;
        printf("auto-stopped voice 0\n");
    }

    return 0;
}

/* ------------------------------------------------------------------------- */
/* Post-transfer DDMA quiesce: write-only, no DDMA/status reads                */
static int cmd_gus_ddma_wav_load_low_safe(HANDLE h, int ac, char **av)
{
    if (ac < 5) {
        puts("gus-ddma-wav-load-low-safe <gus_base> <wav> <dram_addr> [src_offset_samples] [samples] [gain] [freq] [ctrl] [settle_ms] [play_ms]");
        puts("example: gus-ddma-wav-load-low-safe 0x8240 .\\test.wav 0x0100 0 4096 400 0x03c0 0x01 1500 1200");
        puts("requires prior: dma-alloc-low 65536");
        return 2;
    }

    uint16_t base = (uint16_t)u32(av[2]);
    const char *wav_path = av[3];
    uint32_t dram = u32(av[4]);
    uint32_t src_off = (ac > 5) ? u32(av[5]) : 0;
    uint32_t samples_req = (ac > 6) ? u32(av[6]) : 65536;
    int gain = (ac > 7) ? (int)u32(av[7]) : 400;
    uint32_t freq = (ac > 8) ? u32(av[8]) : 0x03c0;
    uint8_t ctrl = (ac > 9) ? (uint8_t)u32(av[9]) : 0x01;
    uint32_t settle_ms = (ac > 10) ? u32(av[10]) : 800;
    uint32_t play_ms = (ac > 11) ? u32(av[11]) : 0;

    (void)freq; /* reserved for the next patch: no-upload playback */

    if (samples_req == 0 || samples_req > IT8888_DMA_WRITE_MAX)
        samples_req = IT8888_DMA_WRITE_MAX;
    if (settle_ms > 3000) settle_ms = 3000;
    if (play_ms > 10000) play_ms = 10000;
    if (gain < 1) gain = 1;
    if (gain > 2000) gain = 2000;

    printf("gus-ddma-wav-load-low-safe base=0x%04x wav=%s dram=0x%06x src_off=%u samples_req=%u gain=%d freq=0x%04x ctrl=0x%02x settle=%ums play_ms=%u\n",
           base, wav_path, dram, src_off, samples_req, gain, freq, ctrl, settle_ms, play_ms);

    DWORD r;
    IT8888_DMA_INFO info;
    memset(&info, 0, sizeof(info));
    if (!ioctl(h, IOCTL_IT8888_DMA_INFO, NULL, 0, &info, sizeof(info), &r))
        return 1;

    printf("dma-info: logical=0x%llx size=%u kva=0x%llx\n",
           (unsigned long long)info.LogicalAddress,
           info.Size,
           (unsigned long long)info.KernelVaForDebug);

    if (info.Size < samples_req || info.LogicalAddress >= 0x01000000ULL) {
        fprintf(stderr, "ERROR: need existing low DMA buffer below 16MiB; run dma-alloc-low 65536 first\n");
        return 3;
    }

    WAV_LOW_INFO w;
    if (wav_low_load(wav_path, &w))
        return 1;

    printf("wav: rate=%u channels=%u bits=%u data=%u block_align=%u\n",
           w.rate, w.channels, w.bits, w.data_size, w.block_align);

    uint8_t *encoded = (uint8_t*)malloc(IT8888_DMA_WRITE_MAX);
    if (!encoded) {
        wav_low_free(&w);
        return 1;
    }

    uint32_t n = 0;
    if (wav_low_decode_xor80(&w, src_off, samples_req, gain, encoded, &n) || n == 0) {
        fprintf(stderr, "decode produced zero samples\n");
        free(encoded);
        wav_low_free(&w);
        return 1;
    }

    wav_low_free(&w);

    printf("encoded samples=%u hash=%08x first bytes:", n, fnv1a_low(encoded, n));
    for (uint32_t i = 0; i < 16 && i < n; ++i)
        printf(" %02x", encoded[i]);
    printf("\n");
        if (dma_write_low_buffer(h, encoded, n)) {
        fprintf(stderr, "IOCTL_IT8888_DMA_WRITE failed\n");
        free(encoded);
        return 1;
    }
    printf("host low DMA buffer written with encoded WAV bytes\n");
    printf("skipping target preclear; final exact DDMA verify is authoritative\n");
if (!ioctl(h, IOCTL_IT8888_DDMA_CLEAR, NULL, 0, NULL, 0, &r)) {
        free(encoded);
        return 1;
    }

    IT8888_DDMA_REQUEST q;
    IT8888_DDMA_STATUS s;
    memset(&q, 0, sizeof(q));
    memset(&s, 0, sizeof(s));
    q.Channel = 1;
    q.Direction = 2;
    q.BufferOffset = 0;
    q.Count = n;
    q.Flags = 0x280;
        if (!ioctl(h, IOCTL_IT8888_DDMA_ARM, &q, sizeof(q), &s, sizeof(s), &r)) {
        free(encoded);
        return 1;
    }

    printf("ddma armed ch=%u dir=%u base=0x%04x logical=0x%llx count=%u cmd=0x%02x mode=0x%02x flags=0x%08x\n",
           s.Channel, s.Direction, s.Base,
           (unsigned long long)s.LogicalAddress,
           s.Count, s.LastCommand, s.ModeReg, s.Flags);

    printf("kicking GUS DMA write-only...\n");
        if (land_gus_dma_kick_writeonly(h, base, dram, ctrl, settle_ms)) {
        free(encoded);
        return 1;
    }

    /*
       Important: on the real bridge/PicoGUS path, a readback immediately after
       the GUS DMA kick can be a false negative even when the transfer lands a
       moment later.  Do not raw-read DDMA status.  Just give the GUS side a
       quiet post-DMA window, then retry DRAM verification.
    */
    Sleep(500);

    uint8_t *got = (uint8_t*)malloc(n);
    if (!got) {
        free(encoded);
        return 1;
    }

    uint32_t bad = 0xffffffffu;
    uint32_t first_bad = 0xffffffffu;
    uint32_t attempt = 0;

    for (attempt = 1; attempt <= 10; ++attempt) {
        if (isa8888_gf1_dram_read(gb(h), base, dram, got, n)) {
            free(got);
            free(encoded);
            return 1;
        }

        bad = 0;
        first_bad = 0xffffffffu;
        for (uint32_t i = 0; i < n; ++i) {
            if (got[i] != encoded[i]) {
                if (first_bad == 0xffffffffu) first_bad = i;
                bad++;
            }
        }

        printf("verify attempt %u: hash=%08x bad=%u first bytes:",
               attempt, fnv1a_low(got, n), bad);
        for (uint32_t i = 0; i < 16 && i < n; ++i)
            printf(" %02x", got[i]);
        printf("\n");

        if (bad == 0)
            break;

        Sleep(500);
    }

    if (bad) {
        printf("verify FAILED after %u attempts total_bad=%u first_bad=0x%x got=0x%02x expected=0x%02x\n",
               attempt - 1, bad, first_bad,
               first_bad == 0xffffffffu ? 0 : got[first_bad],
               first_bad == 0xffffffffu ? 0 : encoded[first_bad]);
        printf("NOTE: if an immediate external gus-dram-dump now matches the host buffer, this was still a timing/readback false-negative.\n");
        free(got);
        free(encoded);
        return 5;
    }

    printf("verify OK total_bad=0 bytes=%u attempts=%u\n", n, attempt);
    /* post-transfer quiesce disabled:
       DDMA/GUS quiesce writes after a completed transfer can wedge this platform.
       The verified single-chunk path should return immediately here.
    */
if (play_ms > 0) {
        if (land_gus_play_ddma_loaded_region(h, base, dram, n, (uint16_t)freq, play_ms)) {
            free(got);
            free(encoded);
            return 1;
        }
    } else {
        printf("loaded only; pass play_ms > 0 to audition from dram=0x%06x bytes=%u\n", dram, n);
    }
free(got);
    free(encoded);
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Chunked DMA-fed WAV upload: repeats proven <=4KiB DDMA primitive            */

/* ------------------------------------------------------------------------- */
/* Play an already-loaded GUS/PicoGUS DRAM region                             */
/* ------------------------------------------------------------------------- */

static int cmd_gus_play_loaded_region_safe(HANDLE h, int ac, char **av)
{
    if (ac < 5) {
        puts("gus-play-loaded-region-safe <gus_base> <dram_addr> <bytes> [freq] [play_ms]");
        puts("example: gus-play-loaded-region-safe 0x8240 0x000100 4096 0x03c0 140");
        puts("plays already-loaded GUS DRAM; does not upload");
        return 2;
    }

    uint16_t base = (uint16_t)u32(av[2]);
    uint32_t dram = u32(av[3]);
    uint32_t bytes = u32(av[4]);
    uint16_t freq = (ac > 5) ? (uint16_t)u32(av[5]) : 0x03c0;
    uint32_t play_ms = (ac > 6) ? u32(av[6]) : 150;

    if (bytes == 0) {
        fprintf(stderr, "bytes must be nonzero\n");
        return 2;
    }
    if (bytes > 65536) {
        fprintf(stderr, "bytes capped to 65536 for safe audition\n");
        bytes = 65536;
    }
    if (play_ms > 10000)
        play_ms = 10000;

    printf("gus-play-loaded-region-safe base=0x%04x dram=0x%06x bytes=%u freq=0x%04x play_ms=%u\n",
           base, dram, bytes, freq, play_ms);

    if (land_gus_play_ddma_loaded_region(h, base, dram, bytes, freq, play_ms))
        return 1;

    return 0;
}

/* ===================================================================== */
/* 2026-12-01: DDMA finish + proven-path tone test                        */
/* ===================================================================== */

static int ddma_finish_once(HANDLE h, IT8888_DDMA_FINISH_RESULT *res)
{
    DWORD r;
    IT8888_DDMA_FINISH_RESULT local;
    if (!res) res = &local;
    memset(res, 0, sizeof(*res));
    /* The IOCTL may return STATUS_DEVICE_NOT_READY with a filled result. */
    ioctl(h, IOCTL_IT8888_DDMA_FINISH, NULL, 0, res, sizeof(*res), &r);
    printf("ddma-finish was_armed=%u ch=%u base=0x%04x cfg04=0x%08x retries=%u cfg54=0x%08x auto_finish=%u -> %s\n",
           res->WasArmed, res->Channel, res->Base, res->CfgCmdStatus, res->ReadRetries, res->Cfg54Before,
           res->AutoFinishCount,
           (res->CfgCmdStatus == 0xFFFFFFFFu) ? "DEVICE STILL NOT RESPONDING" : "device responding");
    return (res->CfgCmdStatus == 0xFFFFFFFFu) ? 1 : 0;
}

static int cmd_ddma_finish(HANDLE h)
{
    return ddma_finish_once(h, NULL);
}

/*
 * Wait for the GF1 to report DMA terminal count (reg 41h bit 6) using only
 * ISA I/O - never the IT8888 DDMA window.  Returns 0 on TC, 1 on timeout.
 * *ctrl_io: in = what gus_dma_kick_once saw, out = the last value.
 */
static int gus_wait_dma_tc(HANDLE h, uint16_t base, uint32_t timeout_ms, uint8_t *ctrl_io)
{
    uint32_t waited = 0;
    uint8_t ctrl = 0;
    if (*ctrl_io & 0x40) return 0;
    while (waited <= timeout_ms) {
        if (isa8888_gf1_read8(gb(h), base, 0x41, &ctrl)) return 1;
        if (ctrl & 0x40) { *ctrl_io = ctrl; return 0; }
        Sleep(10);
        waited += 10;
    }
    *ctrl_io = ctrl;
    return 1;
}

/*
 * gus-ddma-tone-test <gus_base> <dram_addr> <bytes> [wave] [freq] [play_ms] [channel]
 *
 * The whole proven path in one command:
 *   1. synthesize <bytes> of 8-bit unsigned audio into the host DMA buffer
 *   2. zero the target GUS DRAM region
 *   3. ddma-arm <channel> RAM->ISA, ddma-start
 *   4. GF1 DMA kick (reg 42h = dram>>4, reg 41h = 0x01)
 *   5. wait for GF1 TC via reg 41h bit 6 (ISA I/O only)
 *   6. ddma-finish (mask + master clear, then one config read)
 *   7. verify the first 64 bytes of DRAM against the buffer
 *   8. play the region with the existing loaded-region player
 *
 * wave: square | sine | noise | ramp   (default square)
 */
static int cmd_gus_ddma_tone_test(HANDLE h, int ac, char **av)
{
    if (ac < 5) {
        puts("gus-ddma-tone-test <gus_base> <dram_addr> <bytes> [wave] [freq] [play_ms] [channel]");
        puts("example: gus-ddma-tone-test 0x8240 0x000100 8192 square 0x03c0 1500");
        puts("wave: square | sine | noise | ramp");
        return 2;
    }

    uint16_t base = (uint16_t)u32(av[2]);
    uint32_t dram = u32(av[3]);
    uint32_t bytes = u32(av[4]);
    const char *wave = (ac > 5) ? av[5] : "square";
    uint16_t freq = (ac > 6) ? (uint16_t)u32(av[6]) : 0x03c0;
    uint32_t play_ms = (ac > 7) ? u32(av[7]) : 1500;
    uint8_t channel = 1;

    if (ac > 8) {
        char *end = NULL;
        unsigned long v = strtoul(av[8], &end, 0);
        if (end == av[8] || *end != '\0' || v > 7 || v == 4) {
            fprintf(stderr, "channel must be a number 0-3 or 5-7, got '%s'\n", av[8]);
            return 2;
        }
        channel = (uint8_t)v;
    }
    /*
       2026-12-01: arming channel 0 by accident (a pasted "init" parsed as 0)
       hard-froze the machine: nothing drives DREQ0 on this card, the floating
       pin looked like a request, and the IT8888 parked the ISA bus waiting for
       a DACK nobody answered.  Only unmask channels with a real requester.
    */
    if (channel != 1 && channel != 3 && channel != 5 && channel != 7) {
        fprintf(stderr, "refusing channel %u: no known DREQ source on this card (PicoGUS uses 1/3/5/7). "
                        "Edit the check in cmd_gus_ddma_tone_test if you have wired it.\n", channel);
        return 2;
    }
    if (strchr(av[4], '.') || strstr(av[4], "\\")) {
        fprintf(stderr, "argument '%s' looks like a pasted path; aborting\n", av[4]);
        return 2;
    }

    if (bytes == 0 || bytes > IT8888_DMA_WRITE_MAX) {
        fprintf(stderr, "bytes must be 1..%u\n", (unsigned)IT8888_DMA_WRITE_MAX);
        return 2;
    }
    if ((dram & 0xF) != 0) {
        fprintf(stderr, "dram_addr must be 16-byte aligned (GF1 DMA address register is in 16-byte units)\n");
        return 2;
    }

    printf("gus-ddma-tone-test base=0x%04x dram=0x%06x bytes=%u wave=%s freq=0x%04x play_ms=%u ch=%u\n",
           base, dram, bytes, wave, freq, play_ms, channel);

    /* 1. synthesize into host DMA buffer */
    IT8888_DMA_WRITE *wr = (IT8888_DMA_WRITE *)calloc(1, sizeof(*wr));
    if (!wr) { fprintf(stderr, "out of memory\n"); return 1; }
    wr->Offset = 0;
    wr->Count = bytes;
    {
        uint32_t i;
        uint32_t seed = 0x12345678u;
        const uint32_t period = 64;                /* ~ 690 Hz at 44.1k; audible at any GF1 rate */
        for (i = 0; i < bytes; ++i) {
            uint8_t v;
            if (_stricmp(wave, "sine") == 0) {
                double ph = 6.283185307179586 * (double)(i % period) / (double)period;
                v = (uint8_t)(128.0 + 100.0 * sin(ph));
            } else if (_stricmp(wave, "noise") == 0) {
                seed = seed * 1103515245u + 12345u;
                v = (uint8_t)(128 + (int8_t)((seed >> 16) & 0xFF) / 2);
            } else if (_stricmp(wave, "ramp") == 0) {
                v = (uint8_t)(i & 0xFF);
            } else {
                v = ((i % period) < (period / 2)) ? 0xE0 : 0x20;   /* square */
            }
            wr->Data[i] = v;
        }
        /* fade the last 64 bytes to mid-scale so a one-shot ends without a click */
        for (i = (bytes > 64 ? bytes - 64 : 0); i < bytes; ++i) {
            int k = (int)(bytes - i);
            wr->Data[i] = (uint8_t)(128 + (((int)wr->Data[i] - 128) * k) / 64);
        }
    }
    {
        DWORD r;
        if (!ioctl(h, IOCTL_IT8888_DMA_WRITE, wr, sizeof(*wr), NULL, 0, &r)) {
            fprintf(stderr, "IOCTL_IT8888_DMA_WRITE failed (run dma-alloc-low 65536 first)\n");
            free(wr);
            return 1;
        }
    }

    /* 2. zero target DRAM (first 64 bytes is enough for the verify; GF1 DMA overwrites the rest) */
    {
        uint32_t i;
        for (i = 0; i < 64 && i < bytes; ++i) {
            if (isa8888_gf1_dram_addr(gb(h), base, dram + i)) { free(wr); return 1; }
            if (port_out8(h, (uint16_t)(base + 0x107), 0x80)) { free(wr); return 1; }
        }
    }

    /* 3. arm + start: RAM->ISA, master clear + unmask, skip cfg re-init */
    {
        IT8888_DDMA_REQUEST q;
        IT8888_DDMA_STATUS st;
        DWORD r;
        memset(&q, 0, sizeof(q));
        q.Channel = channel;
        q.Direction = IT8888_DIR_RAM_TO_ISA;
        q.BufferOffset = 0;
        q.Count = bytes;
        q.Flags = IT8888_DDMA_FLAG_MASTER_CLEAR | IT8888_DDMA_FLAG_UNMASK | IT8888_DDMA_FLAG_NO_CFG_INIT;
        if (!ioctl(h, IOCTL_IT8888_DDMA_ARM, &q, sizeof(q), &st, sizeof(st), &r)) {
            fprintf(stderr, "ddma-arm failed\n");
            free(wr);
            return 1;
        }
        if (!ioctl(h, IOCTL_IT8888_DDMA_START, NULL, 0, &st, sizeof(st), &r)) {
            fprintf(stderr, "ddma-start failed\n");
            free(wr);
            return 1;
        }
        printf("  armed ch=%u base=0x%04x logical=0x%llx count=%u\n",
               st.Channel, st.Base, (unsigned long long)st.LogicalAddress, st.Count);
    }

    /* 4. kick */
    uint8_t ctrl = 0;
    if (gus_dma_kick_once(h, base, (uint16_t)(dram >> 4), 0x01, 50, &ctrl)) {
        ddma_finish_once(h, NULL);
        free(wr);
        return 1;
    }

    /* 5. wait for TC (ISA I/O only) */
    {
        int tmo = gus_wait_dma_tc(h, base, 3000, &ctrl);
        printf("  GF1 ctrl after wait = 0x%02x (%s)\n", ctrl, tmo ? "TIMEOUT - no TC" : "TC");
        /* 6. finish regardless - this is the step that keeps the box alive */
        if (ddma_finish_once(h, NULL)) {
            fprintf(stderr, "IT8888 not responding after finish; stop here and reboot before more DDMA\n");
            free(wr);
            return 1;
        }
        if (tmo) { free(wr); return 1; }
    }

    /* 7. verify */
    {
        uint32_t i, bad = 0, n = (bytes < 64) ? bytes : 64;
        for (i = 0; i < n; ++i) {
            uint8_t v = 0;
            if (isa8888_gf1_peek(gb(h), base, dram + i, &v)) { free(wr); return 1; }
            if (v != wr->Data[i]) {
                if (bad < 8) printf("  mismatch @%u: dram=%02x buf=%02x\n", i, v, wr->Data[i]);
                bad++;
            }
        }
        printf("  verify first %u bytes: %u mismatches -> %s\n", n, bad, bad ? "FAIL" : "OK");
        if (bad) { free(wr); return 1; }
    }
    free(wr);

    /* 8. play it */
    printf("  playing %u bytes from DRAM 0x%06x for %u ms\n", bytes, dram, play_ms);
    return land_gus_play_ddma_loaded_region(h, base, dram, bytes, freq, play_ms);
}


/*
 * gus-ddma-wav-stream <gus_base> <wav> [dram_addr] [max_bytes] [chunk_bytes] [decimate] [ctrl]
 *
 * Load a WAV into GUS DRAM over the proven DDMA path, chunk by chunk, then play
 * the whole region once with the known-good GF1 voice path.
 *   - any PCM WAV (8/16-bit, mono/stereo); converted to 8-bit unsigned mono
 *   - decimate N keeps every Nth sample (2 turns 44.1k into 22.05k) so a song
 *     fits the 1 MB GUS DRAM
 *   - each chunk: DMA_WRITE -> arm ch1 RAM->ISA -> GF1 kick -> wait TC (ISA I/O)
 *     -> ddma-finish.  Nothing reads the DDMA window.
 * Defaults: dram 0x000100, max 0xE0000 bytes (896 KB), chunk 32768, decimate 2, ctrl 0x01.
 */
static int cmd_gus_ddma_wav_stream(HANDLE h, int ac, char **av)
{
    if (ac < 4) {
        puts("gus-ddma-wav-stream <gus_base> <wav> [dram_addr] [max_bytes] [chunk_bytes] [decimate] [ctrl]");
        puts("example: gus-ddma-wav-stream 0x8240 .\\e1m1.wav 0x000100 0xE0000 32768 2");
        puts("requires prior: dma-alloc-low 65536");
        return 2;
    }

    uint16_t base = (uint16_t)u32(av[2]);
    const char *path = av[3];
    uint32_t dram0 = (ac > 4) ? u32(av[4]) : 0x000100;
    uint32_t max_bytes = (ac > 5) ? u32(av[5]) : 0xE0000;
    uint32_t chunk = (ac > 6) ? u32(av[6]) : 32768;
    uint32_t decim = (ac > 7) ? u32(av[7]) : 2;
    uint8_t ctrl = (ac > 8) ? (uint8_t)u32(av[8]) : 0x01;

    if ((dram0 & 0xF) != 0) { fprintf(stderr, "dram_addr must be 16-byte aligned\n"); return 2; }
    if (chunk == 0 || chunk > 65536) chunk = 32768;
    if (chunk & 0xF) chunk &= ~0xFu;
    if (decim == 0) decim = 1;
    if (dram0 + max_bytes > 0x100000) max_bytes = 0x100000 - dram0;

    /* ---- load + convert WAV to u8 mono with decimation ---- */
    GUS_WAV_INFO wi;
    memset(&wi, 0, sizeof(wi));
    if (wav_read_info(path, &wi)) return 1;
    if (!(wi.bits_per_sample == 8 || wi.bits_per_sample == 16) || wi.channels == 0 || wi.channels > 2) {
        fprintf(stderr, "unsupported WAV: %u-bit %u ch\n", wi.bits_per_sample, wi.channels);
        return 1;
    }

    uint32_t bpf = (uint32_t)wi.channels * (wi.bits_per_sample / 8u);
    uint32_t frames = wi.data_size / bpf;
    uint32_t out_n = frames / decim;
    if (out_n > max_bytes) out_n = max_bytes;
    out_n &= ~0xFu;
    if (out_n == 0) { fprintf(stderr, "nothing to play\n"); return 1; }

    uint8_t *pcm = (uint8_t *)malloc(out_n);
    uint8_t *raw = (uint8_t *)malloc((size_t)out_n * decim * bpf);
    if (!pcm || !raw) { fprintf(stderr, "out of memory\n"); free(pcm); free(raw); return 1; }

    {
        FILE *f = isa8888_fopen(path, "rb");
        if (!f) { fprintf(stderr, "cannot open %s\n", path); free(pcm); free(raw); return 1; }
        fseek(f, (long)wi.data_offset, SEEK_SET);
        size_t want = (size_t)out_n * decim * bpf;
        size_t got = fread(raw, 1, want, f);
        fclose(f);
        if (got < want) { out_n = (uint32_t)(got / (decim * bpf)) & ~0xFu; }
        uint32_t i;
        for (i = 0; i < out_n; ++i) {
            const uint8_t *fr = raw + (size_t)i * decim * bpf;
            int acc = 0, c;
            for (c = 0; c < wi.channels; ++c) {
                if (wi.bits_per_sample == 8) acc += (int)fr[c] - 128;
                else acc += (int16_t)(fr[c * 2] | (fr[c * 2 + 1] << 8)) / 256;
            }
            acc /= wi.channels;
            /* GF1 8-bit samples are signed; the player uses ctrl 0x00 (no xor80). */
            pcm[i] = (uint8_t)(int8_t)acc;
        }
    }
    free(raw);

    uint32_t eff_rate = wi.sample_rate / decim;
    uint16_t freq = (uint16_t)(0x0400u / decim);         /* 0x0400 = 1.0x at 44.1 kHz, 14 voices */
    if (freq < 0x0100) freq = 0x0100;
    uint32_t play_ms = (uint32_t)((unsigned long long)out_n * 1000ull / (eff_rate ? eff_rate : 1)) + 300;

    printf("gus-ddma-wav-stream %s: %u Hz %u-bit %uch -> %u bytes u8 mono @ %u Hz (decim %u), dram 0x%06x..0x%06x, chunk %u, freq 0x%04x\n",
           path, wi.sample_rate, wi.bits_per_sample, wi.channels, out_n, eff_rate, decim, dram0, dram0 + out_n - 1, chunk, freq);

    /* ---- stream chunks over DDMA ---- */
    IT8888_DMA_WRITE *wr = (IT8888_DMA_WRITE *)calloc(1, sizeof(*wr));
    if (!wr) { free(pcm); return 1; }

    uint32_t off = 0, nchunks = 0;
    DWORD t0 = GetTickCount();
    while (off < out_n) {
        uint32_t n = out_n - off;
        if (n > chunk) n = chunk;

        wr->Offset = 0;
        wr->Count = n;
        memcpy(wr->Data, pcm + off, n);
        {
            DWORD r;
            if (!ioctl(h, IOCTL_IT8888_DMA_WRITE, wr, sizeof(*wr), NULL, 0, &r)) {
                fprintf(stderr, "DMA_WRITE failed at offset %u\n", off); break;
            }
        }
        {
            IT8888_DDMA_REQUEST q; IT8888_DDMA_STATUS st; DWORD r;
            memset(&q, 0, sizeof(q));
            q.Channel = 1; q.Direction = IT8888_DIR_RAM_TO_ISA; q.BufferOffset = 0; q.Count = n;
            q.Flags = IT8888_DDMA_FLAG_MASTER_CLEAR | IT8888_DDMA_FLAG_UNMASK | IT8888_DDMA_FLAG_NO_CFG_INIT;
            if (!ioctl(h, IOCTL_IT8888_DDMA_ARM, &q, sizeof(q), &st, sizeof(st), &r)) { fprintf(stderr, "arm failed\n"); break; }
            if (!ioctl(h, IOCTL_IT8888_DDMA_START, NULL, 0, &st, sizeof(st), &r)) { fprintf(stderr, "start failed\n"); break; }
        }
        /*
           Keep the CPU off the bridge while the transfer starts: 50 ms settle
           inside the kick (same as the tone test, which is known-good), then
           sleep for most of the expected transfer (~120 KB/s observed) before
           polling the GF1 at a gentle rate.  Polling at t=0 with no settle put
           the IT8888 into the retry-overflow / FF state on 2026-12-01.
        */
        uint8_t c = 0;
        if (gus_dma_kick_once(h, base, (uint16_t)((dram0 + off) >> 4), ctrl, 50, &c)) { ddma_finish_once(h, NULL); break; }
        {
            uint32_t expect_ms = (uint32_t)((unsigned long long)n * 1000ull / 120000ull);
            if (!(c & 0x40) && expect_ms > 60) Sleep(expect_ms - 50);
            int tmo = gus_wait_dma_tc(h, base, 5000, &c);
            printf("\n  chunk %u: %u bytes, GF1 ctrl=0x%02x %s\n", nchunks, n, c, tmo ? "TIMEOUT" : "TC");
            /*
               No grace here.  The channel is still unmasked with its count
               wrapped; a DREQ glitch in that window starts a fresh 64 KB
               transfer and the next CPU access freezes the box (chunk 1,
               2026-12-01 with a 30 ms sleep here).  Mask first, immediately;
               the driver's read-retry loop handles the PCI-side settling.
            */
            if (ddma_finish_once(h, NULL)) { fprintf(stderr, "IT8888 not responding; reboot before more DDMA\n"); break; }
            if (tmo) break;
        }
        nchunks++;
        off += n;
        printf("\r  %u/%u bytes (%u chunks, %lu ms)   ", off, out_n, nchunks, (unsigned long)(GetTickCount() - t0));
        fflush(stdout);
    }
    printf("\n");
    free(wr);

    if (off < out_n) { free(pcm); return 1; }

    /* ---- spot-verify 16 bytes at the start of each of the first 4 chunks ---- */
    {
        uint32_t k, bad = 0;
        for (k = 0; k < 4 && k * chunk < out_n; ++k) {
            uint32_t i;
            for (i = 0; i < 16; ++i) {
                uint8_t v = 0;
                if (isa8888_gf1_peek(gb(h), base, dram0 + k * chunk + i, &v)) break;
                if (v != pcm[k * chunk + i]) bad++;
            }
        }
        printf("  spot verify: %u mismatches\n", bad);
    }
    free(pcm);

    /* ---- play ---- */
    printf("  playing %u bytes (~%u ms)\n", out_n, play_ms);
    return land_gus_play_ddma_loaded_region(h, base, dram0, out_n, freq, play_ms);
}
/* io-timing (added 2026-12-11): how long one port access through the bridge
   takes, per kind of access, on the GUS ports the DOSBox-X bridge already uses
   (0x8240-0x824F, 0x8340-0x8347).  No PCI config, no DMA.  Uses
   IOCTL_IT8888_PORT_BATCH (4096 ops per call) when the driver has it, else one
   call per op.  Pokes GUS DRAM byte 0xFFFFF (top of 1 MB) with 0x00; restores
   the register select at the end.  Run it only with DOSBox-X closed. */
typedef struct { IT8888_PORT_BATCH_HEADER h; IT8888_PORT_BATCH_OP op[IT8888_BATCH_MAX_OPS]; } iot_batch;
static double iot_qpf;
static double iot_now_us(void) { LARGE_INTEGER t; QueryPerformanceCounter(&t); return (double)t.QuadPart * 1e6 / iot_qpf; }
static BOOL iot_single(HANDLE h, const IT8888_PORT_BATCH_OP *o, ULONG *v) {
  IT8888_PORT_ACCESS a, r; DWORD got = 0;
  memset(&a, 0, sizeof(a)); memset(&r, 0, sizeof(r));
  a.Port = o->Port; a.Width = o->Width; a.Value = o->Value;
  if (o->Flags & IT8888_BATCH_OP_WRITE)
    return DeviceIoControl(h, IOCTL_IT8888_PORT_WRITE, &a, sizeof(a), NULL, 0, &got, NULL);
  if (!DeviceIoControl(h, IOCTL_IT8888_PORT_READ, &a, sizeof(a), &r, sizeof(r), &got, NULL)) return FALSE;
  if (v) *v = r.Value;
  return TRUE;
}
/* Run 'pat' (np ops) repeated until n ops; print us per op. */
static int iot_case(HANDLE h, iot_batch *b, ULONG *vals, int use_batch, const char *name,
                    const IT8888_PORT_BATCH_OP *pat, unsigned np, unsigned n) {
  unsigned done = 0, calls = 0;
  double t0, total = 0, cmin = 1e99, cmax = 0;
  while (done < n) {
    unsigned k = n - done, i;
    if (!use_batch) k = np;
    else {
      if (k > IT8888_BATCH_MAX_OPS) k = IT8888_BATCH_MAX_OPS;
      k -= k % np;
      if (!k) k = np;
    }
    for (i = 0; i < k; ++i) b->op[i] = pat[i % np];
    t0 = iot_now_us();
    if (use_batch) {
      DWORD got = 0;
      memset(&b->h, 0, sizeof(b->h));
      b->h.Version = IT8888_BATCH_VERSION; b->h.Count = k;
      if (!DeviceIoControl(h, IOCTL_IT8888_PORT_BATCH, b, (DWORD)(sizeof(b->h) + k * sizeof(b->op[0])),
                           vals, (DWORD)(k * sizeof(ULONG)), &got, NULL)) {
        fprintf(stderr, "%s: batch failed: %lu\n", name, GetLastError()); return 1; }
    } else {
      for (i = 0; i < k; ++i)
        if (!iot_single(h, &b->op[i], NULL)) {
          fprintf(stderr, "%s: port access failed: %lu\n", name, GetLastError()); return 1; }
    }
    { double dt = (iot_now_us() - t0) / k; total += dt * k; if (dt < cmin) cmin = dt; if (dt > cmax) cmax = dt; }
    done += k; calls++;
  }
  printf("  %-44s %8.2f us/op  (calls: %u, per-call avg min %.2f max %.2f)\n", name, total / done, calls, cmin, cmax);
  return 0;
}
/* one write of a batch, from values known at run time */
static IT8888_PORT_BATCH_OP iot_opw(uint16_t port, uint8_t width, uint32_t value) {
  IT8888_PORT_BATCH_OP o = {0};
  o.Port = port;
  o.Width = width;
  o.Flags = IT8888_BATCH_OP_WRITE;
  o.Value = value;
  return o;
}
static int cmd_io_timing(HANDLE h, int ac, char **av) {
  unsigned n = ac > 2 ? (unsigned)u32(av[2]) : 20000u, pass;
  iot_batch *b = (iot_batch *)calloc(1, sizeof(iot_batch));
  ULONG *vals = (ULONG *)calloc(IT8888_BATCH_MAX_OPS, sizeof(ULONG));
  IT8888_PORT_ACCESS a, r; DWORD got = 0; UCHAR saved_sel;
  int use_batch, rc = 0;
  LARGE_INTEGER f;
#define OPW(p, w, v) { (uint16_t)(p), (uint8_t)(w), IT8888_BATCH_OP_WRITE, 0, 0, (uint32_t)(v) }
#define OPR(p, w)    { (uint16_t)(p), (uint8_t)(w), 0, 0, 0, 0 }
  const IT8888_PORT_BATCH_OP rd246[] = { OPR(0x8246, 1) }, rd343[] = { OPR(0x8343, 1) },
      wr343[] = { OPW(0x8343, 1, 0x43) }, rd347[] = { OPR(0x8347, 1) },
      wr344w[] = { OPW(0x8344, 2, 0xFFFF) }, wr347[] = { OPW(0x8347, 1, 0x00) },
      upl[] = { OPW(0x8344, 2, 0xFFFF), OPW(0x8347, 1, 0x00) },
      /* one 32-bit write = 3x4 addr lo, 3x5 addr hi (executes 43h), 3x6 (not a
         GUS write port: ignored), 3x7 data, if the IT8888 splits it low byte first */
      upl32[] = { OPW(0x8344, 4, 0x0000FFFFu) };
  if (!b || !vals || n < 2 || n > 10000000u) { free(b); free(vals); fprintf(stderr, "usage: io-timing [ops per case, default 20000]\n"); return 2; }
  QueryPerformanceFrequency(&f); iot_qpf = (double)f.QuadPart;
  memset(&b->h, 0, sizeof(b->h)); b->h.Version = IT8888_BATCH_VERSION; b->h.Count = 0;
  use_batch = DeviceIoControl(h, IOCTL_IT8888_PORT_BATCH, b, sizeof(b->h), NULL, 0, &got, NULL);
  printf("io-timing: %u ops per case, %s\n", n, use_batch ? "PORT_BATCH (time is bus + driver, almost no call overhead)"
                                                          : "one driver call per op (this driver has no PORT_BATCH)");
  memset(&a, 0, sizeof(a)); memset(&r, 0, sizeof(r));
  a.Port = 0x8343; a.Width = 1;
  if (!DeviceIoControl(h, IOCTL_IT8888_PORT_READ, &a, sizeof(a), &r, sizeof(r), &got, NULL)) {
    fprintf(stderr, "cannot read 0x8343 (window not set up this boot?): %lu\n", GetLastError()); free(b); free(vals); return 1; }
  saved_sel = (UCHAR)r.Value;
  /* DRAM address 0xFFFFF: reg 44h = 0x0F, reg 43h = 0xFFFF, then leave 43h selected */
  {
    const IT8888_PORT_BATCH_OP setup[] = { OPW(0x8343, 1, 0x44), OPW(0x8345, 1, 0x0F), OPW(0x8343, 1, 0x43), OPW(0x8344, 2, 0xFFFF) };
    unsigned i;
    for (i = 0; i < 4; ++i) if (!iot_single(h, &setup[i], NULL)) { rc = 1; goto out; }
  }
  for (pass = 0; pass < 2 && !rc; ++pass) {
    int bm = pass == 0 ? use_batch : 0;
    unsigned nn = pass == 0 ? n : (n / 10u < 2u ? 2u : n / 10u);
    if (pass == 1 && !use_batch) break; /* already measured that way */
    if (pass == 0) printf("%s:\n", bm ? "batched" : "one driver call per op");
    else printf("one driver call per op (%u ops per case), for the call overhead:\n", nn);
    rc |= iot_case(h, b, vals, bm, "read  0x8246 (IRQ status)", rd246, 1, nn);
    rc |= iot_case(h, b, vals, bm, "read  0x8343 (register select)", rd343, 1, nn);
    rc |= iot_case(h, b, vals, bm, "write 0x8343 = 43 (register select)", wr343, 1, nn);
    rc |= iot_case(h, b, vals, bm, "read  0x8347 (DRAM peek FFFFF)", rd347, 1, nn);
    rc |= iot_case(h, b, vals, bm, "write 0x8344 16-bit = FFFF (DRAM addr, 2 ISA)", wr344w, 1, nn);
    rc |= iot_case(h, b, vals, bm, "write 0x8347 = 00 (DRAM poke FFFFF)", wr347, 1, nn);
    rc |= iot_case(h, b, vals, bm, "upload pattern: 16-bit 0x8344 + 0x8347", upl, 2, nn);
    rc |= iot_case(h, b, vals, bm, "upload by one 32-bit write to 0x8344", upl32, 1, nn);
  }
  /* Does the 32-bit form really write the byte?  Poke 5A at FFFFF with it, peek
     it back with the proven path, then put 00 back. */
  if (!rc) {
    const IT8888_PORT_BATCH_OP chk[] = { OPW(0x8344, 4, 0x5A00FFFFu), OPW(0x8344, 2, 0xFFFF), OPR(0x8347, 1),
                                         OPW(0x8344, 2, 0xFFFF), OPW(0x8347, 1, 0x00), OPW(0x8344, 2, 0xFFFF), OPR(0x8347, 1) };
    ULONG got1 = 0, got2 = 0xFF;
    unsigned i;
    for (i = 0; i < 7 && !rc; ++i)
      if (!iot_single(h, &chk[i], i == 2 ? &got1 : i == 6 ? &got2 : NULL)) rc = 1;
    printf("32-bit upload check: wrote 5A at DRAM FFFFF with one 32-bit write, read back %02lX -> %s;"
           " restored 00 (reads %02lX)\n", got1 & 0xFF, (got1 & 0xFF) == 0x5A ? "WORKS" : "DOES NOT WORK", got2 & 0xFF);
  }
out:
  {
    IT8888_PORT_BATCH_OP o = iot_opw(0x8343, 1, saved_sel);
    iot_single(h, &o, NULL);
  }
  printf("register select restored to %02X\n", saved_sel);
  printf("Reading it: one 8-bit ISA I/O cycle should take ~1-2 us. If writes to 0x8343 and 0x8347 cost\n"
         "about the same and the 16-bit write costs ~2x, the time is per ISA cycle (bridge or card\n"
         "wait states). If the single-call numbers are much higher than the batched ones, the\n"
         "driver call is the cost.\n");
#undef OPW
#undef OPR
  free(b); free(vals);
  return rc;
}/* =====================================================================
 * ddma-step-test (added 2026-12-11): GUS DDMA uploads one deliberate step at
 * a time, to find which step of which cycle freezes the PC (the DOSBox-X
 * bridge locked the PC at the 2nd and the 17th 512-byte upload, while the
 * proven tone test and wav-stream ran 1-12 large transfers).
 *
 * Every hardware step is logged and the log is flushed to disk BEFORE the
 * step runs, so after a freeze and reboot the last line of the log names the
 * step that never finished.  Each cycle uses the proven sequence (DMA_WRITE,
 * arm ch1 RAM->ISA with master clear + unmask + no cfg init, start, GF1 kick
 * via reg 42h/41h, wait for GF1 TC on reg 41h bit 6 by ISA I/O only, finish
 * at once), then reads the first and last 16 bytes back by PIO.  Nothing reads
 * the DDMA window.  Stages go from the proven single transfer towards what the
 * bridge did; run one stage per run, reboot after any freeze.
 * ===================================================================== */
typedef struct {
  const char *what;
  unsigned count, bytes, gap_ms, first_ms, poll_ms, prereads;
  uint8_t kick;
} ddst_stage;
static const ddst_stage ddst_stages[] = {
  {"one 8 KB transfer, as gus-ddma-tone-test", 1, 8192, 0, 50, 10, 1, 0x01},
  {"5 x 8 KB, 1 s apart", 5, 8192, 1000, 50, 10, 1, 0x01},
  {"10 x 512 bytes (Doom's size), 1 s apart", 10, 512, 1000, 50, 10, 1, 0x01},
  {"20 x 512 bytes, 100 ms apart", 20, 512, 100, 50, 10, 1, 0x01},
  {"50 x 512 bytes, 10 ms apart", 50, 512, 10, 50, 10, 1, 0x01},
  {"50 x 512 bytes, 10 ms apart, bridge-style polling (from 3 ms, every 1 ms)", 50, 512, 10, 3, 1, 1, 0x01},
  {"50 x 512, 10 ms apart, bridge polling, bridge kick 81 and no pre-kick reads", 50, 512, 10, 3, 1, 0, 0x81},
  {"200 x 512, 7 ms apart, exactly the bridge's cycle (the locked runs)", 200, 512, 7, 3, 1, 0, 0x81},
  {"quiet: 1 x 8 KB, all prep before the unmask, one kick write, then nothing on bus 3 until well after the end", 1, 8192, 1000, 0, 0, 0, 0x01},
  {"arm by hand: stage 9's prep, then ARM's 9 register writes one at a time from user mode; no unmask, no kick", 1, 8192, 1000, 0, 0, 0, 0x01},
  {"window probe bisect: `11 setup` (fresh boot, does the setup) or `11 prep` / `11 doom`: one read of 839F after each step, stop at the first slow one", 1, 8192, 0, 0, 0, 0, 0x01},
  {"config-read workaround test (fresh boot, does the setup): GUS I/O, then a throw-away config read, then probe 839F; then a gap sweep without it", 1, 8192, 0, 0, 0, 0, 0x01},
};
#define DDST_QUIET_STAGE 9u
#define DDST_HANDARM_STAGE 10u
#define DDST_NSTAGES (sizeof(ddst_stages) / sizeof(ddst_stages[0]))

static HANDLE ddst_log = INVALID_HANDLE_VALUE;
static LARGE_INTEGER ddst_t0, ddst_qpf;
static int ddst_flush = 1;
/* port-cfg-probe gap=/wgap=: lines are only buffered (no console write, no
   file write, no flush) between the card access and the config check, so
   the gaps are exactly what was asked.  ddst_release() writes them. */
static int ddst_hold;
static int ddst_console = 1;   /* 0: the log only (fdc-image per-sector steps) */
static char *ddst_hb;
static size_t ddst_hn, ddst_hcap;
static void ddst_release(void) {
  DWORD w;
  ddst_hold = 0;
  if (!ddst_hn) return;
  fwrite(ddst_hb, 1, ddst_hn, stdout);
  if (ddst_log != INVALID_HANDLE_VALUE) { WriteFile(ddst_log, ddst_hb, (DWORD)ddst_hn, &w, NULL); FlushFileBuffers(ddst_log); }
  ddst_hn = 0;
}
static void ddst_say(const char *fmt, ...) {
  char line[512];
  int n;
  LARGE_INTEGER t;
  va_list ap;
  DWORD w;
  QueryPerformanceCounter(&t);
  n = snprintf(line, sizeof(line), "%10.3f ms  ",
               (double)(t.QuadPart - ddst_t0.QuadPart) * 1000.0 / (double)ddst_qpf.QuadPart);
  va_start(ap, fmt);
  n += vsnprintf(line + n, sizeof(line) - (size_t)n - 2, fmt, ap);
  va_end(ap);
  if (n > (int)sizeof(line) - 2) n = (int)sizeof(line) - 2;
  line[n++] = '\r'; line[n++] = '\n';
  if (ddst_hold) {
    if (ddst_hn + (size_t)n > ddst_hcap) {
      size_t nc = ddst_hcap ? ddst_hcap * 2 : 65536;
      char *nb = (char *)realloc(ddst_hb, nc);
      if (!nb) { ddst_release(); }
      else { ddst_hb = nb; ddst_hcap = nc; }
    }
    if (ddst_hold && ddst_hn + (size_t)n <= ddst_hcap) { memcpy(ddst_hb + ddst_hn, line, (size_t)n); ddst_hn += (size_t)n; return; }
  }
  /* 2026-12-20: a stop (slow/refused access) is always shown, also in the log-only steps */
  if (ddst_console || sbst_dead || fdc_dead) fwrite(line, 1, (size_t)n, stdout);
  if (ddst_log != INVALID_HANDLE_VALUE) {
    WriteFile(ddst_log, line, (DWORD)n, &w, NULL);
    if (ddst_flush) FlushFileBuffers(ddst_log);
  }
}
/* Which driver build is loaded (IOCTL_IT8888_GET_FEATURES, 2026-12-12).
   Returns the bits, or 0 for an older driver that lacks the IOCTL. */
static uint32_t ddst_features(HANDLE h) {
  ULONG f = 0;
  DWORD r = 0;
  if (!DeviceIoControl(h, IOCTL_IT8888_GET_FEATURES, NULL, 0, &f, sizeof(f), &r, NULL) || r < sizeof(f)) {
    ddst_say("driver features: none reported (older driver): NO config read before DDMA-window bursts");
    return 0;
  }
  ddst_say("driver features %08lX: config read before config access %s; before every DDMA-window burst %s; finish mask write %s",
           f, (f & IT8888_FEATURE_CFG_SETTLE) ? "ON" : "off", (f & IT8888_FEATURE_DDMA_CFG_SETTLE) ? "ON" : "off",
           (f & IT8888_FEATURE_DDMA_MASK_FIX) ? "01h (fixed)" : "04h (old)");
  return (uint32_t)f;
}
/* Driver (re)installed after this boot started?  PnP never re-runs `init`,
   and the setup cannot be repeated in the same boot.  0 = no, 1 = yes,
   -1 = cannot tell.  Read-only (PnP properties). */
#include <cfgmgr32.h>
#include <initguid.h>
#include <devpkey.h>
#pragma comment(lib, "cfgmgr32.lib")
#include <setupapi.h>
#include <newdev.h>
#pragma comment(lib, "setupapi.lib")
#pragma comment(lib, "newdev.lib")
#include <winevt.h>
#pragma comment(lib, "wevtapi.lib")
/* The IT8888's devnode (present PCI\VEN_1283&DEV_8888).  The list is sized
   first: a 2-socket server lists 300+ PCI functions, more than a fixed 16K
   WCHAR buffer holds (DL380 Gen10, 2026-12-18: CR_BUFFER_SMALL, "not in Plug
   and Play"). */
/* 1 = this devnode is the selected card (its bus, device and function), or
   there is nothing to compare: one card, or a driver that cannot tell. */
static int it_is_card(DEVINST di) {
  DEVPROPTYPE t;
  ULONG sz = sizeof(ULONG), bn = 0, addr = 0;
  if (!the_card.alias || (the_card.bus == 0 && the_card.dev == 0)) return 1;
  if (CM_Get_DevNode_PropertyW(di, &DEVPKEY_Device_BusNumber, &t, (PBYTE)&bn, &sz, 0) != CR_SUCCESS || t != DEVPROP_TYPE_UINT32) return 0;
  sz = sizeof(ULONG);
  if (CM_Get_DevNode_PropertyW(di, &DEVPKEY_Device_Address, &t, (PBYTE)&addr, &sz, 0) != CR_SUCCESS || t != DEVPROP_TYPE_UINT32) return 0;
  return bn == the_card.bus && (addr >> 16) == the_card.dev && (addr & 0xFFFF) == the_card.fn;
}
static int it_devinst(DEVINST *out) {
  ULONG len = 0;
  WCHAR *ids, *p;
  int ok = 0;
  const ULONG fl = CM_GETIDLIST_FILTER_ENUMERATOR | CM_GETIDLIST_FILTER_PRESENT;
  if (CM_Get_Device_ID_List_SizeW(&len, L"PCI", fl) != CR_SUCCESS || len == 0) return 0;
  len += 4096;   /* devices can appear between the two calls */
  ids = (WCHAR *)calloc(len, sizeof(WCHAR));
  if (!ids) return 0;
  if (CM_Get_Device_ID_ListW(L"PCI", ids, len, fl) == CR_SUCCESS) {
    for (p = ids; *p && !ok; p += wcslen(p) + 1)
      if (wcsstr(p, L"VEN_1283&DEV_8888") && CM_Locate_DevNodeW(out, p, CM_LOCATE_DEVNODE_NORMAL) == CR_SUCCESS && it_is_card(*out))
        ok = 1;
  }
  free(ids);
  return ok;
}
/* The latest power-on (2026-12-12): the newest Kernel-Boot event 27 in the
   System log, written at every power-on including a Windows Fast Startup
   resume.  GetTickCount64 and LastBootUpTime both keep counting from the last
   FULL boot across a Fast Startup resume, though the card and the IT8888 were
   powered off.  *type: BootType (0 full boot, 1 Fast Startup boot, 2 hibernate
   resume).  Returns 0 if found.  Read-only (event log). */
static int ddst_poweron(FILETIME *when, unsigned *type) {
  EVT_HANDLE q, ev = NULL, ctx;
  DWORD n = 0, used = 0, props = 0;
  BYTE buf[4096];
  int rc = -1;
  q = EvtQuery(NULL, L"System", L"*[System[Provider[@Name='Microsoft-Windows-Kernel-Boot'] and (EventID=27)]]",
               EvtQueryChannelPath | EvtQueryReverseDirection);
  if (!q) return -1;
  if (EvtNext(q, 1, &ev, INFINITE, 0, &n) && n == 1) {
    ctx = EvtCreateRenderContext(0, NULL, EvtRenderContextSystem);
    if (ctx && EvtRender(ctx, ev, EvtRenderEventValues, sizeof(buf), buf, &used, &props)) {
      PEVT_VARIANT v = (PEVT_VARIANT)buf;
      ULARGE_INTEGER t; t.QuadPart = v[EvtSystemTimeCreated].FileTimeVal;
      when->dwLowDateTime = t.LowPart; when->dwHighDateTime = t.HighPart;
      rc = 0;
    }
    if (ctx) EvtClose(ctx);
    if (rc == 0) {
      LPCWSTR path[1] = {L"Event/EventData/Data[@Name='BootType']"};
      ctx = EvtCreateRenderContext(1, path, EvtRenderContextValues);
      *type = 0;
      if (ctx && EvtRender(ctx, ev, EvtRenderEventValues, sizeof(buf), buf, &used, &props) && props >= 1) {
        PEVT_VARIANT v = (PEVT_VARIANT)buf;
        if (v[0].Type == EvtVarTypeUInt32) *type = v[0].UInt32Val;
        else if (v[0].Type == EvtVarTypeUInt16) *type = v[0].UInt16Val;
        else if (v[0].Type == EvtVarTypeByte) *type = v[0].ByteVal;
      }
      if (ctx) EvtClose(ctx);
    }
    EvtClose(ev);
  }
  EvtClose(q);
  return rc;
}
/* 0 = the card can be used, 1 = not before a full power-off (msg says why),
   -1 = cannot tell.  A start from hibernation or Fast Startup is fine once the
   driver saw the power go and `recover` worked after it (GET_STATE), the same
   rule as Test-IsaResume in tests/card_pick.ps1. */
static int ddst_reinstalled(HANDLE h, char *msg, size_t msglen) {
  DEVINST di = 0;
  FILETIME inst, boot;
  DEVPROPTYPE t;
  ULONG sz;
  ULONGLONG up = GetTickCount64();
  ULARGE_INTEGER now;
  const char *resumed = "";
  if (!it_devinst(&di)) { snprintf(msg, msglen, "IT8888 device not found in PnP"); return -1; }
  sz = sizeof(inst);
  if (CM_Get_DevNode_PropertyW(di, &DEVPKEY_Device_InstallDate, &t, (PBYTE)&inst, &sz, 0) != CR_SUCCESS || t != DEVPROP_TYPE_FILETIME)
    { snprintf(msg, msglen, "no driver install date"); return -1; }
  GetSystemTimeAsFileTime((FILETIME *)&now);
  now.QuadPart -= up * 10000ull;
  boot.dwLowDateTime = now.LowPart; boot.dwHighDateTime = now.HighPart;
  {
    FILETIME pw;
    unsigned bt = 0;
    const char *tb = isa8888_getenv("ISA8888_TEST_BOOTTYPE");   /* dry runs only */
    if (ddst_poweron(&pw, &bt) == 0 && CompareFileTime(&pw, &boot) > 0) boot = pw;
    if (tb) bt = (unsigned)atoi(tb);
    if (bt != 0) {
      IT8888_STATE st;
      int known = drv_state(h, &st) == 0 && (st.Features & IT8888_FEATURE_POWER_WATCH) && st.PowerLostCount > 0;
      if (known && (st.Flags & IT8888_STATE_POWER_LOST)) {
        snprintf(msg, msglen, "Windows came back from hibernation or a Fast Startup and the card setup went with the power: "
                 "run testbed\\recover.ps1 first");
        return 1;
      }
      if (!known || st.RecoverCount == 0) {
        snprintf(msg, msglen, "this start was a Windows Fast Startup or a return from hibernation (boot type %u) and the driver "
                 "did not see the power go: shutdown /s /t 0, power off at the wall, boot, set up again", bt);
        return 1;
      }
      resumed = "; back from hibernation or Fast Startup, card reset since then";
    }
  }
  {
    SYSTEMTIME a, b2, la, lb;
    FileTimeToSystemTime(&inst, &a); FileTimeToSystemTime(&boot, &b2);
    SystemTimeToTzSpecificLocalTime(NULL, &a, &la); SystemTimeToTzSpecificLocalTime(NULL, &b2, &lb);
    snprintf(msg, msglen, "driver installed %04u-%02u-%02u %02u:%02u:%02u, this boot started %04u-%02u-%02u %02u:%02u:%02u%s",
             la.wYear, la.wMonth, la.wDay, la.wHour, la.wMinute, la.wSecond,
             lb.wYear, lb.wMonth, lb.wDay, lb.wHour, lb.wMinute, lb.wSecond, resumed);
  }
  return CompareFileTime(&inst, &boot) > 0 ? 1 : 0;
}

static uint8_t ddst_byte(unsigned cyc, uint32_t i) { return (uint8_t)(i * 7u + cyc * 13u + 1u); }
static uint8_t ddst_expect(uint8_t v, uint8_t kick, uint32_t i) {
  if ((kick & 0x80) && (!(kick & 0x40) || (i & 1))) v ^= 0x80;
  return v;
}

/* =====================================================================
 * ddma-step-test 11: window probe bisect (added 2026-12-12).
 * Stage 10 showed every access to the DDMA window (839x) taking ~50 ms and
 * returning FF, then a jam after 8 of them; in working flows the window
 * answers in microseconds.  This finds the step that turns it from alive to
 * dead.  A probe is ONE read of 839F (channel 1 +Fh, the 8237 single-channel
 * mask register: no side effect per IT8888G p.39), timed with QPC.  Alive is
 * < 1 ms.  At the first probe that is not alive the tool stops: no further
 * access of any kind to the DDMA window, a note of the step before it, one
 * throw-away config read and reads of 04h/54h (config is known to be safe),
 * then exit.  Never more than one slow probe per run.
 *   11 setup   fresh boot, before any setup: does the once-per-boot setup
 *              itself (init, bridge-iowin 0 28 3, bridge-iowin 3 0 0, cfg5C,
 *              cfg60, in 8246, aspm off), probing after each step from init.
 *   11 prep    (default) after setup: probe, then each step-test prep step
 *              and a few bridge-like steps, a probe after each.
 *   11 doom    the same as prep; run it right after a dev_gus_doom session.
 * ===================================================================== */
static int cmd_aspm(HANDLE h, int ac, char **av);
static const char *b11_last = "nothing yet in this run";
static int b11_stopped = 0;
static void b11_stop(HANDLE h, const char *after);
static int b11_probe(HANDLE h, const char *after) {
  LARGE_INTEGER t0, t1;
  IT8888_PORT_ACCESS a;
  DWORD r = 0;
  BOOL ok;
  int prio;
  double us;
  b11_last = after;
  ddst_say("probe after: %s -> read 839F", after);
  memset(&a, 0, sizeof(a)); a.Port = 0x839F; a.Width = 1;
  prio = GetThreadPriority(GetCurrentThread());
  SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
  QueryPerformanceCounter(&t0);
  ok = DeviceIoControl(h, IOCTL_IT8888_PORT_READ, &a, sizeof(a), &a, sizeof(a), &r, NULL);
  QueryPerformanceCounter(&t1);
  SetThreadPriority(GetCurrentThread(), prio);
  us = (double)(t1.QuadPart - t0.QuadPart) * 1e6 / (double)ddst_qpf.QuadPart;
  if (ok && us < 1000.0) {
    ddst_say("  839F=%02X in %.1f us: alive", (unsigned)(a.Value & 0xFF), us);
    return 0;
  }
  if (!ok) ddst_say("  PORT_READ 839F failed (error %lu) after %.1f us", GetLastError(), us);
  else ddst_say("  839F=%02X in %.1f us: %s", (unsigned)(a.Value & 0xFF), us,
                us >= 5000.0 ? "DEAD (timed out)" : "SLOW (1-5 ms; stopping to be safe)");
  b11_stop(h, after);
  return 1;
}
static void b11_stop(HANDLE h, const char *after) {
  DWORD r = 0;
  b11_stopped = 1;
  ddst_say("STOP: the window stopped answering after: %s. No further DDMA-window access in this run.", after);
  {
    IT8888_CFG_ACCESS c;
    unsigned off[3] = {0x00, 0x04, 0x54}, i;
    for (i = 0; i < 3; ++i) {
      memset(&c, 0, sizeof(c)); c.Offset = (uint16_t)off[i]; c.Width = 4; c.Reserved = IT8888_CFG_FLAG_RAW;
      DeviceIoControl(h, IOCTL_IT8888_CFG_READ, &c, sizeof(c), &c, sizeof(c), &r, NULL);
      ddst_say("  config %02Xh = %08X%s", off[i], (unsigned)c.Value,
               i == 0 ? " (throw-away: the first config after I/O reads all-ones)" :
               i == 2 ? " (bit 6 retry overflow, bit 14 discard overflow)" : "");
    }
  }
  ddst_say("Reboot before any DDMA. Do not run anything that touches the DDMA window on this boot.");
}
#define B11_STEP(desc, ...) do { ddst_say("step: %s", desc); { __VA_ARGS__; } if (b11_probe(h, desc)) goto b11_out; } while (0)

static int ddst_bisect(HANDLE h, int ac, char **av) {
  const char *mode = (ac > 3 && !strchr(av[3], '=')) ? av[3] : "prep";
  int setup = !_stricmp(mode, "setup"), doom = !_stricmp(mode, "doom"), force = 0, i, rc = 0;
  uint16_t base = 0x8240;
  char logpath[MAX_PATH] = "", m[256];
  DWORD r;
  if (!setup && !doom && _stricmp(mode, "prep")) { fprintf(stderr, "ddma-step-test 11 setup|prep|doom [force=1] [log=path]\n"); return 2; }
  for (i = 3; i < ac; ++i) {
    if (!strncmp(av[i], "force=", 6)) force = (int)u32(av[i] + 6);
    else if (!strncmp(av[i], "log=", 4)) snprintf(logpath, sizeof(logpath), "%s", av[i] + 4);
    else if (strchr(av[i], '=')) { fprintf(stderr, "unknown option %s\n", av[i]); return 2; }
  }
  if (!logpath[0]) {
    SYSTEMTIME st; GetLocalTime(&st);
    snprintf(logpath, sizeof(logpath), "ddma-step-11-%s-%04u%02u%02u-%02u%02u%02u.log", mode, st.wYear,
             st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
  }
  ddst_log = CreateFileA(logpath, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS,
                         FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH, NULL);
  if (ddst_log == INVALID_HANDLE_VALUE) { fprintf(stderr, "cannot create %s\n", logpath); return 1; }
  QueryPerformanceFrequency(&ddst_qpf);
  QueryPerformanceCounter(&ddst_t0);
  ddst_say("ddma-step-test 11 %s: window probe bisect (one read of 839F after each step; stop at the first one that is not < 1 ms)", mode);
  if (doom) ddst_say("doom: run right after a dev_gus_doom session; the first probe says whether the session or the bridge exit left the window dead");
  ddst_say("log: %s (flushed before every step)", logpath);
  {
    int re = ddst_reinstalled(h, m, sizeof(m));
    ddst_say("preflight: %s", m);
    (void)ddst_features(h);
    if (re != 0 && !force) {
      ddst_say("refusing: %s (force=1 to run anyway)", re == 1 ? "the driver was reinstalled after this power-on, or the card was not reset after a hibernation or Fast Startup (see above)" : "cannot tell when the driver was installed");
      rc = 1; goto b11_out;
    }
  }
  if (setup) {
    IT8888_CFG_ACCESS c40 = {0x40, 4, 0, 0};
    char *a_rp[] = {"", "bridge-iowin", "0", "28", "3", "0x8000", "0x8fff"};
    char *a_it[] = {"", "bridge-iowin", "3", "0", "0", "0x8000", "0x8fff"};
    char *a_5c[] = {"", "cfgwrite", "0x5C", "4", "0xe3008340"};
    char *a_60[] = {"", "cfgwrite", "0x60", "4", "0xe4008240"};
    char *a_as[] = {"", "aspm", "off"};
    uint8_t st8 = 0xFF;
    /* A second init in one boot froze the PC: refuse if init already ran. */
    cfg_settle(h);
    if (!ioctl(h, IOCTL_IT8888_CFG_READ, &c40, sizeof(c40), &c40, sizeof(c40), &r)) { ddst_say("cannot read cfg40"); rc = 1; goto b11_out; }
    ddst_say("preflight: cfg40=%08X (00000000 = setup not run yet this boot)", (unsigned)c40.Value);
    if ((uint32_t)c40.Value == 0x83918381u) {
      ddst_say("refusing: cfg40 already holds init's value, so the setup ran this boot (a second init froze the PC). Use `11 prep`.");
      rc = 1; goto b11_out;
    }
    if ((uint32_t)c40.Value != 0) { ddst_say("refusing: cfg40 is neither 0 nor init's value"); rc = 1; goto b11_out; }
    ddst_say("note: before init the DDMA channels are disabled, so the first probe comes after init. Each probe is an I/O cycle,");
    ddst_say("      so each later bus-3 config step starts with a throw-away config read (the lost-first-config rule).");
    B11_STEP("init (the setup script's first step)", if (cmd_init(h)) { ddst_say("init failed"); rc = 1; goto b11_out; });
    B11_STEP("bridge-iowin 0 28 3 0x8000 0x8fff (root port)", cfg_settle(h); if (cmd_bridge_iowin(h, 7, a_rp)) { rc = 1; goto b11_out; });
    B11_STEP("bridge-iowin 3 0 0 0x8000 0x8fff (IT8888 cfg04 and reserved offsets)", cfg_settle(h); if (cmd_bridge_iowin(h, 7, a_it)) { rc = 1; goto b11_out; });
    B11_STEP("cfgwrite 0x5C 4 0xe3008340", if (cmd_cfgwrite(h, 5, a_5c)) { rc = 1; goto b11_out; });
    B11_STEP("cfgwrite 0x60 4 0xe4008240", if (cmd_cfgwrite(h, 5, a_60)) { rc = 1; goto b11_out; });
    B11_STEP("in 0x8246 1 (first I/O to the GUS)", if (port_in8(h, 0x8246, &st8)) { rc = 1; goto b11_out; } ddst_say("  8246=%02X%s", st8, st8 == 0xFF ? ": card not answering" : ""); if (st8 == 0xFF) { rc = 1; goto b11_out; });
    B11_STEP("aspm off (root port Link Control)", cmd_aspm(h, 3, a_as));
    /* Same boot marker dev_gus_doom.ps1 writes, so it does not repeat the setup. */
    {
      STARTUPINFOA si; PROCESS_INFORMATION pi;
      char cmd[] = "powershell -NoProfile -NonInteractive -Command \"(Get-CimInstance Win32_OperatingSystem).LastBootUpTime.ToString('o') | Set-Content (Join-Path $env:TEMP 'isa8888-setup-boot.txt')\"";
      memset(&si, 0, sizeof(si)); si.cb = sizeof(si);
      if (CreateProcessA(NULL, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) {
        WaitForSingleObject(pi.hProcess, 30000); CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
        ddst_say("setup done, every probe alive; wrote the boot marker %%TEMP%%\\isa8888-setup-boot.txt (dev_gus_doom.ps1 will skip its setup)");
      } else ddst_say("setup done, every probe alive; could NOT write the boot marker: dev_gus_doom.ps1 would run init again, so do not start it this boot");
    }
    goto b11_out;
  }
  /* prep / doom */
  {
    IT8888_INFO inf;
    IT8888_CFG_ACCESS c5c = {0x5C, 4, 0, 0}, c60 = {0x60, 4, 0, 0};
    IT8888_DMA_INFO di;
    IT8888_IRQ_STATUS is;
    IT8888_DMA_WRITE *wr = NULL;
    uint8_t v = 0;
    uint32_t k;
    int have_buf;
    struct { IT8888_PORT_BATCH_HEADER h; IT8888_PORT_BATCH_OP op[100]; } bt;
    memset(&di, 0, sizeof(di));
    have_buf = ioctl(h, IOCTL_IT8888_DMA_INFO, NULL, 0, &di, sizeof(di), &r) && di.Size >= 8192 &&
               di.LogicalAddress && di.LogicalAddress + di.Size <= 0x01000000ull;
    if (b11_probe(h, "nothing yet in this run (state left by earlier work this boot)")) goto b11_out;
    B11_STEP("preflight GET_INFO (with the throw-away config read first)",
             cfg_settle(h); memset(&inf, 0, sizeof(inf)); ioctl(h, IOCTL_IT8888_GET_INFO, NULL, 0, &inf, sizeof(inf), &r);
             ddst_say("  cmd/status=%08X cfg40=%08X cfg50=%08X cfg54=%08X ch1 base=%04X", inf.PciCommandStatus, inf.Cfg40, inf.Cfg50, inf.Cfg54, inf.DdmaBase[1]));
    B11_STEP("preflight config reads 5Ch/60h",
             cfg_settle(h); ioctl(h, IOCTL_IT8888_CFG_READ, &c5c, sizeof(c5c), &c5c, sizeof(c5c), &r);
             ioctl(h, IOCTL_IT8888_CFG_READ, &c60, sizeof(c60), &c60, sizeof(c60), &r);
             ddst_say("  5C=%08X 60=%08X", (unsigned)c5c.Value, (unsigned)c60.Value));
    B11_STEP("GF1 4Ch = 01 (out of reset, DAC and IRQs off)", if (isa8888_gf1_write8(gb(h), base, 0x4C, 0x01)) { rc = 1; goto b11_out; });
    B11_STEP("GF1 41h = 00", if (isa8888_gf1_write8(gb(h), base, 0x41, 0x00)) { rc = 1; goto b11_out; });
    B11_STEP("GF1 read 41h", if (isa8888_gf1_read8(gb(h), base, 0x41, &v)) { rc = 1; goto b11_out; } ddst_say("  41h=%02X", v));
    if (have_buf) {
      wr = (IT8888_DMA_WRITE *)calloc(1, sizeof(*wr));
      if (!wr) { rc = 1; goto b11_out; }
      for (k = 0; k < 8192; ++k) wr->Data[k] = ddst_byte(1, k);
      wr->Offset = 0; wr->Count = 8192;
      B11_STEP("DMA_WRITE 8192 bytes (host memory only)", ioctl(h, IOCTL_IT8888_DMA_WRITE, wr, sizeof(*wr), NULL, 0, &r));
      free(wr); wr = NULL;
    } else ddst_say("step: DMA_WRITE skipped (no DMA buffer: dma-alloc-low 65536 not run; it touches no hardware anyway)");
    B11_STEP("PIO: zero DRAM 00100..+15 and 020F0..+15 (32 DRAM writes)",
             for (k = 0; k < 16; ++k) if (isa8888_gf1_poke(gb(h), base, 0x100 + k, 0) || isa8888_gf1_poke(gb(h), base, 0x100 + 8192 - 16 + k, 0)) { rc = 1; goto b11_out; });
    B11_STEP("GF1 42h = 0010", if (isa8888_gf1_write16(gb(h), base, 0x42, 0x0010)) { rc = 1; goto b11_out; });
    B11_STEP("GF1 read 41h", if (isa8888_gf1_read8(gb(h), base, 0x41, &v)) { rc = 1; goto b11_out; } ddst_say("  41h=%02X", v));
    B11_STEP("select GF1 reg 41h (8343 = 41)", if (port_out8(h, 0x8343, 0x41)) { rc = 1; goto b11_out; });
    B11_STEP("IRQ_STATUS (driver counters only)", memset(&is, 0, sizeof(is)); ioctl(h, IOCTL_IT8888_IRQ_STATUS, NULL, 0, &is, sizeof(is), &r); ddst_say("  driver IRQ count %u", is.IrqCount));
    B11_STEP("5 ms with nothing", Sleep(5));
    memset(&bt, 0, sizeof(bt));
    bt.h.Version = IT8888_BATCH_VERSION; bt.h.Count = 100;
    for (k = 0; k < 100; ++k) { bt.op[k].Port = 0x8343; bt.op[k].Width = 1; bt.op[k].Flags = IT8888_BATCH_OP_WRITE; bt.op[k].Value = 0x43; }
    B11_STEP("PORT_BATCH of 100 writes 8343 = 43",
             if (!DeviceIoControl(h, IOCTL_IT8888_PORT_BATCH, &bt, sizeof(bt), NULL, 0, &r, NULL)) {
               ddst_say("  batch refused (%lu); 100 single writes instead", GetLastError());
               for (k = 0; k < 100; ++k) if (port_out8(h, 0x8343, 0x43)) { rc = 1; goto b11_out; } });
    B11_STEP("one 32-bit upload write (44h = 0F, then 8344 dword = 0000FFFF: DRAM FFFFF = 00), as io-timing",
             { IT8888_PORT_ACCESS a = {0x8344, 4, 0, 0x0000FFFFu};
               if (isa8888_gf1_write8(gb(h), base, 0x44, 0x0F) || port_out8(h, 0x8343, 0x43) ||
                   !ioctl(h, IOCTL_IT8888_PORT_WRITE, &a, sizeof(a), NULL, 0, &r)) { rc = 1; goto b11_out; } });
    B11_STEP("bridge exit sequence (32 voices: 8342=v, 00h=03, 0Dh=03; then 4Ch = 00; 1 ms)",
             { unsigned vv;
               for (vv = 0; vv < 32; ++vv)
                 if (port_out8(h, 0x8342, (uint8_t)vv) || port_out8(h, 0x8343, 0x00) || port_out8(h, 0x8345, 0x03) ||
                     port_out8(h, 0x8343, 0x0D) || port_out8(h, 0x8345, 0x03)) { rc = 1; goto b11_out; }
               if (port_out8(h, 0x8343, 0x4C) || port_out8(h, 0x8345, 0x00)) { rc = 1; goto b11_out; }
               Sleep(1); });
    B11_STEP("GF1 4Ch = 01 again", if (isa8888_gf1_write8(gb(h), base, 0x4C, 0x01)) { rc = 1; goto b11_out; });
    ddst_say("end: every probe alive (window answered after every step)");
  }
b11_out:
  if (b11_stopped) rc = 3;
  ddst_say("exit %d (%s)", rc, rc == 3 ? "stopped at a slow probe" : rc ? "stopped (see above)" : "all probes alive");
  CloseHandle(ddst_log); ddst_log = INVALID_HANDLE_VALUE;
  return rc;
}
#undef B11_STEP

/* =====================================================================
 * ddma-step-test 12 (added 2026-12-12): does a throw-away bus-3 config read
 * between an ISA I/O cycle and a DDMA-window access keep the window alive?
 * Stage 11 setup: the window (839F) answered in 8-23 us after every config
 * step, then one GUS port read (in 8246) and the next probe timed out (42 ms,
 * FF) and config died too.  Fresh boot only; does the setup itself like
 * `11 setup` (aspm off first, then init .. cfgwrite 60, probing after each),
 * then:
 *   Part A: stimulus, wait, throw-away config read, probe.  A1-A10, three
 *           rounds if all alive.
 *   Part B: gap sweep with NO config read: [read 8246, delay d, read 839F] in
 *           one PORT_BATCH (d = 0..500 us), then 1 ms and 5 ms outside a
 *           batch.  Each trial starts from a clean state (config read + probe).
 *   A11 last: config read of the IT8893 (2:0.0) instead of bus 3.
 * Same rule as stage 11: stop at the first slow window access, touch the
 * window no more, log config 00h/04h/54h, exit 3.
 * ===================================================================== */
static int f3_raw(HANDLE h, uint8_t b, uint8_t d, uint8_t f, uint8_t off, int wr, uint32_t *v);
static void s12_busy_us(double us) {
  LARGE_INTEGER a, b;
  QueryPerformanceCounter(&a);
  do { QueryPerformanceCounter(&b); } while ((double)(b.QuadPart - a.QuadPart) * 1e6 / (double)ddst_qpf.QuadPart < us);
}
/* kind 0: 3:0.0 00h; 1: two of those; 2: 3:15.0 00h (empty slot); 3: 2:0.0 00h (IT8893) */
static void s12_cfg(HANDLE h, int kind) {
  uint32_t v = 0;
  IT8888_CFG_ACCESS c;
  DWORD r = 0;
  int n = kind == 1 ? 2 : 1, i;
  for (i = 0; i < n; ++i) {
    if (kind <= 1) {
      memset(&c, 0, sizeof(c)); c.Offset = 0; c.Width = 4; c.Reserved = IT8888_CFG_FLAG_RAW;
      DeviceIoControl(h, IOCTL_IT8888_CFG_READ, &c, sizeof(c), &c, sizeof(c), &r, NULL);
      v = (uint32_t)c.Value;
    } else if (kind == 2) f3_raw(h, 3, 15, 0, 0, 0, &v);
    else f3_raw(h, 2, 0, 0, 0, 0, &v);
    ddst_say("  config read %s 00h = %08X", kind <= 1 ? "3:0.0" : kind == 2 ? "3:15.0" : "2:0.0 (IT8893)", (unsigned)v);
  }
}
static int s12_w8343(HANDLE h) { return port_out8(h, 0x8343, 0x00); }
static int s12_gus_read41(HANDLE h) { uint8_t v; return isa8888_gf1_read8(gb(h), 0x8240, 0x41, &v); }
static int s12_w16_8344(HANDLE h) {
  IT8888_PORT_ACCESS a = {0x8344, 2, 0, 0xFFFF}; DWORD r;
  if (port_out8(h, 0x8343, 0x43)) return 1;
  return ioctl(h, IOCTL_IT8888_PORT_WRITE, &a, sizeof(a), NULL, 0, &r) ? 0 : 1;
}
static int s12_upl32(HANDLE h) {
  IT8888_PORT_ACCESS a = {0x8344, 4, 0, 0x0000FFFFu}; DWORD r;
  if (isa8888_gf1_write8(gb(h), 0x8240, 0x44, 0x0F) || port_out8(h, 0x8343, 0x43)) return 1;
  return ioctl(h, IOCTL_IT8888_PORT_WRITE, &a, sizeof(a), NULL, 0, &r) ? 0 : 1;
}
static int s12_batch100(HANDLE h) {
  struct { IT8888_PORT_BATCH_HEADER h; IT8888_PORT_BATCH_OP op[100]; } bt;
  DWORD r; unsigned k;
  memset(&bt, 0, sizeof(bt)); bt.h.Version = IT8888_BATCH_VERSION; bt.h.Count = 100;
  for (k = 0; k < 100; ++k) { bt.op[k].Port = 0x8343; bt.op[k].Width = 1; bt.op[k].Flags = IT8888_BATCH_OP_WRITE; bt.op[k].Value = 0x00; }
  if (DeviceIoControl(h, IOCTL_IT8888_PORT_BATCH, &bt, sizeof(bt), NULL, 0, &r, NULL)) return 0;
  ddst_say("  batch refused (%lu): 100 single writes instead", GetLastError());
  for (k = 0; k < 100; ++k) if (port_out8(h, 0x8343, 0x00)) return 1;
  return 0;
}
static int s12_in8246(HANDLE h) {
  uint8_t v = 0xFF;
  if (port_in8(h, 0x8246, &v)) return 1;
  if (v == 0xFF) { ddst_say("  8246=FF: the card is not answering"); return 1; }
  return 0;
}
/* One part-A trial.  Returns 0 alive, 1 stop. */
static int s12_trial(HANDLE h, const char *name, int (*stim)(HANDLE), unsigned wait_ms, int cfgkind) {
  char after[160];
  ddst_say("%s", name);
  if (stim(h)) { ddst_say("  stimulus failed: stopping"); return 1; }
  if (wait_ms) Sleep(wait_ms);
  s12_cfg(h, cfgkind);
  snprintf(after, sizeof(after), "%s", name);
  return b11_probe(h, after);
}
/* One part-B batch trial: read 8246, delay d us, read 839F, back to back. */
static int s12_gap_batch(HANDLE h, unsigned d) {
  struct { IT8888_PORT_BATCH_HEADER h; IT8888_PORT_BATCH_OP op[2]; } bt;
  ULONG out[2] = {0, 0};
  DWORD r = 0;
  LARGE_INTEGER t0, t1;
  int prio; BOOL ok; double us;
  char after[96];
  snprintf(after, sizeof(after), "B: read 8246, %u us, read 839F (one batch, no config read)", d);
  s12_cfg(h, 0);
  if (b11_probe(h, "B: clean state before the trial (config read + probe)")) return 1;
  ddst_say("%s", after);
  memset(&bt, 0, sizeof(bt)); bt.h.Version = IT8888_BATCH_VERSION; bt.h.Count = 2;
  bt.op[0].Port = 0x8246; bt.op[0].Width = 1; bt.op[0].DelayUs = (uint16_t)d;
  bt.op[1].Port = 0x839F; bt.op[1].Width = 1;
  prio = GetThreadPriority(GetCurrentThread());
  SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
  QueryPerformanceCounter(&t0);
  ok = DeviceIoControl(h, IOCTL_IT8888_PORT_BATCH, &bt, sizeof(bt), out, sizeof(out), &r, NULL);
  QueryPerformanceCounter(&t1);
  SetThreadPriority(GetCurrentThread(), prio);
  us = (double)(t1.QuadPart - t0.QuadPart) * 1e6 / (double)ddst_qpf.QuadPart;
  if (!ok) { ddst_say("  batch failed (%lu) after %.1f us: stopping (nothing known about the window)", GetLastError(), us); b11_stopped = 1; return 1; }
  if (us < (double)d + 1000.0) {
    ddst_say("  8246=%02X 839F=%02X, batch %.1f us (delay %u): alive", (unsigned)(out[0] & 0xFF), (unsigned)(out[1] & 0xFF), us, d);
    return 0;
  }
  ddst_say("  8246=%02X 839F=%02X, batch %.1f us (delay %u): %s", (unsigned)(out[0] & 0xFF), (unsigned)(out[1] & 0xFF), us, d,
           us >= (double)d + 5000.0 ? "DEAD (timed out)" : "SLOW (stopping to be safe)");
  b11_stop(h, after);
  return 1;
}
static int s12_gap_plain(HANDLE h, unsigned ms) {
  char after[96];
  snprintf(after, sizeof(after), "B: read 8246, %u ms busy wait, read 839F (no config read)", ms);
  s12_cfg(h, 0);
  if (b11_probe(h, "B: clean state before the trial (config read + probe)")) return 1;
  ddst_say("%s", after);
  if (s12_in8246(h)) return 1;
  s12_busy_us(ms * 1000.0);
  return b11_probe(h, after);
}

static int ddst_s12(HANDLE h, int ac, char **av) {
  int force = 0, i, rc = 0, round;
  char logpath[MAX_PATH] = "", m[256];
  DWORD r;
  for (i = 3; i < ac; ++i) {
    if (!strncmp(av[i], "force=", 6)) force = (int)u32(av[i] + 6);
    else if (!strncmp(av[i], "log=", 4)) snprintf(logpath, sizeof(logpath), "%s", av[i] + 4);
    else { fprintf(stderr, "ddma-step-test 12 [force=1] [log=path]   (fresh boot, before any setup)\n"); return 2; }
  }
  if (!logpath[0]) {
    SYSTEMTIME st; GetLocalTime(&st);
    snprintf(logpath, sizeof(logpath), "ddma-step-12-%04u%02u%02u-%02u%02u%02u.log", st.wYear,
             st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
  }
  ddst_log = CreateFileA(logpath, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS,
                         FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH, NULL);
  if (ddst_log == INVALID_HANDLE_VALUE) { fprintf(stderr, "cannot create %s\n", logpath); return 1; }
  QueryPerformanceFrequency(&ddst_qpf);
  QueryPerformanceCounter(&ddst_t0);
  b11_stopped = 0;
  ddst_say("ddma-step-test 12: does a config read between ISA I/O and a DDMA-window access keep the window alive? (fresh boot)");
  ddst_say("log: %s (flushed before every step)", logpath);
  {
    int re = ddst_reinstalled(h, m, sizeof(m));
    ddst_say("preflight: %s", m);
    (void)ddst_features(h);
    if (re != 0 && !force) {
      ddst_say("refusing: %s (force=1 to run anyway)", re == 1 ? "the driver was reinstalled after this power-on, or the card was not reset after a hibernation or Fast Startup (see above)" : "cannot tell when the driver was installed");
      rc = 1; goto s12_out;
    }
  }
  /* Setup, as `11 setup` (aspm off first: root-port config only, no I/O). */
  {
    IT8888_CFG_ACCESS c40 = {0x40, 4, 0, 0};
    char *a_rp[] = {"", "bridge-iowin", "0", "28", "3", "0x8000", "0x8fff"};
    char *a_it[] = {"", "bridge-iowin", "3", "0", "0", "0x8000", "0x8fff"};
    char *a_5c[] = {"", "cfgwrite", "0x5C", "4", "0xe3008340"};
    char *a_60[] = {"", "cfgwrite", "0x60", "4", "0xe4008240"};
    char *a_as[] = {"", "aspm", "off"};
    cfg_settle(h);
    if (!ioctl(h, IOCTL_IT8888_CFG_READ, &c40, sizeof(c40), &c40, sizeof(c40), &r)) { ddst_say("cannot read cfg40"); rc = 1; goto s12_out; }
    ddst_say("preflight: cfg40=%08X (00000000 = setup not run yet this boot)", (unsigned)c40.Value);
    if ((uint32_t)c40.Value != 0) {
      ddst_say("refusing: cfg40 is not 0, so the setup already ran this boot (a second init froze the PC). Reboot, then run this first.");
      rc = 1; goto s12_out;
    }
    ddst_say("step: aspm off (root port only; no probe)");
    cmd_aspm(h, 3, a_as);
#define S12_STEP(desc, ...) do { ddst_say("step: %s", desc); { __VA_ARGS__; } if (b11_probe(h, desc)) goto s12_out; } while (0)
    S12_STEP("init", if (cmd_init(h)) { ddst_say("init failed"); rc = 1; goto s12_out; });
    S12_STEP("bridge-iowin 0 28 3 0x8000 0x8fff", cfg_settle(h); if (cmd_bridge_iowin(h, 7, a_rp)) { rc = 1; goto s12_out; });
    S12_STEP("bridge-iowin 3 0 0 0x8000 0x8fff", cfg_settle(h); if (cmd_bridge_iowin(h, 7, a_it)) { rc = 1; goto s12_out; });
    S12_STEP("cfgwrite 0x5C 4 0xe3008340", if (cmd_cfgwrite(h, 5, a_5c)) { rc = 1; goto s12_out; });
    S12_STEP("cfgwrite 0x60 4 0xe4008240", if (cmd_cfgwrite(h, 5, a_60)) { rc = 1; goto s12_out; });
#undef S12_STEP
  }
  /* Part A */
  ddst_say("== part A: stimulus, wait, throw-away config read, probe");
  for (round = 1; round <= 3; ++round) {
    char nm[160];
#define S12_A(id, txt, fn, w, k) do { snprintf(nm, sizeof(nm), "A%s (round %d): %s", id, round, txt); if (s12_trial(h, nm, fn, w, k)) goto s12_out; } while (0)
    S12_A("1", "in 8246, 10 ms, config read 3:0.0", s12_in8246, 10, 0);
    S12_A("2", "in 8246, 0 ms, config read 3:0.0", s12_in8246, 0, 0);
    S12_A("3", "write 8343=00, 10 ms, config read 3:0.0", s12_w8343, 10, 0);
    S12_A("4", "read GF1 41h (8343=41, read 8345), 10 ms, config read 3:0.0", s12_gus_read41, 10, 0);
    S12_A("5", "16-bit write 8344=FFFF (reg 43), 10 ms, config read 3:0.0", s12_w16_8344, 10, 0);
    S12_A("6", "32-bit upload write (DRAM FFFFF = 00), 10 ms, config read 3:0.0", s12_upl32, 10, 0);
    S12_A("7", "PORT_BATCH of 100 writes 8343=00, 10 ms, config read 3:0.0", s12_batch100, 10, 0);
    S12_A("8", "in 8246, 1000 ms, config read 3:0.0", s12_in8246, 1000, 0);
    S12_A("9", "in 8246, 10 ms, TWO config reads 3:0.0", s12_in8246, 10, 1);
    S12_A("10", "in 8246, 10 ms, config read 3:15.0 (empty slot) instead", s12_in8246, 10, 2);
#undef S12_A
  }
  ddst_say("part A: all 30 probes alive");
  /* Part B */
  ddst_say("== part B: gap sweep with NO config read between the GUS read and the window read");
  {
    static const unsigned dl[6] = {0, 20, 50, 100, 200, 500};
    for (i = 0; i < 6; ++i) if (s12_gap_batch(h, dl[i])) goto s12_out;
    if (s12_gap_plain(h, 1)) goto s12_out;
    if (s12_gap_plain(h, 5)) goto s12_out;
  }
  ddst_say("part B: all gaps alive");
  /* A11 last */
  {
    char nm[] = "A11: in 8246, 10 ms, config read of the IT8893 2:0.0 (not bus 3) instead";
    s12_cfg(h, 0);
    if (b11_probe(h, "clean state before A11 (config read + probe)")) goto s12_out;
    if (s12_trial(h, nm, s12_in8246, 10, 3)) goto s12_out;
  }
  ddst_say("end: everything alive");
  {
    STARTUPINFOA si; PROCESS_INFORMATION pi;
    char cmd[] = "powershell -NoProfile -NonInteractive -Command \"(Get-CimInstance Win32_OperatingSystem).LastBootUpTime.ToString('o') | Set-Content (Join-Path $env:TEMP 'isa8888-setup-boot.txt')\"";
    memset(&si, 0, sizeof(si)); si.cb = sizeof(si);
    if (CreateProcessA(NULL, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) {
      WaitForSingleObject(pi.hProcess, 30000); CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
      ddst_say("wrote the boot marker %%TEMP%%\\isa8888-setup-boot.txt (dev_gus_doom.ps1 will skip its setup)");
    } else ddst_say("could NOT write the boot marker: do not start dev_gus_doom.ps1 this boot (it would run init again)");
  }
s12_out:
  if (b11_stopped) { rc = 3; ddst_say("No boot marker written. Reboot before anything touches the card or the DDMA window; do not start dev_gus_doom.ps1 on this boot."); }
  ddst_say("exit %d (%s)", rc, rc == 3 ? "stopped at a slow window access" : rc ? "stopped (see above)" : "everything alive");
  CloseHandle(ddst_log); ddst_log = INVALID_HANDLE_VALUE;
  return rc;
}

static int cmd_ddma_step_test(HANDLE h, int ac, char **av) {
  unsigned stage = 1, cyc, bad_total = 0, ch = 1, force = 0, split = 1, quiet = 0, wait_ms = 0;
  unsigned handarm = 0, ddreads = 1;
  uint16_t base = 0x8240;
  uint32_t dram = 0x000100;
  char logpath[MAX_PATH] = "";
  ddst_stage s;
  IT8888_DMA_INFO di;
  IT8888_DMA_WRITE *wr;
  DWORD r;
  int i, rc = 0;

  if (ac > 2 && (strcmp(av[2], "list") == 0 || strcmp(av[2], "help") == 0)) {
    puts("ddma-step-test [stage] [count=N] [bytes=N] [gap=ms] [first=ms] [poll=ms] [prereads=0|1]\n"
         "               [kick=0xNN] [dram=0xNNNNN] [ch=1|3] [base=0x8240] [log=path] [split=1|0] [force=0|1]\n"
         "               [wait=ms]   (stage 9, quiet: the time nothing touches the card after the kick)\n"
         "               [reads=1|0] (stage 10: read the DDMA mask and status registers before the writes)\n"
         "Preflight (read-only) refuses if the driver was reinstalled this boot or the IT8888\n"
         "config differs from init + card setup. split=1 arms masked and unmasks in START.\n"
         "Needs this boot's card setup and `dma-alloc-low 65536`. Run with DOSBox-X closed.\n"
         "One stage per run; after a freeze, reboot and read the log's last line.");
    for (i = 0; i < (int)DDST_NSTAGES; ++i)
      printf("  stage %d: %s\n", i + 1, ddst_stages[i].what);
    return 0;
  }
  if (ac > 2 && !strchr(av[2], '=')) stage = (unsigned)u32(av[2]);
  if (stage < 1 || stage > DDST_NSTAGES) { fprintf(stderr, "stage must be 1..%u (ddma-step-test list)\n", (unsigned)DDST_NSTAGES); return 2; }
  if (stage == 11) return ddst_bisect(h, ac, av);
  if (stage == 12) return ddst_s12(h, ac, av);
  s = ddst_stages[stage - 1];
  for (i = 2; i < ac; ++i) {
    const char *a = av[i], *v = strchr(a, '=');
    if (!v) continue;
    v++;
    if (!strncmp(a, "count=", 6)) s.count = (unsigned)u32(v);
    else if (!strncmp(a, "bytes=", 6)) s.bytes = (unsigned)u32(v);
    else if (!strncmp(a, "gap=", 4)) s.gap_ms = (unsigned)u32(v);
    else if (!strncmp(a, "first=", 6)) s.first_ms = (unsigned)u32(v);
    else if (!strncmp(a, "poll=", 5)) s.poll_ms = (unsigned)u32(v);
    else if (!strncmp(a, "prereads=", 9)) s.prereads = (unsigned)u32(v);
    else if (!strncmp(a, "kick=", 5)) s.kick = (uint8_t)u32(v);
    else if (!strncmp(a, "dram=", 5)) dram = u32(v);
    else if (!strncmp(a, "ch=", 3)) ch = (unsigned)u32(v);
    else if (!strncmp(a, "base=", 5)) base = (uint16_t)u32(v);
    else if (!strncmp(a, "force=", 6)) force = (unsigned)u32(v);
    else if (!strncmp(a, "split=", 6)) split = (unsigned)u32(v);
    else if (!strncmp(a, "log=", 4)) { snprintf(logpath, sizeof(logpath), "%s", v); }
    else if (!strncmp(a, "wait=", 5)) wait_ms = (unsigned)u32(v);
    else if (!strncmp(a, "reads=", 6)) ddreads = (unsigned)u32(v);
    else { fprintf(stderr, "unknown option %s\n", a); return 2; }
  }
  /* Refuse what is known to freeze or makes no sense. */
  if (ch != 1 && ch != 3) { fprintf(stderr, "ch must be 1 or 3 (nothing drives the other DREQs)\n"); return 2; }
  if (s.count < 1 || s.count > 10000 || s.bytes < 32 || s.bytes > 65536 || (s.bytes & 15)) {
    fprintf(stderr, "count 1..10000, bytes 32..65536 and a multiple of 16\n"); return 2; }
  if ((dram & 15) || dram + s.bytes > 0x100000u) { fprintf(stderr, "dram must be 16-byte aligned and the transfer inside 1 MB\n"); return 2; }
  if (!(s.kick & 0x01) || (s.kick & 0x02) || (s.kick & 0x20)) {
    fprintf(stderr, "kick must have bit 0 (start), and not bit 1 (card->host) or bit 5 (DMA IRQ)\n"); return 2; }
  if (s.poll_ms < 1) s.poll_ms = 1;
  quiet = stage == DDST_QUIET_STAGE;
  handarm = stage == DDST_HANDARM_STAGE;
  if (handarm) split = 1;
  if (quiet) {
    /* 3 x the transfer time at a pessimistic 50 KB/s (lock2: 512 bytes TC in
       6 ms incl. polling = 85 KB/s; the tone test's 42h read-back moved 6.8 KB
       in 50 ms), at least 300 ms. */
    unsigned need = (unsigned)((3ull * s.bytes * 1000ull) / 50000ull);
    if (!wait_ms) wait_ms = need < 300 ? 300 : need;
    if (wait_ms < 50 || wait_ms > 10000) { fprintf(stderr, "wait must be 50..10000 ms\n"); return 2; }
    split = 1;
  }
  memset(&di, 0, sizeof(di));
  if (!ioctl(h, IOCTL_IT8888_DMA_INFO, NULL, 0, &di, sizeof(di), &r) || di.Size < s.bytes ||
      di.LogicalAddress == 0 || di.LogicalAddress + di.Size > 0x01000000ull) {
    fprintf(stderr, "no DMA buffer below 16 MB of at least %u bytes: run `it8888ctl dma-alloc-low 65536` first\n", s.bytes);
    return 1;
  }
  wr = (IT8888_DMA_WRITE *)calloc(1, sizeof(*wr));
  if (!wr) return 1;
  if (!logpath[0]) {
    SYSTEMTIME st;
    GetLocalTime(&st);
    snprintf(logpath, sizeof(logpath), "ddma-step-%u-%04u%02u%02u-%02u%02u%02u.log", stage, st.wYear,
             st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
  }
  ddst_log = CreateFileA(logpath, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS,
                         FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH, NULL);
  if (ddst_log == INVALID_HANDLE_VALUE) { fprintf(stderr, "cannot create %s\n", logpath); free(wr); return 1; }
  QueryPerformanceFrequency(&ddst_qpf);
  QueryPerformanceCounter(&ddst_t0);
  {
    IT8888_IRQ_STATUS is;
    memset(&is, 0, sizeof(is));
    ioctl(h, IOCTL_IT8888_IRQ_STATUS, NULL, 0, &is, sizeof(is), &r);
    ddst_say("ddma-step-test stage %u: %s", stage, ddst_stages[stage - 1].what);
    ddst_say("settings: count=%u bytes=%u gap=%u ms first poll at %u ms then every %u ms, prereads=%u, kick=%02X,"
             " ch=%u, dram=%05X, base=%04X; DMA buffer %u bytes at 0x%llx; driver IRQ count %u",
             s.count, s.bytes, s.gap_ms, s.first_ms, s.poll_ms, s.prereads, s.kick, ch, (unsigned)dram,
             base, di.Size, (unsigned long long)di.LogicalAddress, is.IrqCount);
    ddst_say("log: %s (flushed before every step; after a freeze the last line is the step that hung)", logpath);
  }
  /* Preflight, read-only: the driver must not have been reinstalled since
     this boot started, and the IT8888 config must hold the values `init`
     and the card setup wrote (the proven DDMA state of 2026-12-01). */
  {
    char m[256];
    int re = ddst_reinstalled(h, m, sizeof(m));
    IT8888_INFO inf;
    IT8888_CFG_ACCESS c5c = {0x5C, 4, 0, 0}, c60 = {0x60, 4, 0, 0};
    int ok = 1;
    ddst_say("preflight: %s", m);
    (void)ddst_features(h);
    if (re == 1 && !force) { ddst_say("preflight: FAIL - driver reinstalled after this power-on, or the card was not reset after a hibernation or Fast Startup (see above)"); ok = 0; }
    if (re < 0 && !force) { ddst_say("preflight: FAIL - cannot tell when the driver was installed (force=1 to run anyway)"); ok = 0; }
    memset(&inf, 0, sizeof(inf));
    cfg_settle(h);
    if (!ioctl(h, IOCTL_IT8888_GET_INFO, NULL, 0, &inf, sizeof(inf), &r) ||
        !ioctl(h, IOCTL_IT8888_CFG_READ, &c5c, sizeof(c5c), &c5c, sizeof(c5c), &r) ||
        !ioctl(h, IOCTL_IT8888_CFG_READ, &c60, sizeof(c60), &c60, sizeof(c60), &r)) {
      ddst_say("preflight: FAIL - cannot read the IT8888 config"); ok = 0;
    } else {
      ddst_say("preflight: cmd/status=%08X cfg40=%08X cfg44=%08X cfg48=%08X cfg4C=%08X cfg50=%08X cfg54=%08X cfg5C=%08X cfg60=%08X ddma ch%u base=%04X started=%u",
               inf.PciCommandStatus, inf.Cfg40, inf.Cfg44, inf.Cfg48, inf.Cfg4C, inf.Cfg50, inf.Cfg54,
               (unsigned)c5c.Value, (unsigned)c60.Value, ch, inf.DdmaBase[ch], inf.Started);
      if ((inf.PciCommandStatus & 0x7) != 0x7) { ddst_say("preflight: FAIL - IT8888 command register lacks I/O, memory or bus master"); ok = 0; }
      if (inf.Cfg40 != 0x83918381u || inf.Cfg44 != 0x83B183A1u || inf.Cfg48 != 0x83D30000u ||
          inf.Cfg4C != 0x83F383E3u || inf.Cfg50 != 0x01FFF023u || inf.Cfg54 != 0x8C003F3Fu) {
        ddst_say("preflight: FAIL - cfg40-54 differ from what init writes (83918381 83B183A1 83D30000 83F383E3 01FFF023 8C003F3F)"); ok = 0; }
      /* any decode speed: behind an ASM1083 the driver stores fast windows as slow (A...) */
      if (!isa8888_cfg_pos_covers((uint32_t)c5c.Value, 0x8340, 8) || !isa8888_cfg_pos_covers((uint32_t)c60.Value, 0x8240, 4)) {
        ddst_say("preflight: FAIL - cfg5C and cfg60 do not have the GUS's ports (8340-8347, 8240-8243): run the card setup (`it8888ctl setup`)"); ok = 0; }
      if (inf.DdmaBase[ch] != (ch == 1 ? 0x8390 : 0x83B0)) { ddst_say("preflight: FAIL - unexpected DDMA base for ch%u", ch); ok = 0; }
      if (!inf.Started) { ddst_say("preflight: FAIL - driver not started"); ok = 0; }
    }
    if (!ok) {
      ddst_say("preflight failed: nothing was armed");
      CloseHandle(ddst_log); ddst_log = INVALID_HANDLE_VALUE; free(wr); return 1;
    }
    ddst_say("preflight: OK");
  }
  /* DOSBox-X leaves the GF1 in reset when it exits: take it out (DAC and
     IRQs off), and clear any old DMA state the way the GF1 is cleared:
     41h = 00, then a read of 41h. */
  {
    uint8_t v = 0;
    ddst_say("setup: GF1 reg 4Ch = 01 (out of reset, DAC and IRQs off), 41h = 00, read 41h");
    if (isa8888_gf1_write8(gb(h), base, 0x4C, 0x01) || isa8888_gf1_write8(gb(h), base, 0x41, 0x00) || isa8888_gf1_read8(gb(h), base, 0x41, &v)) {
      ddst_say("setup: card access failed (card setup not run this boot?)");
      CloseHandle(ddst_log); ddst_log = INVALID_HANDLE_VALUE; free(wr); return 1;
    }
    Sleep(10);
    ddst_say("setup: 41h read %02X", v);
  }

  for (cyc = 1; cyc <= s.count && !rc; ++cyc) {
    uint32_t k, n = s.bytes, polls = 0, bad = 0;
    LARGE_INTEGER tk, tn;
    double t_tc = -1;
    uint8_t c41 = 0;
    IT8888_DDMA_FINISH_RESULT fr;

    for (k = 0; k < n; ++k) wr->Data[k] = ddst_byte(cyc, k);
    wr->Offset = 0; wr->Count = n;
    ddst_say("#%u DMA_WRITE %u bytes into the host buffer", cyc, n);
    if (!ioctl(h, IOCTL_IT8888_DMA_WRITE, wr, sizeof(*wr), NULL, 0, &r)) { rc = 1; break; }
    ddst_say("#%u PIO: zero DRAM %05X..+15 and the last 16 bytes", cyc, (unsigned)dram);
    for (k = 0; k < 16 && !rc; ++k)
      if (isa8888_gf1_poke(gb(h), base, dram + k, 0) || isa8888_gf1_poke(gb(h), base, dram + n - 16 + k, 0)) rc = 1;
    if (rc) break;
    if (handarm) {
      /* Stage 10 (2026-12-12): stage 9 froze inside DDMA_ARM with the channel
         masked and card DMA off.  Same prep as stage 9, then the driver's ARM
         writes, in its order, one PORT_WRITE IOCTL each (the allowlist passes
         8380-83FF), the log flushed before each.  The driver is not told the
         channel is armed, so its DPC never touches the window here.  Nothing
         is unmasked and the card is never kicked; a master clear at the end
         masks every channel again. */
      uint16_t db = (uint16_t)(ch == 1 ? 0x8390 : 0x83B0);
      uint32_t la = (uint32_t)di.LogicalAddress, cm1 = n - 1;
      uint8_t b41 = 0xFF, v8 = 0;
      IT8888_IRQ_STATUS is0, is1;
      IT8888_CFG_ACCESS ca;
      struct { uint8_t off, val; const char *what; } wl[9];
      unsigned w;
      wl[0].off = 0x0D; wl[0].val = 0x00;                    wl[0].what = "master clear";
      wl[1].off = 0x00; wl[1].val = (uint8_t)la;             wl[1].what = "address 7:0";
      wl[2].off = 0x01; wl[2].val = (uint8_t)(la >> 8);      wl[2].what = "address 15:8";
      wl[3].off = 0x02; wl[3].val = (uint8_t)(la >> 16);     wl[3].what = "address 23:16 (low page)";
      wl[4].off = 0x03; wl[4].val = (uint8_t)(la >> 24);     wl[4].what = "address 31:24 (high page)";
      wl[5].off = 0x04; wl[5].val = (uint8_t)cm1;            wl[5].what = "count-1 7:0";
      wl[6].off = 0x05; wl[6].val = (uint8_t)(cm1 >> 8);     wl[6].what = "count-1 15:8";
      wl[7].off = 0x08; wl[7].val = 0x00;                    wl[7].what = "command";
      wl[8].off = 0x0B; wl[8].val = (uint8_t)((ch & 3) | 0x08 | 0x40); wl[8].what = "mode (read transfer, single)";
      ddst_say("#%u hand-arm: GF1 reg 42h = %04X (DMA address)", cyc, (unsigned)(dram >> 4));
      if (isa8888_gf1_write16(gb(h), base, 0x42, (uint16_t)(dram >> 4))) { rc = 1; break; }
      ddst_say("#%u hand-arm: read 41h (card DMA must be off: bit 0 clear)", cyc);
      if (isa8888_gf1_read8(gb(h), base, 0x41, &b41)) { rc = 1; break; }
      ddst_say("#%u hand-arm:   41h=%02X", cyc, b41);
      if (b41 & 0x01) {
        ddst_say("#%u hand-arm: card DMA already enabled: writing 41h = 00 and stopping (nothing written to the DDMA window)", cyc);
        isa8888_gf1_write8(gb(h), base, 0x41, 0x00);
        rc = 1; break;
      }
      ddst_say("#%u hand-arm: select GF1 reg 41h (8343 = 41), as stage 9", cyc);
      if (port_out8(h, (uint16_t)(base + 0x103), 0x41)) { rc = 1; break; }
      memset(&is0, 0, sizeof(is0));
      ioctl(h, IOCTL_IT8888_IRQ_STATUS, NULL, 0, &is0, sizeof(is0), &r);   /* driver counters only */
      ddst_say("#%u hand-arm: driver IRQ count %u", cyc, is0.IrqCount);
      if (ddreads) {
        /* IT8888G p.39: +Fh read = the 8237 single-channel mask register (no
           side effect); +8h read = the 8237 status register, which on an 8237
           clears its TC bits 3:0 (nothing else). Channel masked and idle. */
        ddst_say("#%u hand-arm: read %04X (+F, mask register)", cyc, (unsigned)(db + 0x0F));
        if (port_in8(h, (uint16_t)(db + 0x0F), &v8)) { rc = 1; break; }
        ddst_say("#%u hand-arm:   %04X=%02X (bit 0 = this channel masked)", cyc, (unsigned)(db + 0x0F), v8);
        ddst_say("#%u hand-arm: read %04X (+8, status register; clears the 8237's TC bits)", cyc, (unsigned)(db + 0x08));
        if (port_in8(h, (uint16_t)(db + 0x08), &v8)) { rc = 1; break; }
        ddst_say("#%u hand-arm:   %04X=%02X", cyc, (unsigned)(db + 0x08), v8);
      }
      for (w = 0; w < 9 && !rc; ++w) {
        ddst_say("#%u hand-arm: write %u/9: %04X = %02X (%s)", cyc, w + 1, (unsigned)(db + wl[w].off), wl[w].val, wl[w].what);
        if (port_out8(h, (uint16_t)(db + wl[w].off), wl[w].val)) { ddst_say("#%u hand-arm:   PORT_WRITE refused", cyc); rc = 1; }
      }
      if (rc) break;
      ddst_say("#%u hand-arm: all 9 writes done; master clear again (%04X = 00: masks every channel)", cyc, (unsigned)(db + 0x0D));
      if (port_out8(h, (uint16_t)(db + 0x0D), 0x00)) { rc = 1; break; }
      memset(&is1, 0, sizeof(is1));
      ioctl(h, IOCTL_IT8888_IRQ_STATUS, NULL, 0, &is1, sizeof(is1), &r);
      ddst_say("#%u hand-arm: driver IRQ count %u -> %u; throw-away IT8888 config read", cyc, is0.IrqCount, is1.IrqCount);
      memset(&ca, 0, sizeof(ca)); ca.Offset = 0; ca.Width = 4; ca.Reserved = IT8888_CFG_FLAG_RAW;
      DeviceIoControl(h, IOCTL_IT8888_CFG_READ, &ca, sizeof(ca), &ca, sizeof(ca), &r, NULL);
      ddst_say("#%u hand-arm:   config 00h read %08X (all-ones expected: first config after I/O)", cyc, ca.Value);
      memset(&ca, 0, sizeof(ca)); ca.Offset = 4; ca.Width = 4; ca.Reserved = IT8888_CFG_FLAG_RAW;
      DeviceIoControl(h, IOCTL_IT8888_CFG_READ, &ca, sizeof(ca), &ca, sizeof(ca), &r, NULL);
      ddst_say("#%u hand-arm:   config 04h read %08X", cyc, ca.Value);
      if (cyc < s.count) Sleep(s.gap_ms);
      continue;
    }
    if (quiet) {
      /* Stage 9: does a transfer hang when NOTHING touches the IT8888 / bus 3
         while it runs?  Every card access is done before the unmask; after
         it, exactly one I/O write (41h data, register already selected) starts
         the card, then nothing until well after the expected end. */
      IT8888_DDMA_REQUEST q; IT8888_DDMA_STATUS st;
      IT8888_IRQ_STATUS is0, is1;
      IT8888_CFG_ACCESS ca;
      uint8_t b41 = 0xFF;
      ddst_say("#%u quiet: GF1 reg 42h = %04X (DMA address)", cyc, (unsigned)(dram >> 4));
      if (isa8888_gf1_write16(gb(h), base, 0x42, (uint16_t)(dram >> 4))) { rc = 1; break; }
      ddst_say("#%u quiet: read 41h (card DMA must be off: bit 0 clear)", cyc);
      if (isa8888_gf1_read8(gb(h), base, 0x41, &b41)) { rc = 1; break; }
      ddst_say("#%u quiet:   41h=%02X", cyc, b41);
      if (b41 & 0x01) {
        ddst_say("#%u quiet: card DMA already enabled: writing 41h = 00 and stopping (nothing armed)", cyc);
        isa8888_gf1_write8(gb(h), base, 0x41, 0x00);
        rc = 1; break;
      }
      ddst_say("#%u quiet: select GF1 reg 41h (8343 = 41), the last card access before the unmask", cyc);
      if (port_out8(h, (uint16_t)(base + 0x103), 0x41)) { rc = 1; break; }
      memset(&q, 0, sizeof(q));
      q.Channel = (uint8_t)ch; q.Direction = IT8888_DIR_RAM_TO_ISA; q.BufferOffset = 0; q.Count = n;
      q.Flags = IT8888_DDMA_FLAG_MASTER_CLEAR | IT8888_DDMA_FLAG_NO_CFG_INIT;
      ddst_say("#%u quiet: DDMA_ARM ch%u count %u (master clear, address/count/command/mode; channel stays masked)", cyc, ch, n);
      if (!ioctl(h, IOCTL_IT8888_DDMA_ARM, &q, sizeof(q), &st, sizeof(st), &r)) { rc = 1; break; }
      memset(&is0, 0, sizeof(is0));
      ioctl(h, IOCTL_IT8888_IRQ_STATUS, NULL, 0, &is0, sizeof(is0), &r);   /* driver counters only */
      ddst_say("#%u quiet: DDMA_START (unmask; driver IRQ count %u)", cyc, is0.IrqCount);
      if (!ioctl(h, IOCTL_IT8888_DDMA_START, NULL, 0, &st, sizeof(st), &r)) {
        ddst_say("#%u start failed: finishing", cyc); ddma_finish_once(h, NULL); rc = 1; break; }
      ddst_say("#%u quiet: kick, one I/O write 8345 = %02X; then NOTHING for %u ms", cyc, s.kick, wait_ms);
      if (port_out8(h, (uint16_t)(base + 0x105), s.kick)) { rc = 1; break; }
      Sleep(wait_ms);
      memset(&is1, 0, sizeof(is1));
      ioctl(h, IOCTL_IT8888_IRQ_STATUS, NULL, 0, &is1, sizeof(is1), &r);
      ddst_say("#%u quiet: window over (driver IRQ count %u -> %u%s); throw-away IT8888 config read", cyc,
               is0.IrqCount, is1.IrqCount, is1.IrqCount != is0.IrqCount ? ": AN INTERRUPT CAME, the DPC may have finished the channel" : "");
      memset(&ca, 0, sizeof(ca)); ca.Offset = 0; ca.Width = 4; ca.Reserved = IT8888_CFG_FLAG_RAW;
      DeviceIoControl(h, IOCTL_IT8888_CFG_READ, &ca, sizeof(ca), &ca, sizeof(ca), &r, NULL);
      ddst_say("#%u quiet:   config 00h read %08X (all-ones expected: first config after I/O); DDMA_FINISH", cyc, ca.Value);
      memset(&fr, 0, sizeof(fr));
      ioctl(h, IOCTL_IT8888_DDMA_FINISH, NULL, 0, &fr, sizeof(fr), &r);
      ddst_say("#%u   finish: cfg04=%08X retries=%u cfg54=%08X auto_finish=%u%s", cyc, fr.CfgCmdStatus,
               fr.ReadRetries, fr.Cfg54Before, fr.AutoFinishCount,
               fr.CfgCmdStatus == 0xFFFFFFFFu ? " - IT8888 NOT RESPONDING: stop, reboot" : "");
      if (fr.CfgCmdStatus == 0xFFFFFFFFu) { rc = 1; break; }
      ddst_say("#%u quiet: read 41h (TC = bit 6)", cyc);
      if (port_in8(h, (uint16_t)(base + 0x105), &c41)) { rc = 1; break; }
      ddst_say("#%u quiet:   41h=%02X: %s", cyc, c41, (c41 & 0x40) ? "TC" : "NO TC within the window");
      if (!(c41 & 0x40)) {
        ddst_say("#%u no TC: writing 41h = 00 to drop the card's DREQ, stopping", cyc);
        isa8888_gf1_write8(gb(h), base, 0x41, 0x00);
        rc = 1; break;
      }
      t_tc = 0;
    } else {
    {
      IT8888_DDMA_REQUEST q; IT8888_DDMA_STATUS st;
      memset(&q, 0, sizeof(q));
      q.Channel = (uint8_t)ch; q.Direction = IT8888_DIR_RAM_TO_ISA; q.BufferOffset = 0; q.Count = n;
      /* split=1 (default): arm WITHOUT unmask, so the log tells programming
         and unmask apart; the one unmask is DDMA_START.  split=0: the proven
         flags (unmask in ARM and again in START). */
      q.Flags = IT8888_DDMA_FLAG_MASTER_CLEAR | IT8888_DDMA_FLAG_NO_CFG_INIT | (split ? 0 : IT8888_DDMA_FLAG_UNMASK);
      ddst_say("#%u DDMA_ARM ch%u count %u (master clear, address/count/command/mode writes%s)", cyc, ch, n,
               split ? ", channel stays masked" : ", unmask");
      if (!ioctl(h, IOCTL_IT8888_DDMA_ARM, &q, sizeof(q), &st, sizeof(st), &r)) { rc = 1; break; }
      ddst_say("#%u DDMA_START (%s)", cyc, split ? "unmask: the channel goes live here" : "unmask again");
      if (!ioctl(h, IOCTL_IT8888_DDMA_START, NULL, 0, &st, sizeof(st), &r)) {
        ddst_say("#%u start failed: finishing", cyc); ddma_finish_once(h, NULL); rc = 1; break; }
    }
    ddst_say("#%u GF1 reg 42h = %04X (DMA address)", cyc, (unsigned)(dram >> 4));
    if (isa8888_gf1_write16(gb(h), base, 0x42, (uint16_t)(dram >> 4))) { rc = 1; break; }
    if (s.prereads) {
      uint16_t a42 = 0; uint8_t b41 = 0;
      ddst_say("#%u pre-kick reads of 42h and 41h (as the proven kick does)", cyc);
      if (isa8888_gf1_read16(gb(h), base, 0x42, &a42) || isa8888_gf1_read8(gb(h), base, 0x41, &b41)) { rc = 1; break; }
      ddst_say("#%u   42h=%04X 41h=%02X", cyc, a42, b41);
    }
    ddst_say("#%u GF1 reg 41h = %02X (kick: the card starts DREQ)", cyc, s.kick);
    if (isa8888_gf1_write8(gb(h), base, 0x41, s.kick)) { rc = 1; break; }
    QueryPerformanceCounter(&tk);
    ddst_say("#%u off the bus for %u ms", cyc, s.first_ms);
    Sleep(s.first_ms);
    /* Fast polling: flushing every line would change the timing. */
    ddst_flush = s.poll_ms >= 10;
    if (!ddst_flush) ddst_say("#%u polling 41h every %u ms (poll lines not flushed one by one)", cyc, s.poll_ms);
    if (!ddst_flush) FlushFileBuffers(ddst_log);
    for (;;) {
      double el;
      ddst_say("#%u poll %u: read 41h", cyc, polls + 1);
      if (port_in8(h, (uint16_t)(base + 0x105), &c41)) { rc = 1; break; }
      polls++;
      QueryPerformanceCounter(&tn);
      el = (double)(tn.QuadPart - tk.QuadPart) * 1000.0 / (double)ddst_qpf.QuadPart;
      if (c41 & 0x40) { t_tc = el; break; }
      if (el > 3000.0) break;
      Sleep(s.poll_ms);
    }
    ddst_flush = 1;
    if (rc) break;
    ddst_say("#%u %s (41h=%02X, %u polls); DDMA_FINISH (mask, master clear, config read)", cyc,
             t_tc >= 0 ? "TC" : "NO TC after 3 s", c41, polls);
    if (t_tc >= 0) ddst_say("#%u   TC seen %.1f ms after the kick", cyc, t_tc);
    memset(&fr, 0, sizeof(fr));
    ioctl(h, IOCTL_IT8888_DDMA_FINISH, NULL, 0, &fr, sizeof(fr), &r);
    ddst_say("#%u   finish: cfg04=%08X retries=%u cfg54=%08X auto_finish=%u%s", cyc, fr.CfgCmdStatus,
             fr.ReadRetries, fr.Cfg54Before, fr.AutoFinishCount,
             fr.CfgCmdStatus == 0xFFFFFFFFu ? " - IT8888 NOT RESPONDING: stop, reboot" : "");
    if (fr.CfgCmdStatus == 0xFFFFFFFFu) { rc = 1; break; }
    if (t_tc < 0) {
      ddst_say("#%u no TC: writing 41h = 00 to drop the card's DREQ, stopping", cyc);
      isa8888_gf1_write8(gb(h), base, 0x41, 0x00);
      rc = 1; break;
    }
    }   /* end of the normal (non-quiet) cycle */
    ddst_say("#%u PIO verify: first and last 16 bytes", cyc);
    for (k = 0; k < 32 && !rc; ++k) {
      uint32_t idx = k < 16 ? k : n - 32 + k;
      uint8_t v = 0, want = ddst_expect(ddst_byte(cyc, idx), s.kick, idx);
      if (isa8888_gf1_peek(gb(h), base, dram + idx, &v)) { rc = 1; break; }
      if (v != want) {
        if (bad < 4) ddst_say("#%u   DRAM %05X = %02X, expected %02X", cyc, (unsigned)(dram + idx), v, want);
        bad++;
      }
    }
    bad_total += bad;
    ddst_say("#%u done: verify %s", cyc, bad ? "MISMATCH" : "OK");
    if (cyc < s.count && s.gap_ms) {
      ddst_say("#%u gap %u ms", cyc, s.gap_ms);
      Sleep(s.gap_ms);
    }
  }
  ddst_say("end: %u of %u cycles ran, %u verify mismatches, %s", rc ? cyc - 1 : s.count, s.count, bad_total,
           rc ? "STOPPED on an error (see above)" : "no freeze");
  CloseHandle(ddst_log);
  ddst_log = INVALID_HANDLE_VALUE;
  free(wr);
  return rc ? 1 : (bad_total ? 3 : 0);
}
/* =====================================================================
 * sb-step-test (added 2026-12-12): the PicoGUS in Sound Blaster mode, one
 * deliberate step at a time (docs/dev/SB_DDMA_PLAN.md).
 *
 *   stage 2  DSP reset and version, port I/O only.  Stops cleanly, with
 *            nothing more sent, when no SB DSP answers (card still in GUS
 *            mode, or the SB window cfg58 not set).
 *   stage 3  forced 8-bit IRQ (DSP F2h), mixer 82h read before and after
 *            the acknowledge (a read of 2xEh).  Port I/O only.
 *   stage 4  one single-cycle 8-bit DMA tone (DSP 14h), nothing on the bus
 *            while it plays.
 *   stage 5  as 4, reading 2xEh every poll= ms while it plays (DSP I/O on a
 *            live DDMA transfer).
 *   stage 6  count= single-cycle blocks back to back.
 *   stage 7  auto-init (48h + 1Ch) for seconds=, re-armed in segments the
 *            way the DOSBox-X bridge does.
 *
 * Rules, as ddma-step-test: every step is logged and flushed to disk BEFORE
 * it runs; a read-only preflight first; the DDMA window is touched only by
 * DDMA_ARM / DDMA_START / DDMA_FINISH, which settle (driver feature 2); stop
 * at the first card access that takes 20 ms or more and at an IT8888 config
 * read of all ones, never retry.  After a started transfer every stop path
 * finishes the channel first, then resets the DSP to drop its DREQ.
 * ===================================================================== */
#define SBST_SLOW_MS 20.0

static const char *const sbst_what[12] = {
  NULL, NULL,
  "DSP reset and version (port I/O only; stops if no SB DSP answers)",
  "forced IRQ (DSP F2h) and its acknowledge (port I/O only)",
  "one single-cycle DMA tone, nothing on the bus while it plays",
  "one single-cycle DMA tone, reading 2xEh every poll= ms while it plays",
  "single-cycle DMA blocks back to back (count=)",
  "auto-init DMA (48h + 1Ch) for seconds=, re-armed in segments like the bridge",
  "OPL at base+0 (AdLib alias in the SB window): status reads, register selects, then select + data writes; health after each (repeat=)",
  "OPL AdLib detection (timer 1: status 00h-ish, then C0h-ish after 80 us), a card read after every write, no DMA",
  "OPL one note for 2 s (channel 0, about 440 Hz), then key off on all 9 channels, no DMA",
  "OPL writes at opl= per second in oplhz= bursts for seconds=, NO DMA (channel never armed, card not asking): do card writes wedge without DMA?",
};

static int sbst_dead;  /* a slow or refused access was seen: stop */
static int sbst_nowin;       /* a gate read before a DDMA-window access was slow: never touch the window again */
static int sbst_strand_risk; /* a stop path could not rule out a pending DREQ */
/* Card writes during DMA (2026-12-13): irqtime run 23:33 wedged on a mixer
   index write (8224 = 82) after 8118 polls while the card was asking; 300 s
   of DMA with no card access was clean.  The PicoGUS keeps the mixer index
   until 2x4 is written again (sbdsp.cpp: mixer_command is set only there;
   a 2x5 read has no side effect), so polls write the index once, before the
   card starts asking, and then only read 2x5.  pollwrite=1: the old way. */
static int sbst_mixidx = -1;     /* the index last written to 2x4 by this run (-1 = unknown) */
static int sbst_pollwrite;       /* 1: write 2x4 before every mixer read (the old behaviour) */
static int sbst_live;            /* the card is in an auto-init transfer (asking for data) */
static unsigned sbst_live_writes; /* card writes while sbst_live (DAh expected: 1) */
/* apogee= (2026-12-13): with the session ring armed the bridge follows every
   card write with a read of base+0 (core/isa8888_bridge.c raw_write), also
   when the card is idle or paused.  sbst_raw does the same here for DSP,
   reset and mixer writes; OPL writes keep their own oplread= pattern. */
static int sbst_raw;
static unsigned sbst_raw_w, sbst_ww; /* card writes while sbst_raw; ... right after another card write, no read between */
static int sbst_lastw;               /* the last card access was a write */
/* OPL (2026-12-13): the PicoGUS SB build decodes OPL at its SB base +0..3
   (picogus.cpp handle_iow: port - basePort 0/8 bank-1 address, 1/9 data,
   2/3 bank 2), so 8220/8221 reach the OPL inside the proven SB window.
   Address writes release the bus at once (IO_END before the work); data
   writes hold IOCHRDY while the register is queued for core 1 (timer
   registers written at once).  Base+1/+3 READS go to the DSP: never read. */
static unsigned sbst_opl_w, sbst_opl_w_live; /* OPL data writes; ... while the card was asking */
static double sbst_opl_maxms;                /* longest OPL access */
static int sbst_opl_read;                    /* 1: a status read of base+0 after every OPL data write; 2: also between select and data */
static unsigned sbst_opl_gap_us;             /* spin this long between the select and the data write */
static unsigned sbst_opl_gap2_us;            /* oplgap=: spin this long after each data write too */
static int sbst_opl_ro;                      /* oplreadonly=: the bursts are status reads of base+0 only, no write at all */
static unsigned sbst_opl_r;                  /* ... reads done */
static double sbst_opl_win_lo, sbst_opl_win_hi; /* session: OPL bursts only this many ms after the last card IRQ (hi 0 = any time) */
static double sbst_last_irq_t;               /* session: host time of the last card IRQ seen (0 = none yet) */
static int sbst_arm(HANDLE h, unsigned ch, uint32_t n, const char *tag);

/* Host time without the rule 6 guardgap waits, so an access timed across a
   guard read (inside the IOCTL wrapper) is judged on its own duration. */
static double sbst_ms(void) {
  LARGE_INTEGER t;
  QueryPerformanceCounter(&t);
  return (double)(t.QuadPart - ddst_t0.QuadPart) * 1000.0 / (double)ddst_qpf.QuadPart - r6_spun_ms;
}

/* The last 256 card accesses and host-buffer writes (2026-12-13: the
   21:50 bridge run had a 44 ms plain card access and no record of what came
   before it).  Written to the log at a slow or refused access. */
#define SBTR_N 256u
typedef struct sbtr_e { double t, dur; uint32_t a; uint16_t port; uint8_t v; char kind; } sbtr_e;
static sbtr_e sbtr[SBTR_N];
static unsigned sbtr_n;
static void sbtr_add(char kind, uint16_t port, uint8_t v, uint32_t a, double t, double dur) {
  sbtr_e *e = &sbtr[sbtr_n++ % SBTR_N];
  e->t = t; e->dur = dur; e->a = a; e->port = port; e->v = v; e->kind = kind;
}
static void sbtr_dump(const char *why) {
  unsigned n = sbtr_n < SBTR_N ? sbtr_n : SBTR_N, i, first = sbtr_n - n;
  int fl = ddst_flush;
  double tl = n ? sbtr[(sbtr_n - 1) % SBTR_N].t : 0.0;
  ddst_flush = 0;
  ddst_say("trace: the last %u card accesses and host-buffer writes before %s (time in ms relative to the last one)", n, why);
  for (i = 0; i < n; ++i) {
    const sbtr_e *e = &sbtr[(first + i) % SBTR_N];
    if (e->kind == 'M')
      ddst_say("trace %3u %10.3f ms  DMA_WRITE %u bytes at %u, %.3f ms", i, e->t - tl, (unsigned)e->a, (unsigned)e->port, e->dur);
    else
      ddst_say("trace %3u %10.3f ms  %s %04X %s %02X, %.3f ms", i, e->t - tl, e->kind == 'R' ? "read " : "write", e->port,
               e->kind == 'R' ? "->" : "=", e->v, e->dur);
  }
  ddst_flush = 1;
  ddst_say("trace: end");
  ddst_flush = fl;
}

/* 20 ms or more: was it Windows that paused this program, or the card?  The
   driver times each access where nothing can interrupt it and counts the slow
   ones (GET_SAFETY, no bus cycle).  2026-12-26: a tone test stopped on a
   "40 ms" read while the driver's slowest access was 32 us. */
static long long sbst_slow_base = -2;   /* the driver's count at the test's first access; -1 = it has none */
static long long sbst_slow_count(HANDLE h, int first) {
  IT8888_SAFETY s;
  if (drv_safety(h, &s) || (!s.Accesses && !first) || s.SlowUs > 20000u || (s.Flags & IT8888_SAFETY_F_LATCHED)) return -1;
  return (long long)s.SlowCount + s.GateStops;
}
static void sbst_slow_start(HANDLE h) { if (sbst_slow_base == -2) sbst_slow_base = sbst_slow_count(h, 1); }
static int sbst_slow(HANDLE h, double dt, const char *what) {
  long long n;
  if (dt < SBST_SLOW_MS) return 0;
  n = sbst_slow_count(h, 0);
  if (n < 0 || n != sbst_slow_base) return 1;
  ddst_say("pause: Windows paused this program for %.1f ms during %s. The driver timed the access itself and it was fast: going on", dt, what);
  return 0;
}

/* One timed card access.  A refusal or 20 ms or more on the bus stops the test. */
static int sbst_in(HANDLE h, uint16_t port, uint8_t *v) {
  if (sbst_dead) { ddst_say("%04X: not accessed (a slow or refused access was already seen)", port); return 1; }
  sbst_slow_start(h);
  double t0 = sbst_ms(), dt;
  if (port_in8(h, port, v)) { sbtr_add('R', port, 0xFF, 0, t0, sbst_ms() - t0); ddst_say("read %04X refused by the driver: stopping", port); sbtr_dump("the refused read"); sbst_dead = 1; return 1; }
  dt = sbst_ms() - t0;
  sbtr_add('R', port, *v, 0, t0, dt);
  sbst_lastw = 0;
  if (sbst_slow(h, dt, "a port read")) {
    ddst_say("SLOW: read %04X took %.1f ms (= %02X): stopping", port, dt, *v);
    if (sbst_last_irq_t > 0.0) ddst_say("SLOW: the read started %.3f ms after the last card IRQ was seen (mixer 82h bit 0)", t0 - sbst_last_irq_t);
    sbtr_dump("the slow read (the last entry)"); sbst_dead = 1; return 1; }
  return 0;
}
static int sbst_out(HANDLE h, uint16_t port, uint8_t v) {
  if (sbst_dead) { ddst_say("%04X: not accessed (a slow or refused access was already seen)", port); return 1; }
  sbst_slow_start(h);
  double t0 = sbst_ms(), dt;
  if ((port & 0x0F) == 4) sbst_mixidx = v;
  if (sbst_live) sbst_live_writes++;
  /* 2026-12-14 (sb16=1/2, "1 of them right after another card write"): only
     card ports count.  The pair was the ring arm's 8237 mode write 839Bh = 59
     (the IT8888's own DDMA register, not the card) and the mixer prime
     8224 = 82: the card's last access before the prime was a read (the rule 6
     guard read of 822C). */
  if (port >= 0x8220u && port <= 0x822Fu) {
    if (sbst_raw) { sbst_raw_w++; if (sbst_lastw) sbst_ww++; }
    sbst_lastw = 1;
  }
  if (port_out8(h, port, v)) { sbtr_add('W', port, v, 0, t0, sbst_ms() - t0); ddst_say("write %04X = %02X refused by the driver: stopping", port, v); sbtr_dump("the refused write"); sbst_dead = 1; return 1; }
  dt = sbst_ms() - t0;
  sbtr_add('W', port, v, 0, t0, dt);
  if (sbst_slow(h, dt, "a port write")) {
    ddst_say("SLOW: write %04X = %02X took %.1f ms: stopping", port, v, dt);
    if (sbst_last_irq_t > 0.0) ddst_say("SLOW: the write started %.3f ms after the last card IRQ was seen (mixer 82h bit 0)", t0 - sbst_last_irq_t);
    sbtr_dump("the slow write (the last entry)"); sbst_dead = 1; return 1; }
  return 0;
}

static int sbst_health(HANDLE h);
/* One OPL register write: address to base+0, data to base+1 (bank 1), then,
   with rd, one status read of base+0.  Not counted as a DSP/mixer write. */
static int sbst_opl(HANDLE h, uint16_t b, uint8_t reg, uint8_t val, int rd, uint8_t *st) {
  double t0 = sbst_ms(), dt;
  uint8_t s0 = 0;
  int live = sbst_live;
  if (sbst_opl_read == 3 && sbst_in(h, b, &s0)) return 1;   /* oplread=3: a read before each write, none after */
  if (sbst_out(h, b, reg)) return 1;
  if (live) sbst_live_writes--;
  if ((sbst_opl_read == 2 || sbst_opl_read == 3) && sbst_in(h, b, &s0)) return 1;
  if (sbst_opl_gap_us) { double u = sbst_ms() + sbst_opl_gap_us / 1000.0; while (sbst_ms() < u) YieldProcessor(); }
  if (sbst_out(h, (uint16_t)(b + 1), val)) return 1;
  if (live) { sbst_live_writes--; sbst_opl_w_live++; }
  sbst_opl_w++;
  if (rd && sbst_opl_read != 3 && sbst_in(h, b, &s0)) return 1;
  if (sbst_opl_gap2_us) { double u = sbst_ms() + sbst_opl_gap2_us / 1000.0; while (sbst_ms() < u) YieldProcessor(); }
  if (st) *st = s0;
  dt = sbst_ms() - t0;
  if (dt > sbst_opl_maxms) sbst_opl_maxms = dt;
  return 0;
}
static int sbst_opl_keyoff(HANDLE h, uint16_t b) {
  unsigned c;
  for (c = 0; c < 9; ++c) if (sbst_opl(h, b, (uint8_t)(0xB0 + c), 0x00, 1, NULL)) return 1;
  return 0;
}

/* stage 7 session=1 opl=N: when a burst is due, send its share of N writes
   per second: silent registers (F-number low of channels 0-8, keys off). */
static unsigned sbst_opl_reg, sbst_opl_bursts, sbst_opl_late;
static double sbst_opl_next, sbst_opl_acc;
/* oplnote=1: one audible note on channel 0 while the bursts run (they then
   use channels 1-8 only): the instrument + key on 1 s after the first burst,
   key off 1 s before the end; each write in the same bus pattern as the
   bursts (oplread=). */
/* mixwrite=N (2026-12-14, NOT YET RUN ON THE CARD): during the session ring,
   every N ms the bus pattern of a game's mixer write (Duke3D / ROTT on an SB
   Pro: 2x4 = 04h, 2x5 = DDh/FFh, voice volume), each write followed by a read
   of base+0 as the bridge does for game writes.  mixrestore=1 (default) then
   adds the bridge's planned restore (isa8888 sb mixer restore): 2x4 = 82h and
   a read of base+0, so the polls of 82h go on.  mixrestore=0: the bridge's
   fallback today: no poll after the first write (the card's index is 04h),
   block ends from the clock, the game's 2x4 read at each. */
static unsigned sbst_mixw_ms, sbst_mixw_restore = 1, sbst_mixw_n, sbst_mixw_w, sbst_mixw_lost;
static double sbst_mixw_next, sbst_mixw_maxms;
static int sbst_mixw(HANDLE h, uint16_t b, double t) {
  uint8_t x = 0;
  double t0, d;
  int live = sbst_live;
  if (!sbst_mixw_ms) return 0;
  if (sbst_mixw_next == 0.0) { sbst_mixw_next = t + sbst_mixw_ms; return 0; }
  if (t < sbst_mixw_next) return 0;
  sbst_mixw_next = t + sbst_mixw_ms;
  t0 = sbst_ms();
  if (sbst_out(h, (uint16_t)(b + 4), 0x04) || sbst_in(h, b, &x) ||
      sbst_out(h, (uint16_t)(b + 5), (sbst_mixw_n & 1u) ? 0xFF : 0xDD) || sbst_in(h, b, &x)) return 1;
  sbst_mixw_w += 2;
  if (live) sbst_live_writes -= 2;
  if (sbst_mixw_restore) {
    if (sbst_out(h, (uint16_t)(b + 4), 0x82) || sbst_in(h, b, &x)) return 1;
    sbst_mixw_w++;
    if (live) sbst_live_writes--;
  } else {
    sbst_mixw_lost = 1;
  }
  sbst_mixw_n++;
  d = sbst_ms() - t0;
  if (d > sbst_mixw_maxms) sbst_mixw_maxms = d;
  return 0;
}
/* stereo=1|2 (2026-12-14, NOT YET RUN ON THE CARD): mixer 0Eh bit 1 set
   with the card idle and no channel armed (the other bits kept, as the games
   write 22h / 02h), and put back after the FINISH, card idle. */
static int sbst_mixer(HANDLE h, uint16_t b, uint8_t idx, uint8_t *v);
/* 2026-12-14 (after a Ctrl-C left the card playing with the ring armed):
   during sb-step-test stages 4-7 (every stage that arms a channel; 4-6 end
   on their own within a block or a few, 7's segment loops make the current
   segment the last), Ctrl-C / Ctrl-Break / closing the window only
   sets a flag (no I/O on the handler's thread); the play loop ends at its next
   pass and the stage runs its normal stop (DAh or the stereo=2 reset, the
   block-end IRQ, a read, FINISH, the 0Eh restore).  For a window close
   Windows waits for the handler: it waits up to 4.5 s for the stage to end. */
static volatile LONG sbst_stop_req;
static HANDLE sbst_done_ev;
static BOOL WINAPI sbst_ctrl(DWORD type) {
  LONG was = InterlockedExchange(&sbst_stop_req, 1);
  if (type == CTRL_C_EVENT || type == CTRL_BREAK_EVENT) {
    if (!was) fputs("\nCtrl-C: stopping the card the normal way (exit command, block end, finish); wait, do not press it again\n", stderr);
    else fputs("\nCtrl-C again: still stopping, wait\n", stderr);
    return TRUE; /* handled: the process keeps running to its own stop */
  }
  if (sbst_done_ev) WaitForSingleObject(sbst_done_ev, 4500);
  return FALSE;
}
static int sbst_st_old = -1;
static int sbst_st_set(HANDLE h, uint16_t b) {
  uint8_t v = 0, x = 0;
  ddst_say("stereo: card idle, no channel armed: read mixer 0Eh, write it back with bit 1 (stereo) set, read it back");
  if (sbst_mixer(h, b, 0x0E, &v)) return 1;
  if (v == 0xFF) { ddst_say("stereo: mixer 0Eh = FF (no mixer answer): stopping before any DMA"); return 1; }
  sbst_st_old = v;
  if (sbst_out(h, (uint16_t)(b + 5), (uint8_t)(v | 0x02)) || sbst_in(h, (uint16_t)(b + 5), &x)) return 1;
  ddst_say("stereo: mixer 0Eh %02X -> wrote %02X, read back %02X%s", v, v | 0x02, x, (x & 0x02) ? "" : ": bit 1 NOT set, stopping before any DMA");
  return (x & 0x02) ? 0 : 1;
}
static int sbst_st_restore(HANDLE h, uint16_t b) {
  uint8_t x = 0;
  if (sbst_st_old < 0) return 0;
  ddst_say("stereo: card idle after the FINISH: mixer 0Eh back to %02X, then index 82h (each write followed by a read)", (unsigned)sbst_st_old);
  if (sbst_out(h, (uint16_t)(b + 4), 0x0E) || sbst_in(h, (uint16_t)(b + 5), &x) ||
      sbst_out(h, (uint16_t)(b + 5), (uint8_t)sbst_st_old) || sbst_in(h, (uint16_t)(b + 5), &x)) return 1;
  ddst_say("stereo: mixer 0Eh read back %02X%s", x, x == (uint8_t)sbst_st_old ? "" : " (NOT the old value: note it)");
  if (sbst_out(h, (uint16_t)(b + 4), 0x82) || sbst_in(h, (uint16_t)(b + 5), &x)) return 1;
  sbst_st_old = -1;
  return 0;
}
static int sbst_opl_note, sbst_opl_note_st, sbst_opl_note_on;
static double sbst_opl_note_t0, sbst_opl_note_len, sbst_opl_note_tog;
/* oplnote=1/2: a high note, F-number 244h block 6 (about 1760 Hz), clearly
   not the SB's 440/660 Hz square tones.  oplnote=1 pulses it (250 ms on,
   250 ms off) during the ring; oplnote=2 keys it on 2 s BEFORE the ring
   (no DMA), holds it through the ring and 2 s after, then keys it off. */
static const uint8_t sbst_hinote[][2] = {
  {0x01, 0x20}, {0x20, 0x01}, {0x40, 0x10}, {0x60, 0xF0}, {0x80, 0x77}, {0xE0, 0x00},
  {0x23, 0x01}, {0x43, 0x00}, {0x63, 0xF0}, {0x83, 0x77}, {0xE3, 0x00}, {0xC0, 0x00},
  {0xA0, 0x44}, {0xB0, 0x3A}, /* F-number 244h, block 6: about 1760 Hz, key on */
};
static int sbst_hinote_on(HANDLE h, uint16_t b) {
  unsigned j;
  for (j = 0; j < sizeof(sbst_hinote) / sizeof(sbst_hinote[0]); ++j)
    if (sbst_opl(h, b, sbst_hinote[j][0], sbst_hinote[j][1], sbst_opl_read, NULL)) return 1;
  return 0;
}
static const uint8_t sbst_note[][2] = {
  {0x01, 0x20}, {0x20, 0x01}, {0x40, 0x10}, {0x60, 0xF0}, {0x80, 0x77}, {0xE0, 0x00},
  {0x23, 0x01}, {0x43, 0x00}, {0x63, 0xF0}, {0x83, 0x77}, {0xE3, 0x00}, {0xC0, 0x00},
  {0xA0, 0x41}, {0xB0, 0x32}, /* F-number 241h, block 4: about 440 Hz, key on */
};
static int sbst_opl_burst(HANDLE h, uint16_t b, unsigned opl, unsigned oplhz, double t) {
  unsigned n, k;
  double per = 1000.0 / (double)oplhz;
  if (!opl || t < sbst_opl_next) return 0;
  if (sbst_opl_win_hi > 0.0) {   /* oplwin=: only in a chosen part of the block */
    double since = t - sbst_last_irq_t;
    if (sbst_last_irq_t <= 0.0 || since < sbst_opl_win_lo || since > sbst_opl_win_hi) return 0;
  }
  if (sbst_opl_next == 0.0) { sbst_opl_next = t; sbst_opl_note_t0 = t; }
  if (sbst_opl_note == 1 && sbst_opl_note_st == 0 && t >= sbst_opl_note_t0 + 1000.0) {
    if (sbst_hinote_on(h, b)) return 1;
    sbst_opl_note_st = 1; sbst_opl_note_on = 1; sbst_opl_note_tog = t + 250.0;
    ddst_say("oplnote: channel 0 instrument + key on at %.0f ms (14 register writes, oplread=%d pattern): a HIGH beep, about 1760 Hz, pulsing 250 ms on / 250 ms off on top of the SB tone", t - sbst_opl_note_t0, sbst_opl_read);
  } else if (sbst_opl_note == 1 && sbst_opl_note_st == 1 && t >= sbst_opl_note_t0 + sbst_opl_note_len - 1000.0) {
    if (sbst_opl(h, b, 0xB0, 0x1A, sbst_opl_read, NULL)) return 1;
    sbst_opl_note_st = 2;
    ddst_say("oplnote: key off at %.0f ms (the high pulsing beep stops; the SB tone goes on)", t - sbst_opl_note_t0);
  } else if (sbst_opl_note == 1 && sbst_opl_note_st == 1 && t >= sbst_opl_note_tog) {
    sbst_opl_note_on = !sbst_opl_note_on;
    sbst_opl_note_tog += 250.0;
    if (sbst_opl(h, b, 0xB0, (uint8_t)(sbst_opl_note_on ? 0x3A : 0x1A), sbst_opl_read, NULL)) return 1;
  }
  k = 1u + (unsigned)((t - sbst_opl_next) / per); /* bursts due since the last one (more than 1: waited for the window, or late) */
  if (k > 1u && sbst_opl_win_hi <= 0.0) sbst_opl_late++;
  sbst_opl_next += (double)k * per;
  sbst_opl_acc += (double)k * (double)opl / (double)oplhz;
  if (sbst_opl_acc > 400.0) sbst_opl_acc = 400.0;
  n = (unsigned)sbst_opl_acc;
  sbst_opl_acc -= n;
  for (k = 0; k < n; ++k, ++sbst_opl_reg) {
    if (sbst_opl_ro) {
      uint8_t v;
      double t0 = sbst_ms(), dt;
      if (sbst_in(h, b, &v)) return 1;
      sbst_opl_r++;
      dt = sbst_ms() - t0;
      if (dt > sbst_opl_maxms) sbst_opl_maxms = dt;
      continue;
    }
    if (sbst_opl(h, b, (uint8_t)(sbst_opl_note ? 0xA1 + sbst_opl_reg % 8u : 0xA0 + sbst_opl_reg % 9u), (uint8_t)(sbst_opl_reg * 37u), sbst_opl_read, NULL)) return 1;
  }
  sbst_opl_bursts++;
  return 0;
}

/* Stages 8-10: OPL only, no DMA. */
static int sbst_opl_stage(HANDLE h, uint16_t b, unsigned stage, unsigned repeat) {
  uint8_t v = 0, s1 = 0, s2 = 0;
  unsigned i;
  if (stage == 8) {
    ddst_say("opl: read %04X (OPL status) once", (unsigned)b);
    if (sbst_in(h, b, &v)) return 1;
    ddst_say("opl:   %04X = %02X (PicoGUS: 06h with both timers off; bits 7-5 timer flags)", (unsigned)b, v);
    if (sbst_health(h)) return 1;
    for (i = 1; i <= repeat; ++i) {
      double t0 = sbst_ms();
      if (i <= (repeat + 1) / 2) {
        /* register select only: the address write releases the bus at once */
        if (sbst_out(h, b, 0x01) || sbst_in(h, b, &v)) return 1;
        ddst_say("opl %u/%u: write %04X = 01 (select test register), read %04X = %02X, %.3f ms", i, repeat, (unsigned)b, (unsigned)b, v, sbst_ms() - t0);
      } else {
        /* select + data: reg 1 = 00 (test register cleared, the usual init) */
        if (sbst_opl(h, b, 0x01, 0x00, 1, &v)) return 1;
        ddst_say("opl %u/%u: write %04X = 01, %04X = 00 (test register = 0), read %04X = %02X, %.3f ms", i, repeat, (unsigned)b,
                 (unsigned)(b + 1), (unsigned)b, v, sbst_ms() - t0);
      }
      if (sbst_health(h)) return 1;
    }
    return 0;
  }
  if (stage == 9) {
    double t0;
    ddst_say("opl: AdLib detection: reg 4 = 60, reg 4 = 80, status; reg 2 = FF, reg 4 = 21, wait 200 us, status; reg 4 = 60, reg 4 = 80");
    if (sbst_opl(h, b, 0x04, 0x60, 1, NULL) || sbst_opl(h, b, 0x04, 0x80, 1, NULL)) return 1;
    if (sbst_in(h, b, &s1)) return 1;
    if (sbst_opl(h, b, 0x02, 0xFF, 1, NULL) || sbst_opl(h, b, 0x04, 0x21, 1, NULL)) return 1;
    t0 = sbst_ms();
    while (sbst_ms() < t0 + 0.2) YieldProcessor();
    if (sbst_in(h, b, &s2)) return 1;
    if (sbst_opl(h, b, 0x04, 0x60, 1, NULL) || sbst_opl(h, b, 0x04, 0x80, 1, NULL)) return 1;
    ddst_say("opl: status before %02X (bits 7-5 %02X, expected 00), after timer 1 %02X (bits 7-5 %02X, expected C0): %s",
             s1, s1 & 0xE0, s2, s2 & 0xE0, ((s1 & 0xE0) == 0 && (s2 & 0xE0) == 0xC0) ? "OPL FOUND" : "NOT FOUND");
    if (sbst_in(h, b, &v)) return 1;
    ddst_say("opl: status after the reset %02X", v);
    return (s1 & 0xE0) == 0 && (s2 & 0xE0) == 0xC0 ? 0 : 1;
  }
  /* stage 10: one note.  Channel 0: operators 0 (modulator) and 3 (carrier). */
  {
    double t0;
    ddst_say("opl: bus pattern for every register write: %s",
             sbst_opl_read == 3 ? "read base+0, select, read base+0, data (oplread=3)" :
             sbst_opl_read == 2 ? "select, read base+0, data, read base+0 (oplread=2: the bridge's pattern)" :
             "select, data, read base+0 (the original stage 10)");
    ddst_say("opl: key off on all 9 channels, then channel 0: a plain sine-ish note, F-number 241h block 4 (about 440 Hz), key on");
    if (sbst_opl_keyoff(h, b)) return 1;
    for (i = 0; i < sizeof(sbst_note) / sizeof(sbst_note[0]); ++i)
      if (sbst_opl(h, b, sbst_note[i][0], sbst_note[i][1], 1, NULL)) return 1;
    ddst_say("opl: note on; 2 s with nothing on the bus (listen: one steady tone)");
    t0 = sbst_ms();
    while (sbst_ms() < t0 + 2000.0) Sleep(10);
    if (sbst_opl(h, b, 0xB0, 0x12, 1, NULL)) return 1; /* key off, same pitch */
    if (sbst_opl_keyoff(h, b)) return 1;
    ddst_say("opl: key off on all 9 channels (silence)");
    return 0;
  }
}

/* DSP write: wait for 2xCh bit 7 clear (at most 50 ms), then write. */
static int sbst_dsp_write(HANDLE h, uint16_t b, uint8_t v, const char *what) {
  double t0 = sbst_ms();
  uint8_t s = 0xFF;
  ddst_say("DSP write %02X (%s): wait for %04X bit 7 clear, then write it", v, what, (unsigned)(b + 0x0C));
  for (;;) {
    if (sbst_in(h, (uint16_t)(b + 0x0C), &s)) return 1;
    if (!(s & 0x80)) break;
    if (sbst_ms() - t0 > 50.0) { ddst_say("DSP write %02X: %04X stayed %02X for 50 ms (DSP not ready): stopping", v, (unsigned)(b + 0x0C), s); return 1; }
  }
  if (sbst_out(h, (uint16_t)(b + 0x0C), v)) return 1;
  if (sbst_raw && sbst_in(h, b, &s)) return 1; /* apogee=: the bridge's read after write */
  return 0;
}

/* DSP read: wait for 2xEh bit 7 set (at most 100 ms), then read 2xAh. */
static int sbst_dsp_read(HANDLE h, uint16_t b, uint8_t *v, const char *what) {
  double t0 = sbst_ms();
  uint8_t s = 0;
  ddst_say("DSP read (%s): wait for %04X bit 7 set, then read %04X", what, (unsigned)(b + 0x0E), (unsigned)(b + 0x0A));
  for (;;) {
    if (sbst_in(h, (uint16_t)(b + 0x0E), &s)) return 1;
    if (s & 0x80) break;
    if (sbst_ms() - t0 > 100.0) { ddst_say("DSP read: no data within 100 ms (%04X = %02X)", (unsigned)(b + 0x0E), s); return 2; }
  }
  if (sbst_in(h, (uint16_t)(b + 0x0A), v)) return 1;
  ddst_say("DSP read: %02X", *v);
  return 0;
}

/* DSP reset: 2x6h = 1, 1 ms, 0, then AAh must come back.  0 = AAh came,
   4 = no SB DSP (nothing more must be sent), 1 = access problem. */
/* Drain: read 2xAh while 2xEh bit 7 is set, at most `max` bytes.  Returns
   the count, or -1 on an access problem. */
static int sbst_drain(HANDLE h, uint16_t b, unsigned max, const char *why) {
  uint8_t s = 0, d = 0;
  unsigned n = 0;
  char got[3 * 16 + 1] = "";
  while (n < max) {
    if (sbst_in(h, (uint16_t)(b + 0x0E), &s)) return -1;
    if (!(s & 0x80)) break;
    if (sbst_in(h, (uint16_t)(b + 0x0A), &d)) return -1;
    if (n < 16) snprintf(got + 3 * n, sizeof(got) - 3 * n, " %02X", d);
    ++n;
  }
  if (n) ddst_say("drain (%s): %u stale byte(s) read from %04X:%s%s", why, n, (unsigned)(b + 0x0A), got, n >= max ? " (limit reached)" : "");
  return (int)n;
}

static int sbst_dsp_reset1(HANDLE h, uint16_t b, uint8_t *v);
/* DSP reset with stale bytes drained (2026-12-13: 10 unread E1h replies left
   the reset answer 02).  PicoGUS v4.1.1 keeps a written-but-unprocessed byte
   across a reset (dav_dsp is not cleared), so it can run after the reset and
   replace AAh: drain, reset, and if the answer is wrong, drain and reset once
   more. */
static int sbst_dsp_reset(HANDLE h, uint16_t b) {
  uint8_t v = 0;
  int r;
  if (sbst_drain(h, b, 16, "before the reset") < 0) return 1;
  r = sbst_dsp_reset1(h, b, &v);
  if (r == 1) return 1;
  if (r == 0 && v == 0xAA) return 0;
  if (r == 0 && v != 0xFF) {
    ddst_say("DSP reset: answer %02X instead of AA (a stale command ran after the reset?): drain and reset once more", v);
    if (sbst_drain(h, b, 16, "after a wrong reset answer") < 0) return 1;
    r = sbst_dsp_reset1(h, b, &v);
    if (r == 1) return 1;
    if (r == 0 && v == 0xAA) return 0;
  }
  ddst_say("NO SB DSP: the reset answer was %s instead of AA. The card is probably not in SB mode "
           "(or cfg58 does not map 220h): nothing more is sent to it.", r == 2 ? "missing" : (v == 0xFF ? "FF (nothing on the bus)" : "wrong"));
  return 4;
}
static int sbst_dsp_reset1(HANDLE h, uint16_t b, uint8_t *vout) {
  uint8_t v = 0;
  int r;
  ddst_say("DSP reset: %04X = 01", (unsigned)(b + 6));
  if (sbst_out(h, (uint16_t)(b + 6), 0x01)) return 1;
  Sleep(1);
  ddst_say("DSP reset: %04X = 00", (unsigned)(b + 6));
  if (sbst_out(h, (uint16_t)(b + 6), 0x00)) return 1;
  r = sbst_dsp_read(h, b, &v, "reset answer, AAh expected");
  *vout = v;
  return r;
}

/* Mixer register read (2x4h = index, 2x5h = data). */
static int sbst_mixer(HANDLE h, uint16_t b, uint8_t idx, uint8_t *v) {
  if (sbst_pollwrite || sbst_mixidx != (int)idx) {
    ddst_say("mixer: %04X = %02X, read %04X", (unsigned)(b + 4), idx, (unsigned)(b + 5));
    if (sbst_out(h, (uint16_t)(b + 4), idx)) return 1;
  } else {
    ddst_say("mixer: read %04X (index %02Xh already set)", (unsigned)(b + 5), idx);
  }
  if (sbst_in(h, (uint16_t)(b + 5), v)) return 1;
  ddst_say("mixer %02Xh = %02X", idx, *v);
  return 0;
}
/* The same without log lines, for polling loops. */
static int sbst_mix82(HANDLE h, uint16_t b, uint8_t *v) {
  if ((sbst_pollwrite || sbst_mixidx != 0x82) && sbst_out(h, (uint16_t)(b + 4), 0x82)) return 1;
  return sbst_in(h, (uint16_t)(b + 5), v);
}
/* Before a DMA start command, while the card is not asking: set the mixer
   index to 82h once, so later polls are reads only. */
static int sbst_mix_prime(HANDLE h, uint16_t b) {
  if (sbst_pollwrite || sbst_mixidx == 0x82) return 0;
  ddst_say("mixer: %04X = 82 once now, before the card starts asking (polls then only read %04X: no card write during DMA)",
           (unsigned)(b + 4), (unsigned)(b + 5));
  return sbst_out(h, (uint16_t)(b + 4), 0x82);
}

/* Stop rule (2026-12-12, after the 16:28 freeze): never leave the card's
   channel masked while the card may still be asking for a byte.  PicoGUS
   v4.1.1 sbdsp.cpp: D0h and a DSP reset call sbdsp_dma_disable(), which
   never cancels the request the PIO is holding (dma_write_multi keeps DRQ
   high until one more DACK), and a FINISH masks the channel, so that DACK
   never comes.  So a stop is: DSP reset while the channel is live, 2 ms for
   the live channel to serve that last request, then FINISH.  live = 0: the
   channel may already be finished (or never started) under a card that is
   still asking: arm 4096 bytes of silence first so the request can be served.
   live = 2: the card is known idle (no DMA command sent yet, or its single-
   cycle block was reported done): DSP reset and FINISH, nothing to serve.
   After a SLOW access the bus is suspect: FINISH only, and reboot. */
static void sbst_spin_ms(double ms) {
  double until = sbst_ms() + ms;
  while (sbst_ms() < until) YieldProcessor();
}
static void sbst_emergency(HANDLE h, uint16_t b, unsigned ch, int live) {
  IT8888_DDMA_FINISH_RESULT fr;
  DWORD r;
  int touched = 0, idle = live == 2;
  if (sbst_nowin) {
    ddst_say("stop path: the config read before the DDMA window was slow, so the window is not touched again (no FINISH); reboot first");
    sbst_strand_risk = 1;
    return;
  }
  if (sbst_dead) {
    ddst_say("stop path: a slow or refused access was seen, so no more card access: DDMA_FINISH only");
  } else {
    if (!live) {
      IT8888_DMA_WRITE *sw = (IT8888_DMA_WRITE *)calloc(1, sizeof(*sw));
      ddst_say("stop path: the channel may be finished under a card that is still asking: "
               "DMA_WRITE 4096 bytes of silence (80h), then DDMA_ARM + DDMA_START so its last request can be served");
      if (sw) {
        memset(sw->Data, 0x80, 4096);
        sw->Offset = 0; sw->Count = 4096;
        if (ioctl(h, IOCTL_IT8888_DMA_WRITE, sw, sizeof(*sw), NULL, 0, &r))
          live = sbst_arm(h, ch, 4096, "stop path") == 0;
        free(sw);
      }
      if (!live) ddst_say("stop path: could not arm the silence: the card may keep its DREQ pending under a masked channel");
    }
    ddst_say("stop path: DSP reset (%04X = 1, 1 ms, 0) %s", (unsigned)(b + 6),
             idle ? "(the card is not asking for data)" : live ? "while the channel is live" : "(channel not live)");
    if (!sbst_out(h, (uint16_t)(b + 6), 0x01)) {
      Sleep(1);
      if (!sbst_out(h, (uint16_t)(b + 6), 0x00)) touched = 1;
    }
    if (touched && live && !idle) {
      ddst_say("stop path: 2 ms for the live channel to serve the card's last request");
      sbst_spin_ms(2.0);
    }
  }
  if (r6_wpend && sbst_dead && !r6_off) {
    /* rule 6: the last card cycle is a write that no read can follow (the
       access was slow or refused), so a FINISH would be the next cycle: none. */
    sbst_nowin = 1; sbst_strand_risk = 1;
    ddst_say("stop path: no DDMA_FINISH (rule 6: the last card access, write %04X, was slow or refused and no read may follow it); "
             "the channel is left as it is: power the PC off before the next command", r6_wport);
    return;
  }
  if (sbst_nowin) {
    sbst_strand_risk = 1;
    ddst_say("stop path: no DDMA_FINISH (a slow or refused access was already seen); the channel is left as it is: power the PC off before the next command");
    return;
  }
  {
    /* finish gate (2026-12-12 19:51): one timed raw config read first; the
       FINISH chain only after a fast one. */
    IT8888_CFG_ACCESS ca;
    BOOL ok;
    double t0, dt;
    memset(&ca, 0, sizeof(ca)); ca.Offset = 0; ca.Width = 4; ca.Reserved = IT8888_CFG_FLAG_RAW;
    ddst_say("stop path: finish gate: timed raw config read 00h");
    t0 = sbst_ms();
    ok = DeviceIoControl(h, IOCTL_IT8888_CFG_READ, &ca, sizeof(ca), &ca, sizeof(ca), &r, NULL);
    dt = sbst_ms() - t0;
    if (!ok || sbst_slow(h, dt, "a config read")) {
      sbst_dead = 1; sbst_nowin = 1; sbst_strand_risk = 1;
      ddst_say("stop path: finish gate %s after %.3f ms (= %08X): NO DDMA_FINISH; the channel is left as it is: power the PC off before the next command",
               ok ? "SLOW" : "REFUSED", dt, (unsigned)ca.Value);
      return;
    }
    ddst_say("stop path:   gate 00h = %08X in %.3f ms", (unsigned)ca.Value, dt);
  }
  ddst_say("stop path: DDMA_FINISH (mask, master clear, config read)");
  memset(&fr, 0, sizeof(fr));
  ioctl(h, IOCTL_IT8888_DDMA_FINISH, NULL, 0, &fr, sizeof(fr), &r);
  ddst_say("stop path:   finish cfg04=%08X retries=%u%s", fr.CfgCmdStatus, fr.ReadRetries,
           fr.CfgCmdStatus == 0xFFFFFFFFu ? " - IT8888 NOT RESPONDING: touch nothing, reboot" : "");
  if (!idle && (sbst_dead || !touched || !live)) sbst_strand_risk = 1;
  if (!idle && (sbst_dead || !touched || !live))
    ddst_say("stop path: the card's DREQ may still be pending under the masked channel: reboot before the next command");
}

/* Card-state marker (2026-12-12, after the 16:59 freeze).  A run that froze,
   stopped on a SLOW access, or could not rule out that the card still holds
   its DMA request may leave the PicoGUS holding DREQ1.  Its firmware has no
   ISA reset input, so a PC reset that keeps the card powered does not clear
   that; 16:59:47 (boot 56 s after the 16:28 freeze) hung inside the first
   DDMA_ARM of the new boot, a step the same binary passed at 16:27:36 after
   a full power-off.  No window read can test DREQ safely: in that state the
   window is what hangs.  So the marker file (next to the exe) is written
   before the first hardware access of every stage and removed only after a
   clean ending.  While it exists every stage refuses before touching
   anything; cardoff=1 records that the card has been without power since,
   and removes it.  No hardware access in any of this. */
static void sbst_marker_path(char *p, size_t n) {
  char *sl;
  DWORD k = GetModuleFileNameA(NULL, p, (DWORD)n);
  if (k == 0 || k >= n) { snprintf(p, n, "sb-card-dirty.txt"); return; }
  sl = strrchr(p, '\\');
  if (sl) ++sl; else sl = p;
  snprintf(sl, n - (size_t)(sl - p), "sb-card-dirty.txt");
}
static int sbst_marker_read(char *buf, size_t n) {
  char path[MAX_PATH];
  FILE *f;
  size_t k;
  sbst_marker_path(path, sizeof(path));
  f = isa8888_fopen(path, "rb");
  if (!f) return 0;
  k = fread(buf, 1, n - 1, f);
  buf[k] = 0;
  while (k && (buf[k - 1] == '\n' || buf[k - 1] == '\r')) buf[--k] = 0;
  fclose(f);
  return 1;
}
static void sbst_marker_set(unsigned stage, const char *logpath) {
  char path[MAX_PATH], line[600];
  SYSTEMTIME st;
  HANDLE f;
  DWORD w;
  int n;
  sbst_marker_path(path, sizeof(path));
  GetLocalTime(&st);
  n = snprintf(line, sizeof(line), "%04u-%02u-%02u %02u:%02u:%02u sb-step-test stage %u, log %s\r\n", st.wYear, st.wMonth,
               st.wDay, st.wHour, st.wMinute, st.wSecond, stage, logpath);
  f = CreateFileA(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH, NULL);
  if (f == INVALID_HANDLE_VALUE) { ddst_say("card-state marker: cannot write %s (error %lu)", path, GetLastError()); return; }
  if (n > 0) WriteFile(f, line, (DWORD)n, &w, NULL);
  FlushFileBuffers(f);
  CloseHandle(f);
}
static void sbst_marker_clear(void) {
  char path[MAX_PATH];
  sbst_marker_path(path, sizeof(path));
  DeleteFileA(path);
}

/* End-of-run health check (every stage): three raw config reads of 00h,
   each timed, 20 ms or FFFFFFFF stops.  A bad ending shows here as a SLOW
   line instead of as a freeze in the next command's preflight.  It cannot
   catch a hang that develops later. */
static int sbst_health(HANDLE h) {
  int k;
  if (sbst_dead) {
    ddst_say("health: skipped (a slow or refused access was already seen): reboot before the next command");
    return 1;
  }
  for (k = 1; k <= 3; ++k) {
    IT8888_CFG_ACCESS ca;
    DWORD r;
    double t0, dt;
    BOOL ok;
    int slow;
    memset(&ca, 0, sizeof(ca)); ca.Offset = 0; ca.Width = 4; ca.Reserved = IT8888_CFG_FLAG_RAW;
    t0 = sbst_ms();
    ok = DeviceIoControl(h, IOCTL_IT8888_CFG_READ, &ca, sizeof(ca), &ca, sizeof(ca), &r, NULL);
    dt = sbst_ms() - t0;
    ddst_say("health: raw config read %d of 3: 00h = %08X in %.3f ms", k, (unsigned)ca.Value, dt);
    slow = ok && sbst_slow(h, dt, "a config read");
    if (ok && !slow && ca.Value == 0xFFFFFFFFu && k == 1) {
      ddst_say("health:   FFFFFFFF fast on read 1: the known lost first config cycle after card I/O (not a failure)");
      continue;
    }
    if (!ok || slow || ca.Value == 0xFFFFFFFFu) {
      ddst_say("health: BAD (%s): do not run another command; reboot first",
               !ok ? "refused" : slow ? "slow" : "FFFFFFFF");
      sbst_dead = 1;
      return 1;
    }
  }
  ddst_say("health: OK (3 config reads, each under %.0f ms)", SBST_SLOW_MS);
  return 0;
}

/* Gate before every DDMA_ARM (2026-12-12, after 16:59:47 froze inside an ARM
   and 17:12:07 saw a 44 ms config read after card I/O): one timed raw config
   read of 00h.  A fast FFFFFFFF is the known lost first cycle after card I/O.
   20 ms or more, a refusal, or anything that is not fast means the IT8888 is
   in the state where window cycles time out (DDMA_LOCK_INVESTIGATION.md
   stage 10: ~50 ms each, the 9th never returned): stop before the ARM's 10
   chained accesses, and never touch the window again in this process. */
static int sbst_arm_gate(HANDLE h, const char *tag) {
  IT8888_CFG_ACCESS ca;
  DWORD r;
  double t0, dt;
  BOOL ok;
  ddst_say("%s gate: timed raw config read 00h before the DDMA window", tag);
  memset(&ca, 0, sizeof(ca)); ca.Offset = 0; ca.Width = 4; ca.Reserved = IT8888_CFG_FLAG_RAW;
  t0 = sbst_ms();
  ok = DeviceIoControl(h, IOCTL_IT8888_CFG_READ, &ca, sizeof(ca), &ca, sizeof(ca), &r, NULL);
  dt = sbst_ms() - t0;
  if (!ok || sbst_slow(h, dt, "a config read")) {
    ddst_say("%s gate: %s after %.3f ms (= %08X): NOT arming; no DDMA-window or card access from here on; reboot first",
             tag, ok ? "SLOW" : "REFUSED", dt, (unsigned)ca.Value);
    sbst_dead = 1; sbst_nowin = 1;
    return 1;
  }
  ddst_say("%s gate:   00h = %08X in %.3f ms%s", tag, (unsigned)ca.Value, dt,
           ca.Value == 0xFFFFFFFFu ? " (the known lost first cycle, fast)" : "");
  return 0;
}

static int sbst_arm(HANDLE h, unsigned ch, uint32_t n, const char *tag) {
  IT8888_DDMA_REQUEST q;
  IT8888_DDMA_STATUS st;
  DWORD r;
  memset(&q, 0, sizeof(q));
  q.Channel = (uint8_t)ch; q.Direction = IT8888_DIR_RAM_TO_ISA; q.BufferOffset = 0; q.Count = n;
  q.Flags = IT8888_DDMA_FLAG_MASTER_CLEAR | IT8888_DDMA_FLAG_NO_CFG_INIT;
  if (sbst_arm_gate(h, tag)) return 1;
  ddst_say("%s DDMA_ARM ch%u count %u (master clear, address/count/command/mode; channel stays masked)", tag, ch, (unsigned)n);
  if (!ioctl(h, IOCTL_IT8888_DDMA_ARM, &q, sizeof(q), &st, sizeof(st), &r)) { ddst_say("%s DDMA_ARM failed", tag); return 1; }
  ddst_say("%s DDMA_START (unmask: the channel goes live; the card asks only once its DSP command is complete)", tag);
  if (!ioctl(h, IOCTL_IT8888_DDMA_START, NULL, 0, &st, sizeof(st), &r)) { ddst_say("%s DDMA_START failed", tag); return 2; }
  return 0;
}

static int sbst_finish(HANDLE h, const char *tag) {
  IT8888_DDMA_FINISH_RESULT fr;
  IT8888_CFG_ACCESS ca;
  DWORD r;
  ddst_say("%s throw-away IT8888 config read, then DDMA_FINISH (mask, master clear, config read)", tag);
  if (r6_wpend && !r6_off)
    ddst_say("%s   rule 2 before rule 6: no guard read between the block end and the finish (the last card access, write %04X, is left as it is)", tag, r6_wport);
  memset(&ca, 0, sizeof(ca)); ca.Offset = 0; ca.Width = 4; ca.Reserved = IT8888_CFG_FLAG_RAW;
  r6_tc = 1;
  {
    double t0 = sbst_ms(), t1, t2;
    BOOL ok = DeviceIoControl(h, IOCTL_IT8888_CFG_READ, &ca, sizeof(ca), &ca, sizeof(ca), &r, NULL);
    t1 = sbst_ms();
    memset(&fr, 0, sizeof(fr));
    if (!ok || sbst_slow(h, t1 - t0, "a config read")) {
      /* 2026-12-12 19:51 froze here: the throw-away read is the gate.  After a
         slow or refused one, the FINISH (settle read, two window writes, up to
         20 config reads) is the chain that freezes the PC: none. */
      ddst_say("%s   finish gate: throw-away read %s after %.3f ms (= %08X): NO DDMA_FINISH, no more card or window access; "
               "the channel is left as it is: power the PC off before the next command",
               tag, ok ? "SLOW" : "REFUSED", t1 - t0, (unsigned)ca.Value);
      sbst_dead = 1; sbst_nowin = 1; sbst_strand_risk = 1;
      r6_tc = 0;
      return 1;
    }
    ioctl(h, IOCTL_IT8888_DDMA_FINISH, NULL, 0, &fr, sizeof(fr), &r);
    t2 = sbst_ms();
    r6_tc = 0;
    if (fr.CfgCmdStatus != 0xFFFFFFFFu) r6_wpend = 0; /* config cycles answered since that write: nothing pending */
    ddst_say("%s   finish: cfg04=%08X retries=%u cfg54=%08X auto_finish=%u (throw-away read %08X in %.3f ms, FINISH %.3f ms)%s", tag,
             fr.CfgCmdStatus, fr.ReadRetries, fr.Cfg54Before, fr.AutoFinishCount, (unsigned)ca.Value, t1 - t0, t2 - t1,
             fr.CfgCmdStatus == 0xFFFFFFFFu ? " - IT8888 NOT RESPONDING: stop, reboot" : "");
    if (sbst_slow(h, t2 - t1, "the finish")) {
      ddst_say("%s   finish: SLOW (20 ms or more): no more card or window access; reboot first", tag);
      sbst_dead = 1; sbst_nowin = 1;
    }
  }
  return fr.CfgCmdStatus == 0xFFFFFFFFu ? 1 : 0;
}

/* Wait `ms` from `from`, either off the bus or reading 2xEh every poll_ms
   (each read timed; lines not flushed one by one). */
/* poll_us: time between reads.  spin = 0: Sleep(poll_us / 1000) as the
   proven runs did (Sleep(1) is really about 16 ms on this PC); spin = 1
   (pollus=): spin on the performance counter, so 1000 us is 1 ms and 100 us
   is 0.1 ms.  The longest time between two reads is reported. */
static int sbst_wait(HANDLE h, uint16_t b, double from, double ms, unsigned poll_us, int spin, const char *tag) {
  unsigned polls = 0;
  uint8_t s = 0;
  double t, last = 0.0, gmax = 0.0;
  if (!poll_us) {
    ddst_say("%s nothing on the bus for %.0f ms", tag, from + ms - sbst_ms());
    while (sbst_ms() < from + ms) Sleep(1);
    return 0;
  }
  if (spin)
    ddst_say("%s reading %04X every %u us (spin-wait on the performance counter) for %.0f ms (lines not flushed one by one)",
             tag, (unsigned)(b + 0x0E), poll_us, from + ms - sbst_ms());
  else
    ddst_say("%s reading %04X every %u ms for %.0f ms (lines not flushed one by one)", tag, (unsigned)(b + 0x0E), poll_us / 1000u, from + ms - sbst_ms());
  ddst_flush = 0;
  while ((t = sbst_ms()) < from + ms) {
    if (polls && t - last > gmax) gmax = t - last;
    last = t;
    if (sbst_in(h, (uint16_t)(b + 0x0E), &s)) { ddst_flush = 1; return 1; }
    polls++;
    if (!spin) Sleep(poll_us / 1000u);
    else { double until = t + (double)poll_us / 1000.0; while (sbst_ms() < until) YieldProcessor(); }
  }
  ddst_flush = 1;
  ddst_say("%s %u reads of %04X, the last %02X; longest time between two reads %.3f ms", tag, polls, (unsigned)(b + 0x0E), s, gmax);
  return 0;
}

/* ---- gapless stage 7 variants (2026-12-12, not yet run on hardware) ----
   Continuous-phase square wave: the sample index n runs on across every
   buffer write, so a restart or a refill never jumps the waveform. */
typedef struct sbst_gen {
  double phase, fa, fb; /* fb != fa: the pitch alternates fa / fb each second */
  uint32_t n, rate;
  int stereo;           /* stereo=1|2: bytes L, R, L, R...; 9 s cycle: 3 s left fa, 3 s right fb, 3 s both */
  double ph_r;
  int sb16;             /* sb16=1..4: rate is the byte rate; frames of 1/2/2/4 bytes (see sbst_gen_sb16) */
  int16_t cl, cr;       /* sb16: the current frame's left / right sample */
} sbst_gen;

/* sb16= (2026-12-14, NOT YET RUN ON THE CARD): SB16 frames.  1: 8-bit
   unsigned mono (C6h mode 00h), 2: 16-bit signed mono (B6h mode 10h),
   3: 8-bit unsigned stereo (C6h mode 20h), 4: 16-bit signed stereo (B6h
   mode 30h).  16-bit little-endian, left first (PicoGUS v4.1.1 sbdsp.cpp
   takes one whole frame per DMA event).  Square wave at half scale, as the
   8-bit stages (40h/C0h); mono alternates fa / fb each second, stereo the
   9 s cycle of stereo=. */
static uint8_t sbst_gen_sb16(sbst_gen *g) {
  unsigned w16 = (g->sb16 == 2 || g->sb16 == 4), st = (g->sb16 >= 3);
  unsigned bpf = (w16 ? 2u : 1u) * (st ? 2u : 1u), k = g->n % bpf, ch, bi;
  uint32_t frame = g->n / bpf, fr = g->rate / bpf;
  int16_t v;
  if (!fr) fr = 1;
  if (!k) {
    if (st) {
      uint32_t seg = (frame / fr) % 9u / 3u;
      g->cl = seg != 1 ? (g->phase < 0.5 ? -0x4000 : 0x4000) : 0;
      g->cr = seg != 0 ? (g->ph_r < 0.5 ? -0x4000 : 0x4000) : 0;
      g->phase += g->fa / (double)fr; while (g->phase >= 1.0) g->phase -= 1.0;
      g->ph_r += g->fb / (double)fr; while (g->ph_r >= 1.0) g->ph_r -= 1.0;
    } else {
      double f = ((frame / fr) & 1u) ? g->fb : g->fa;
      g->cl = g->cr = g->phase < 0.5 ? -0x4000 : 0x4000;
      g->phase += f / (double)fr; while (g->phase >= 1.0) g->phase -= 1.0;
    }
  }
  ch = st ? k / (w16 ? 2u : 1u) : 0u;
  bi = w16 ? k % 2u : 0u;
  v = ch ? g->cr : g->cl;
  g->n++;
  if (!w16) return (uint8_t)(0x80 + v / 256);
  return bi ? (uint8_t)((uint16_t)v >> 8) : (uint8_t)((uint16_t)v & 0xFFu);
}

/* stereo=: SB Pro interleaved 8-bit stereo, the first byte of each pair the
   left channel (Creative's SB Pro order; PicoGUS v4.1.1 sbdsp.cpp packs the
   pair as one frame, comment "L at [23:16], R at [31:24]": the recording
   decides).  Each channel its own continuous phase; 80h = silence. */
static uint8_t sbst_gen_stereo(sbst_gen *g) {
  uint32_t frame = g->n >> 1, fr = g->rate / 2u, seg = (frame / (fr ? fr : 1u)) % 9u / 3u;
  int right = (int)(g->n & 1u);
  uint8_t v = 0x80;
  if (!right) {
    if (seg != 1) v = g->phase < 0.5 ? 0x40 : 0xC0;
    g->phase += g->fa / (double)fr;
    while (g->phase >= 1.0) g->phase -= 1.0;
  } else {
    if (seg != 0) v = g->ph_r < 0.5 ? 0x40 : 0xC0;
    g->ph_r += g->fb / (double)fr;
    while (g->ph_r >= 1.0) g->ph_r -= 1.0;
  }
  g->n++;
  return v;
}

static uint8_t sbst_gen_next(sbst_gen *g) {
  if (g->sb16) return sbst_gen_sb16(g);
  if (g->stereo) return sbst_gen_stereo(g);
  double f = ((g->n / g->rate) & 1u) ? g->fb : g->fa;
  uint8_t v = g->phase < 0.5 ? 0x40 : 0xC0;
  g->phase += f / (double)g->rate;
  while (g->phase >= 1.0) g->phase -= 1.0;
  g->n++;
  return v;
}

/* Generate samples g->n .. upto-1 into the host buffer at offset n % ring.
   Host memory only (DMA_WRITE copies into the common buffer): no IT8888 or
   card access. */
static int sbst_fill(HANDLE h, IT8888_DMA_WRITE *wr, sbst_gen *g, uint32_t upto, uint32_t ring) {
  DWORD r;
  while (g->n < upto) {
    uint32_t at = g->n % ring, len = upto - g->n, i;
    if (len > ring - at) len = ring - at;
    for (i = 0; i < len; ++i) wr->Data[i] = sbst_gen_next(g);
    wr->Offset = at; wr->Count = len;
    {
      double t0 = sbst_ms();
      BOOL ok = ioctl(h, IOCTL_IT8888_DMA_WRITE, wr, sizeof(*wr), NULL, 0, &r);
      sbtr_add('M', (uint16_t)at, 0, len, t0, sbst_ms() - t0);
      if (!ok) { ddst_say("DMA_WRITE of %u bytes at %u failed: stopping", (unsigned)len, (unsigned)at); return 1; }
    }
  }
  return 0;
}

/* Arm the ring with 8237 auto-initialize.  via_driver: the driver sets mode
   bit 4 (IT8888_DDMA_FLAG_AUTOINIT, feature 08h).  Otherwise the installed
   driver arms as usual (mode 49h, channel masked) and this writes the mode
   register once more with bit 4 added (59h), after a throw-away config read,
   then DDMA_START unmasks.  1 = arm refused (nothing live), 2 = stop path. */
static int sbst_arm_ai(HANDLE h, unsigned ch, uint32_t n, int via_driver, const char *tag) {
  IT8888_DDMA_REQUEST q;
  IT8888_DDMA_STATUS st;
  DWORD r;
  uint8_t mode = (uint8_t)(0x40u | 0x10u | 0x08u | (ch & 3u)); /* single, auto-init, read (RAM->ISA) */
  uint16_t mp = (uint16_t)((ch == 3 ? 0x83B0u : 0x8390u) + 0x0Bu);   /* the DDMA base that preflight checked + mode */
  memset(&q, 0, sizeof(q));
  q.Channel = (uint8_t)ch; q.Direction = IT8888_DIR_RAM_TO_ISA; q.BufferOffset = 0; q.Count = n;
  q.Flags = IT8888_DDMA_FLAG_MASTER_CLEAR | IT8888_DDMA_FLAG_NO_CFG_INIT | (via_driver ? IT8888_DDMA_FLAG_AUTOINIT : 0u);
  if (sbst_arm_gate(h, tag)) return 1;
  ddst_say("%s DDMA_ARM ch%u count %u%s (master clear, address/count/command/mode; channel stays masked)", tag, ch, (unsigned)n,
           via_driver ? " with the driver's auto-init flag (mode 59h)" : " (mode 49h, as always)");
  if (!ioctl(h, IOCTL_IT8888_DDMA_ARM, &q, sizeof(q), &st, sizeof(st), &r)) { ddst_say("%s DDMA_ARM failed", tag); return 1; }
  if (!via_driver) {
    IT8888_CFG_ACCESS ca;
    double t0, dt;
    BOOL ok;
    ddst_say("%s throw-away IT8888 config read (settle) before the one DDMA-window write", tag);
    memset(&ca, 0, sizeof(ca)); ca.Offset = 0; ca.Width = 4; ca.Reserved = IT8888_CFG_FLAG_RAW;
    t0 = sbst_ms();
    ok = DeviceIoControl(h, IOCTL_IT8888_CFG_READ, &ca, sizeof(ca), &ca, sizeof(ca), &r, NULL);
    dt = sbst_ms() - t0;
    ddst_say("%s   config 00h = %08X in %.3f ms (the value does not matter; FFFFFFFF is the known lost first read)", tag, (unsigned)ca.Value, dt);
    if (!ok || sbst_slow(h, dt, "a config read")) { ddst_say("%s   config read %s: stopping (armed but masked, card not started: no FINISH, the window is not touched again)", tag, ok ? "SLOW" : "refused"); sbst_dead = 1; sbst_nowin = 1; return 2; }
    ddst_say("%s write %04X = %02X: 8237 mode register again, auto-initialize added (channel still masked)", tag, (unsigned)mp, mode);
    if (sbst_out(h, mp, mode)) return 2;
  }
  ddst_say("%s DDMA_START (unmask: the channel goes live and now reloads itself at every terminal count)", tag);
  if (!ioctl(h, IOCTL_IT8888_DDMA_START, NULL, 0, &st, sizeof(st), &r)) { ddst_say("%s DDMA_START failed", tag); return 2; }
  return 0;
}

/* Fast re-arm: throw-away config read, FINISH, ARM, START back to back with
   no log line in between (the line before says so; times are logged after).
   t[0..4]: before the config read, after it, after FINISH, after ARM, after
   START.  0 = live again, 1 = IT8888 not responding after FINISH (touch
   nothing), 2 = ARM or START failed (stop path), 3 = the throw-away read was
   slow or refused, so no FINISH was sent (finish gate). */
static int sbst_rearm_quiet(HANDLE h, unsigned ch, uint32_t n, double t[5], IT8888_DDMA_FINISH_RESULT *fr) {
  IT8888_CFG_ACCESS ca;
  IT8888_DDMA_REQUEST q;
  IT8888_DDMA_STATUS st;
  DWORD r;
  memset(&ca, 0, sizeof(ca)); ca.Offset = 0; ca.Width = 4; ca.Reserved = IT8888_CFG_FLAG_RAW;
  memset(fr, 0, sizeof(*fr));
  memset(&q, 0, sizeof(q));
  q.Channel = (uint8_t)ch; q.Direction = IT8888_DIR_RAM_TO_ISA; q.BufferOffset = 0; q.Count = n;
  q.Flags = IT8888_DDMA_FLAG_MASTER_CLEAR | IT8888_DDMA_FLAG_NO_CFG_INIT;
  t[0] = sbst_ms();
  r6_tc = 1;
  if (!DeviceIoControl(h, IOCTL_IT8888_CFG_READ, &ca, sizeof(ca), &ca, sizeof(ca), &r, NULL) ||
      sbst_slow(h, (t[1] = sbst_ms()) - t[0], "a config read")) {
    /* finish gate: no FINISH after a slow or refused throw-away read */
    t[1] = t[2] = t[3] = t[4] = sbst_ms();
    fr->CfgCmdStatus = 0xFFFFFFFFu;
    sbst_dead = 1; sbst_nowin = 1; sbst_strand_risk = 1;
    r6_tc = 0;
    return 3;
  }
  ioctl(h, IOCTL_IT8888_DDMA_FINISH, NULL, 0, fr, sizeof(*fr), &r);
  r6_tc = 0;
  if (fr->CfgCmdStatus != 0xFFFFFFFFu) r6_wpend = 0; /* config cycles answered since that write */
  t[2] = sbst_ms();
  if (fr->CfgCmdStatus == 0xFFFFFFFFu) { t[3] = t[4] = t[2]; return 1; }
  if (!ioctl(h, IOCTL_IT8888_DDMA_ARM, &q, sizeof(q), &st, sizeof(st), &r)) { t[3] = t[4] = sbst_ms(); return 2; }
  t[3] = sbst_ms();
  if (!ioctl(h, IOCTL_IT8888_DDMA_START, NULL, 0, &st, sizeof(st), &r)) { t[4] = sbst_ms(); return 2; }
  t[4] = sbst_ms();
  return 0;
}

/* Read-only preflight.  1 = refuse. */
static int sbst_preflight(HANDLE h, unsigned ch, int need_dma, unsigned force, uint32_t need_bytes) {
  char m[256];
  int re = ddst_reinstalled(h, m, sizeof(m)), ok = 1;
  uint32_t f;
  IT8888_INFO inf;
  IT8888_CFG_ACCESS c58 = {0x58, 4, 0, 0}, c5c = {0x5C, 4, 0, 0}, c60 = {0x60, 4, 0, 0};
  DWORD r;
  ddst_say("preflight: %s", m);
  f = ddst_features(h);
  if ((f & 3u) != 3u && !force) { ddst_say("preflight: FAIL - driver features %08X lack the config settle bits 00000003 (install the settle driver)", f); ok = 0; }
  if (re == 1 && !force) { ddst_say("preflight: FAIL - driver reinstalled after this power-on, or the card was not reset after a hibernation or Fast Startup (see above)"); ok = 0; }
  if (re < 0 && !force) { ddst_say("preflight: FAIL - cannot tell when the driver was installed (force=1 to run anyway)"); ok = 0; }
  memset(&inf, 0, sizeof(inf));
  cfg_settle(h);
  if (!ioctl(h, IOCTL_IT8888_GET_INFO, NULL, 0, &inf, sizeof(inf), &r) ||
      !ioctl(h, IOCTL_IT8888_CFG_READ, &c58, sizeof(c58), &c58, sizeof(c58), &r) ||
      !ioctl(h, IOCTL_IT8888_CFG_READ, &c5c, sizeof(c5c), &c5c, sizeof(c5c), &r) ||
      !ioctl(h, IOCTL_IT8888_CFG_READ, &c60, sizeof(c60), &c60, sizeof(c60), &r)) {
    ddst_say("preflight: FAIL - cannot read the IT8888 config");
    return 1;
  }
  ddst_say("preflight: cmd/status=%08X cfg40=%08X cfg44=%08X cfg48=%08X cfg4C=%08X cfg50=%08X cfg54=%08X cfg58=%08X cfg5C=%08X cfg60=%08X ddma ch%u base=%04X started=%u",
           inf.PciCommandStatus, inf.Cfg40, inf.Cfg44, inf.Cfg48, inf.Cfg4C, inf.Cfg50, inf.Cfg54,
           (unsigned)c58.Value, (unsigned)c5c.Value, (unsigned)c60.Value, ch, inf.DdmaBase[ch], inf.Started);
  if (inf.PciCommandStatus == 0xFFFFFFFFu || (uint32_t)c58.Value == 0xFFFFFFFFu) { ddst_say("preflight: FAIL - config reads all ones: the IT8888 is not answering, reboot"); return 1; }
  if ((inf.PciCommandStatus & 0x7) != 0x7) { ddst_say("preflight: FAIL - IT8888 command register lacks I/O, memory or bus master"); ok = 0; }
  if (inf.Cfg40 != 0x83918381u || inf.Cfg44 != 0x83B183A1u || inf.Cfg48 != 0x83D30000u ||
      inf.Cfg4C != 0x83F383E3u || inf.Cfg50 != 0x01FFF023u || inf.Cfg54 != 0x8C003F3Fu) {
    ddst_say("preflight: FAIL - cfg40-54 differ from what init writes (83918381 83B183A1 83D30000 83F383E3 01FFF023 8C003F3F)"); ok = 0; }
  {
    int w58 = isa8888_cfg_pos_covers((uint32_t)c58.Value, 0x8220, 16), w5c = isa8888_cfg_pos_covers((uint32_t)c5c.Value, 0x8220, 16);
    if (!w58 && !w5c && !isa8888_cfg_pos_covers((uint32_t)c60.Value, 0x8220, 16)) {
      ddst_say("preflight: FAIL - no window has SB 220h-22Fh at 8220h (cfg58, 5C, 60): run dev_sb_setup.ps1 once this boot"); ok = 0; }
    else ddst_say("preflight: 8220-822F mapped by cfg%s", w58 ? "58" : w5c ? "5C" : "60");
  }
  if (!inf.Started) { ddst_say("preflight: FAIL - driver not started"); ok = 0; }
  if (need_dma) {
    IT8888_DMA_INFO di;
    unsigned db = ch == 3 ? 0x83B0u : 0x8390u;
    if (inf.DdmaBase[ch] != db) { ddst_say("preflight: FAIL - unexpected DDMA base %04X for ch%u (%04X expected)", inf.DdmaBase[ch], ch, db); ok = 0; }
    memset(&di, 0, sizeof(di));
    if (!ioctl(h, IOCTL_IT8888_DMA_INFO, NULL, 0, &di, sizeof(di), &r) || di.Size < need_bytes ||
        di.LogicalAddress == 0 || di.LogicalAddress + di.Size > 0x01000000ull) {
      ddst_say("preflight: FAIL - no DMA buffer below 16 MB of at least %u bytes: run `it8888ctl dma-alloc-low 65536` first", (unsigned)need_bytes);
      ok = 0;
    } else {
      ddst_say("preflight: DMA buffer %u bytes at 0x%llx", di.Size, (unsigned long long)di.LogicalAddress);
    }
  }
  if (!ok) return 1;
  ddst_say("preflight: OK");
  return 0;
}

/* 8-bit unsigned square wave, `hz` at `rate`, amplitude +-40h around 80h. */
static void sbst_tone(uint8_t *d, uint32_t n, uint32_t rate, uint32_t hz) {
  uint32_t half = rate / (2u * hz), i;
  if (!half) half = 1;
  for (i = 0; i < n; ++i) d[i] = ((i / half) & 1u) ? 0xC0 : 0x40;
}

/* pgus-check (added 2026-12-12): read-only PicoGUS control-port check for
 * pgus_set_sb_mode_safe.ps1.  Knock (CCh to ctrl), select, read: protocol,
 * firmware string, boot mode, SB port/type/IRQ/DMA.  Every access is timed
 * and logged (flushed) before it runs; a refused access or one of 20 ms or
 * more stops at once (exit 1).  Exit 4 if the card looks absent (protocol
 * or the whole firmware string reads FFh).  Writes nothing but the knock and
 * the register selects, which change no setting (picogus.cpp v4.1.1
 * select_picogus only resets the string read index). */
static int pgck_sel(HANDLE h, uint16_t ctrl, uint8_t cmd, const char *what) {
  ddst_say("select %02X (%s): write %04X = CC, then %04X = %02X", cmd, what, ctrl, ctrl, cmd);
  if (sbst_out(h, ctrl, 0xCC)) return 1;
  return sbst_out(h, ctrl, cmd);
}
static int pgck_rd(HANDLE h, uint16_t port, uint8_t *v, const char *what) {
  ddst_say("read %04X (%s)", port, what);
  if (sbst_in(h, port, v)) return 1;
  ddst_say("  %04X = %02X", port, *v);
  return 0;
}
static int cmd_pgus_check(HANDLE h, int ac, char **av) {
  uint16_t ctrl = 0x81D0;
  char logpath[MAX_PATH] = "", fw[48];
  uint8_t proto = 0, mode = 0, lo = 0, hi = 0, type = 0, irq = 0, dma = 0, c = 0;
  unsigned i, n = 0, ff = 0;
  int a, rc = 1;
  static const char *const mn[8] = {"invalid", "GUS", "AdLib", "MPU", "PSG", "SB", "USB", "NE2000"};
  for (a = 2; a < ac; ++a) {
    if (!strncmp(av[a], "log=", 4)) snprintf(logpath, sizeof(logpath), "%s", av[a] + 4);
    else if (!strncmp(av[a], "ctrl=", 5)) ctrl = (uint16_t)u32(av[a] + 5);
    else { fprintf(stderr, "pgus-check [ctrl=0x81D0|0x85D0] [log=path]\n"); return 2; }
  }
  if (ctrl != 0x81D0 && ctrl != 0x85D0) { fprintf(stderr, "ctrl must be 0x85D0 (after `it8888ctl setup`) or 0x81D0 (cfg60 = E20081D0)\n"); return 2; }
  if (!logpath[0]) {
    SYSTEMTIME st;
    GetLocalTime(&st);
    snprintf(logpath, sizeof(logpath), "pgus-check-%04u%02u%02u-%02u%02u%02u.log", st.wYear, st.wMonth, st.wDay,
             st.wHour, st.wMinute, st.wSecond);
  }
  ddst_log = CreateFileA(logpath, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS,
                         FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH, NULL);
  if (ddst_log == INVALID_HANDLE_VALUE) { fprintf(stderr, "cannot create %s\n", logpath); return 1; }
  ddst_flush = 1;
  sbst_dead = 0;
  QueryPerformanceFrequency(&ddst_qpf);
  QueryPerformanceCounter(&ddst_t0);
  ddst_say("pgus-check: read-only PicoGUS control port check at %04X (log %s, flushed before every step)", ctrl, logpath);
  memset(fw, 0, sizeof(fw));
  if (pgck_sel(h, ctrl, 0x01, "protocol") || pgck_rd(h, (uint16_t)(ctrl + 2), &proto, "protocol")) goto out;
  if (proto == 0xFF) { ddst_say("protocol reads FF: no PicoGUS answers at %04X (is its window open?)", ctrl); rc = 4; goto out; }
  if (pgck_sel(h, ctrl, 0x02, "firmware string")) goto out;
  for (i = 0; i < sizeof(fw) - 1; ++i) {
    if (pgck_rd(h, (uint16_t)(ctrl + 2), &c, "firmware string byte")) goto out;
    if (c == 0) break;
    if (c == 0xFF) ff++;
    fw[n++] = (c >= 32 && c < 127) ? (char)c : '.';
  }
  if (n && ff == n) { ddst_say("firmware string is all FF: no PicoGUS answers"); rc = 4; goto out; }
  if (pgck_sel(h, ctrl, 0x03, "boot mode") || pgck_rd(h, (uint16_t)(ctrl + 2), &mode, "boot mode")) goto out;
  if (pgck_sel(h, ctrl, 0x06, "SB port") || pgck_rd(h, (uint16_t)(ctrl + 1), &lo, "SB port low") ||
      pgck_rd(h, (uint16_t)(ctrl + 2), &hi, "SB port high")) goto out;
  if (pgck_sel(h, ctrl, 0x31, "SB type") || pgck_rd(h, (uint16_t)(ctrl + 2), &type, "SB type")) goto out;
  if (pgck_sel(h, ctrl, 0x32, "SB IRQ") || pgck_rd(h, (uint16_t)(ctrl + 2), &irq, "SB IRQ")) goto out;
  if (pgck_sel(h, ctrl, 0x33, "SB DMA") || pgck_rd(h, (uint16_t)(ctrl + 2), &dma, "SB DMA")) goto out;
  rc = 0;
out:
  /* Machine-readable summary for the script (also in the log). */
  ddst_say("PGUS protocol=%u", proto);
  ddst_say("PGUS fwstring=%s", fw);
  ddst_say("PGUS bootmode=%u (%s)", mode, mode < 8 ? mn[mode] : "?");
  ddst_say("PGUS sbport=%03X sbtype=%u sbirq=%u sbdma=%u", (unsigned)(lo | (hi << 8)), type, irq, dma);
  ddst_say("end: pgus-check %s", rc == 0 ? "OK, nothing written" : rc == 4 ? "NO CARD ANSWERING, nothing written" : "STOPPED on an error, nothing written");
  CloseHandle(ddst_log);
  ddst_log = INVALID_HANDLE_VALUE;
  return rc;
}
/* =====================================================================
 * sb-step-test 2 probe=each|end cfgafter=N (added 2026-12-12 after two
 * freezes): stage 3 hung twice in its preflight, on the first IT8888
 * config read of a new run that followed stage 2's SB DSP traffic.
 *
 * probe=each: instead of stage 2's usual DSP routine, the stage 2 card
 *   accesses one at a time in a fixed order, each followed by a config
 *   check: (i) raw config read of 00h (IT8888_CFG_FLAG_RAW: exactly one
 *   config cycle, no driver settle read), (ii) raw read of 00h again,
 *   (iii) raw read of 04h.  Every operation is logged (flushed) before it
 *   runs and its value and duration after.  All-ones on (i) is the known
 *   lost-first-config-cycle effect: logged, not a failure.  All-ones on (ii)
 *   or (iii), a refusal, or 20 ms or more stops the run at once, with no
 *   further card or config access.
 * probe=end: stage 2 as usual, then one config check (i)-(iii).
 * cfgafter=N: afterwards, if everything passed, the preflight's exact read
 *   sequence (settle read, GET_INFO, config 58h/5Ch/60h, all through the
 *   driver's settle path) at once and then once a second, N+1 times in all
 *   (N in 0..120), each IOCTL logged before it runs.  Same stop rules.
 * Without probe= and cfgafter= stage 2 is unchanged.
 * ===================================================================== */
static int sbpr_cfg(HANDLE h, uint16_t off, int raw, int first, const char *name, uint32_t *out) {
  IT8888_CFG_ACCESS c;
  DWORD r = 0;
  double t0, dt;
  BOOL ok;
  memset(&c, 0, sizeof(c));
  c.Offset = off; c.Width = 4; c.Reserved = raw ? (uint8_t)IT8888_CFG_FLAG_RAW : 0;
  ddst_say("  cfg %s: %s config read %02Xh", name, raw ? "raw (one cycle)" : "driver-path (settle read + read)", off);
  t0 = sbst_ms();
  ok = DeviceIoControl(h, IOCTL_IT8888_CFG_READ, &c, sizeof(c), &c, sizeof(c), &r, NULL);
  dt = sbst_ms() - t0;
  if (!ok) { ddst_say("  cfg %s: REFUSED by the driver (error %lu) after %.3f ms: stopping", name, GetLastError(), dt); sbst_dead = 1; return 1; }
  if (out) *out = c.Value;
  if (dt >= SBST_SLOW_MS) { ddst_say("  cfg %s: SLOW %.3f ms (= %08X): stopping, no more card or config access", name, dt, (unsigned)c.Value); sbst_dead = 1; return 1; }
  if (c.Value == 0xFFFFFFFFu && first) { ddst_say("  cfg %s: = FFFFFFFF in %.3f ms (the known lost first config cycle after I/O; not a failure)", name, dt); return 0; }
  if (c.Value == 0xFFFFFFFFu) { ddst_say("  cfg %s: = FFFFFFFF in %.3f ms, not the first read: the IT8888 is not answering: stopping", name, dt); sbst_dead = 1; return 1; }
  ddst_say("  cfg %s: = %08X in %.3f ms", name, (unsigned)c.Value, dt);
  return 0;
}
/* Config check (i)-(iii) after one card access. */
static int sbpr_check(HANDLE h, const char *after) {
  ddst_say("  config check after %s", after);
  if (sbpr_cfg(h, 0x00, 1, 1, "(i)", NULL)) return 1;
  if (sbpr_cfg(h, 0x00, 1, 0, "(ii)", NULL)) return 1;
  return sbpr_cfg(h, 0x04, 1, 0, "(iii)", NULL);
}
/* One logged card access, with its value and duration. */
static int sbpr_io(HANDLE h, int wr, uint16_t port, uint8_t wv, uint8_t *rv, const char *what) {
  double t0, dt;
  uint8_t v = 0;
  if (wr) ddst_say("card: write %04X = %02X (%s)", port, wv, what);
  else ddst_say("card: read %04X (%s)", port, what);
  t0 = sbst_ms();
  if (wr ? sbst_out(h, port, wv) : sbst_in(h, port, &v)) return 1;
  dt = sbst_ms() - t0;
  if (wr) ddst_say("card:   done in %.3f ms", dt);
  else ddst_say("card:   %04X = %02X in %.3f ms", port, v, dt);
  if (rv) *rv = v;
  return 0;
}
/* probe=each: the stage 2 accesses one by one. */
static int sbpr_each(HANDLE h, uint16_t b) {
  uint8_t v = 0, maj = 0, min = 0;
  char tag[64];
#define SBPR_STEP(WR, OFF, WV, RV, WHAT) do { \
    if (sbpr_io(h, WR, (uint16_t)(b + (OFF)), WV, RV, WHAT)) return 1; \
    snprintf(tag, sizeof(tag), "%s %04X", (WR) ? "write" : "read", (unsigned)(b + (OFF))); \
    if (sbpr_check(h, tag)) return 1; } while (0)
  SBPR_STEP(0, 0x0E, 0, &v, "DSP read status");
  SBPR_STEP(1, 0x06, 0x01, NULL, "DSP reset on");
  SBPR_STEP(1, 0x06, 0x00, NULL, "DSP reset off");
  SBPR_STEP(0, 0x0E, 0, &v, "DSP read status, bit 7 expected set");
  if (!(v & 0x80)) ddst_say("note: %04X bit 7 clear: the DSP has no data yet (the next read is done anyway)", (unsigned)(b + 0x0E));
  SBPR_STEP(0, 0x0A, 0, &v, "reset answer, AAh expected");
  if (v != 0xAA) {
    ddst_say("NO SB DSP: the reset answer was %02X instead of AA: nothing more is sent to the card", v);
    return 4;
  }
  SBPR_STEP(0, 0x0C, 0, &v, "DSP write status, bit 7 expected clear");
  if (v & 0x80) { ddst_say("DSP write status %02X: not ready for a command: stopping before E1h", v); return 1; }
  SBPR_STEP(1, 0x0C, 0xE1, NULL, "DSP command E1h (version)");
  SBPR_STEP(0, 0x0E, 0, &v, "DSP read status, bit 7 expected set");
  SBPR_STEP(0, 0x0A, 0, &maj, "version major");
  SBPR_STEP(0, 0x0E, 0, &v, "DSP read status, bit 7 expected set");
  SBPR_STEP(0, 0x0A, 0, &min, "version minor");
#undef SBPR_STEP
  ddst_say("DSP version %u.%02u (%s)", maj, min,
           maj == 1 ? "SB 1.x" : maj == 2 ? "SB 2.0" : maj == 3 ? "SB Pro" : maj == 4 ? "SB16" : "unexpected"); /* PicoGUS CMD_SBTYPE 31h sets it */
  return 0;
}
/* cfgafter=N: the preflight's read sequence, N+1 times, one second apart. */
static int sbpr_after(HANDLE h, unsigned n) {
  unsigned k;
  for (k = 0; k <= n; ++k) {
    IT8888_INFO inf;
    DWORD r = 0;
    double t0, dt;
    uint32_t v58 = 0, v5c = 0, v60 = 0;
    if (k) Sleep(1000);
    ddst_say("cfgafter %u/%u: the preflight's config reads (after %u s)", k, n, k);
    if (sbpr_cfg(h, 0x00, 0, 1, "settle", NULL)) return 1;
    ddst_say("  GET_INFO (driver: 7 config reads 04h, 40h-54h, each with its settle read)");
    memset(&inf, 0, sizeof(inf));
    t0 = sbst_ms();
    if (!DeviceIoControl(h, IOCTL_IT8888_GET_INFO, NULL, 0, &inf, sizeof(inf), &r, NULL)) {
      ddst_say("  GET_INFO: REFUSED (error %lu): stopping", GetLastError()); sbst_dead = 1; return 1; }
    dt = sbst_ms() - t0;
    if (dt >= SBST_SLOW_MS) { ddst_say("  GET_INFO: SLOW %.3f ms: stopping", dt); sbst_dead = 1; return 1; }
    ddst_say("  GET_INFO: cmd/status=%08X cfg40=%08X cfg54=%08X in %.3f ms", inf.PciCommandStatus, inf.Cfg40, inf.Cfg54, dt);
    if (inf.PciCommandStatus == 0xFFFFFFFFu || inf.Cfg40 == 0xFFFFFFFFu) { ddst_say("  GET_INFO: all ones: the IT8888 is not answering: stopping"); sbst_dead = 1; return 1; }
    if (sbpr_cfg(h, 0x58, 0, 0, "58h", &v58) || sbpr_cfg(h, 0x5C, 0, 0, "5Ch", &v5c) || sbpr_cfg(h, 0x60, 0, 0, "60h", &v60)) return 1;
  }
  return 0;
}

/* =====================================================================
 * port-cfg-probe <port> [write=<val>] [log=path] [force=0|1]
 * (added 2026-12-12): ONE card access, then the config check (i)-(iii).
 * After `sb-step-test 2 probe=each` showed that one read of 822E in SB mode
 * makes the next raw config read of the IT8888 take 45 ms (all ones),
 * where GUS mode loses that read in well under a millisecond.
 *
 *   1. Preflight, read-only and logged: driver features, reinstall check,
 *      settle read, GET_INFO, config 58h/5Ch/60h.  It names the window that
 *      maps <port> (or "none: subtractive decode").  It needs the settle
 *      driver and this boot's init (cfg40-54), and refuses all ones.  It
 *      does not insist on any window: it works in GUS or SB mode.
 *   2. ONE access: a byte read of <port>, or a byte write of <val>.
 *   3. (i) raw config read 00h, (ii) raw 00h, (iii) raw 04h, each logged
 *      before it runs and with value and duration after.  All ones on (i)
 *      is the known lost first cycle; 20 ms or more, a refusal, or all ones
 *      on (ii)/(iii) stops at once.  Nothing else touches the hardware.
 * <port> must be in 8000-8FFF and outside the DDMA window 8380-83FF.
 * Exit: 0 = all fast, 1 = slow / refused / not answering, 2 = bad args,
 * 3 = preflight refused (nothing sent to the card).
 * ===================================================================== */
static int pc_rd32(HANDLE h, uint8_t b, uint8_t d, uint8_t f, uint8_t off, uint32_t *v);
/* status=1: status registers of the root port 0:28.3 and of the IT8893 on its
   secondary bus (2:0.0).  Plain config reads on buses 0 and 2 through the
   driver's HAL path (the same reads ddma-precheck has made since 02:31); the
   IT8888 on bus 3 is not touched.  Each read is timed; 20 ms or more stops. */
static int pcp_status(HANDLE h, const char *when, int bus0only) {
  static const struct { uint8_t dev, off; const char *name; } rp[] = {
    { 0, 0x04, "RP 04h command/status" }, { 0, 0x18, "RP 18h buses" }, { 0, 0x1C, "RP 1Ch I/O base/secondary status" },
    { 0, 0x48, "RP 48h PCIe device control/status" }, { 0, 0x68, "RP 68h device control 2" },
    { 0, 0x50, "RP 50h link control/status" }, { 0, 0x60, "RP 60h root status" },
  };
  uint32_t v[7] = {0}, sec = 2, iv[3] = {0};
  unsigned k;
  double t0, dt;
  ddst_say("status (%s): root port 0:28.3%s", when, bus0only ? " only (bus 0; the IT8893 and IT8888 are not read after a slow read)" : " and IT8893 (buses 0 and 2 only; the IT8888 is not read)");
  for (k = 0; k < 7; ++k) {
    t0 = sbst_ms();
    if (!pc_rd32(h, 0, 28, 3, rp[k].off, &v[k])) { ddst_say("  %s: read failed: stopping", rp[k].name); return 1; }
    dt = sbst_ms() - t0;
    if (dt >= SBST_SLOW_MS) { ddst_say("  %s = %08X SLOW %.3f ms: stopping", rp[k].name, (unsigned)v[k], dt); return 1; }
  }
  sec = (v[1] >> 8) & 0xFFu;
  ddst_say("  RP status %04X: recv-master-abort=%u recv-target-abort=%u signaled-SERR=%u", (unsigned)(v[0] >> 16),
           (unsigned)((v[0] >> 29) & 1), (unsigned)((v[0] >> 28) & 1), (unsigned)((v[0] >> 30) & 1));
  ddst_say("  RP secondary status %04X: recv-master-abort=%u recv-target-abort=%u recv-SERR=%u (bus %u)", (unsigned)(v[2] >> 16),
           (unsigned)((v[2] >> 29) & 1), (unsigned)((v[2] >> 28) & 1), (unsigned)((v[2] >> 30) & 1), (unsigned)sec);
  ddst_say("  RP device status %04X: corr=%u nonfatal=%u fatal=%u unsupported-req=%u transaction-pending=%u", (unsigned)(v[3] >> 16),
           (unsigned)((v[3] >> 16) & 1), (unsigned)((v[3] >> 17) & 1), (unsigned)((v[3] >> 18) & 1), (unsigned)((v[3] >> 19) & 1),
           (unsigned)((v[3] >> 21) & 1));
  ddst_say("  RP device control 2 %04X: completion timeout value %u, disabled=%u", (unsigned)(v[4] & 0xFFFF), (unsigned)(v[4] & 0xF),
           (unsigned)((v[4] >> 4) & 1));
  ddst_say("  RP link control %04X (ASPM=%u); link status %04X: x%u gen%u training=%u DLL-active=%u", (unsigned)(v[5] & 0xFFFF),
           (unsigned)(v[5] & 3), (unsigned)(v[5] >> 16), (unsigned)((v[5] >> 20) & 0x3F), (unsigned)((v[5] >> 16) & 0xF),
           (unsigned)((v[5] >> 27) & 1), (unsigned)((v[5] >> 29) & 1));
  ddst_say("  RP root status %08X (AER, extended config 100h+, is not reachable through this driver path)", (unsigned)v[6]);
  if (bus0only) return 0;
  if (sec == 0 || sec == 0xFF) { ddst_say("  RP secondary bus %u: not reading the IT8893", (unsigned)sec); return 0; }
  {
    static const uint8_t off[3] = { 0x04, 0x1C, 0x3C };
    for (k = 0; k < 3; ++k) {
      t0 = sbst_ms();
      if (!pc_rd32(h, (uint8_t)sec, 0, 0, off[k], &iv[k])) { ddst_say("  IT8893 %02Xh: read failed: stopping", off[k]); return 1; }
      dt = sbst_ms() - t0;
      if (dt >= SBST_SLOW_MS) { ddst_say("  IT8893 %02Xh = %08X SLOW %.3f ms: stopping", off[k], (unsigned)iv[k], dt); return 1; }
    }
  }
  ddst_say("  IT8893 status %04X: recv-master-abort=%u recv-target-abort=%u", (unsigned)(iv[0] >> 16),
           (unsigned)((iv[0] >> 29) & 1), (unsigned)((iv[0] >> 28) & 1));
  ddst_say("  IT8893 secondary status %04X: recv-master-abort=%u recv-target-abort=%u signaled-target-abort=%u", (unsigned)(iv[1] >> 16),
           (unsigned)((iv[1] >> 29) & 1), (unsigned)((iv[1] >> 28) & 1), (unsigned)((iv[1] >> 27) & 1));
  ddst_say("  IT8893 bridge control %04X: discard-status=%u (a delayed completion was discarded by the discard timer)",
           (unsigned)(iv[2] >> 16), (unsigned)((iv[2] >> 26) & 1));
  return 0;
}

static int cmd_port_cfg_probe(HANDLE h, int ac, char **av) {
  uint16_t port = 0;
  int wr = 0, i, rc = 0, ok = 1;
  unsigned force = 0, waitms = 0, status = 0, again = 0, thenp = 0, thenv[4] = {0}, nthen = 0, repeat = 1, rp;
  unsigned gapms = 0, tight = 0, drain = 0, nseq = 0, seqv[8] = {0}, gg = 10, gg_set = 0;
  uint8_t wv = 0, v = 0;
  char logpath[MAX_PATH] = "", m[256], tag[80];
  IT8888_INFO inf;
  IT8888_CFG_ACCESS cw[6];
  DWORD r;
  uint32_t f;
  const char *win = NULL;
  int re;
  if (ac < 3 || !strcmp(av[2], "help") || !strcmp(av[2], "list")) {
    puts("port-cfg-probe <port> [write=<val>] [wait=ms] [status=1] [again=s] [log=path] [force=0|1]\n"
         "One card access at <port> (8000-8FFF, not 8380-83FF), then raw config reads 00h, 00h, 04h,\n"
         "each timed; stops at the first of 20 ms or more. Preflight is read-only. One run per boot.\n"
         "  wait=ms   (0..2000) spin this long off the bus between the card access and the first config read\n"
         "  status=1  read the root port 0:28.3 and IT8893 status registers before the card access and after\n"
         "            the check, slow or not (buses 0 and 2 only)\n"
         "  again=s   (1..30) only after a SLOW read: wait s seconds, then ONE more raw read of 00h (persistence)\n"
         "  guard=0   turn rule 6 off for this run (no 822C read between a card write and the next config cycle):\n"
         "            reproduces the wedge on purpose; default guard=1\n"
         "  repeat=N  (1..10) do the card access (+then=) and the config check N times, stopping at the first slow read\n"
         "  then=p[,p..] up to 4 READS, in order, after the card access (and after wait=), before the config check\n"
         "  seq=b[,b..] up to 8 DSP bytes written to base+0Ch first, each after base+0Ch bit 7 reads clear (50 ms max),\n"
         "            like sb-step-test; write= (if given) comes after them as the last write\n"
         "  wgap=ms   (0..2000) exactly this long off the bus from the last write to the then= reads (no log output between)\n"
         "  gap=ms    (0..2000) exactly this long off the bus from the last then=/drain read to the config check\n"
         "            (wgap= or gap= given: log lines from the card access to the end of the check are buffered, then written)\n"
         "  drain=1   after the then= reads: read base+0Ah while base+0Eh bit 7 is set (16 max), so no reply stays queued\n"
         "  guardgap=ms (0..100, default 10) rule 6: off-bus wait from the guard read to the config/DDMA call");
    return ac < 3 ? 2 : 0;
  }
  port = (uint16_t)u32(av[2]);
  for (i = 3; i < ac; ++i) {
    const char *a = av[i], *val = strchr(a, '=');
    if (!val) { fprintf(stderr, "unknown option %s\n", a); return 2; }
    val++;
    if (!strncmp(a, "write=", 6)) { uint32_t x = u32(val); if (x > 0xFF) { fprintf(stderr, "write value is one byte\n"); return 2; } wv = (uint8_t)x; wr = 1; }
    else if (!strncmp(a, "log=", 4)) snprintf(logpath, sizeof(logpath), "%s", val);
    else if (!strncmp(a, "force=", 6)) force = (unsigned)u32(val);
    else if (!strncmp(a, "wait=", 5)) waitms = (unsigned)u32(val);
    else if (!strncmp(a, "repeat=", 7)) repeat = (unsigned)u32(val);
    else if (!strncmp(a, "guard=", 6)) r6_off = u32(val) == 0;
    else if (!strncmp(a, "guardgap=", 9)) { gg = (unsigned)u32(val); gg_set = 1; }
    else if (!strncmp(a, "wgap=", 5)) { waitms = (unsigned)u32(val); tight = 1; }
    else if (!strncmp(a, "gap=", 4)) { gapms = (unsigned)u32(val); tight = 1; }
    else if (!strncmp(a, "drain=", 6)) drain = (unsigned)u32(val);
    else if (!strncmp(a, "seq=", 4)) {
      const char *q = val, *c;
      unsigned commas = 0;
      for (c = val; *c; ++c) commas += *c == ',';
      if (commas > 7) { fprintf(stderr, "seq= takes at most 8 bytes\n"); return 2; }
      nseq = 0;
      while (*q && nseq < 8) {
        seqv[nseq] = (unsigned)strtoul(q, NULL, 0);
        if (seqv[nseq] > 0xFF) { fprintf(stderr, "seq= values are bytes\n"); return 2; }
        nseq++;
        q = strchr(q, ',');
        if (!q) break;
        ++q;
      }
    }
    else if (!strncmp(a, "status=", 7)) status = (unsigned)u32(val);
    else if (!strncmp(a, "again=", 6)) again = (unsigned)u32(val);
    else if (!strncmp(a, "then=", 5)) {
      const char *q = val, *c;
      unsigned commas = 0;
      for (c = val; *c; ++c) commas += *c == ',';
      if (commas > 3) { fprintf(stderr, "then= takes at most 4 ports\n"); return 2; }
      nthen = 0;
      while (*q && nthen < 4) {
        thenv[nthen++] = (unsigned)strtoul(q, NULL, 0);
        q = strchr(q, ',');
        if (!q) break;
        ++q;
      }
      thenp = nthen ? thenv[0] : 0;
    }
    else { fprintf(stderr, "unknown option %s\n", a); return 2; }
  }
  if (waitms > 2000) { fprintf(stderr, "wait/wgap 0..2000 ms\n"); return 2; }
  if (gapms > 2000) { fprintf(stderr, "gap 0..2000 ms\n"); return 2; }
  if (drain > 1) { fprintf(stderr, "drain=0 or drain=1\n"); return 2; }
  if (gg > 100) { fprintf(stderr, "guardgap 0..100 ms\n"); return 2; }
  if ((nseq || drain) && (port & 0xFFF0u) != 0x8220u) { fprintf(stderr, "seq= and drain= need the SB port range 8220-822F\n"); return 2; }
  if (gg_set) r6_gap_ms = gg;
  if (repeat < 1 || repeat > 10) { fprintf(stderr, "repeat 1..10\n"); return 2; }
  if (status > 1) { fprintf(stderr, "status=0 or status=1\n"); return 2; }
  if (again > 30) { fprintf(stderr, "again 1..30 s\n"); return 2; }
  for (i = 0; i < (int)nthen; ++i)
    if (thenv[i] < 0x8000 || thenv[i] > 0x8FFF || (thenv[i] >= 0x8380 && thenv[i] <= 0x83FF)) { fprintf(stderr, "then= ports are READS in 8000-8FFF, not 8380-83FF\n"); return 2; }
  if (port < 0x8000 || port > 0x8FFF) { fprintf(stderr, "port must be in 8000-8FFF (the bridge window)\n"); return 2; }
  if (port >= 0x8380 && port <= 0x83FF) { fprintf(stderr, "8380-83FF is the IT8888 DDMA window: refused (it can jam the path)\n"); return 2; }
  if (!logpath[0]) {
    SYSTEMTIME st;
    GetLocalTime(&st);
    snprintf(logpath, sizeof(logpath), "port-cfg-probe-%04X-%04u%02u%02u-%02u%02u%02u.log", port, st.wYear, st.wMonth,
             st.wDay, st.wHour, st.wMinute, st.wSecond);
  }
  ddst_log = CreateFileA(logpath, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS,
                         FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH, NULL);
  if (ddst_log == INVALID_HANDLE_VALUE) { fprintf(stderr, "cannot create %s\n", logpath); return 1; }
  ddst_flush = 1;
  sbst_dead = 0;
  QueryPerformanceFrequency(&ddst_qpf);
  QueryPerformanceCounter(&ddst_t0);
  if (nseq) ddst_say("port-cfg-probe: %u DSP byte(s) (seq=)%s%s, then raw config reads 00h, 00h, 04h", nseq, wr ? ", then the write=" : "", thenp ? ", then the then= read(s)" : "");
  else if (wr) ddst_say("port-cfg-probe: ONE write %04X = %02X%s, then raw config reads 00h, 00h, 04h", port, wv, thenp ? " (and the then= read)" : "");
  else ddst_say("port-cfg-probe: ONE read of %04X, then raw config reads 00h, 00h, 04h", port);
  if (waitms || status || again)
    ddst_say("options: wait=%u ms between the card access and the first config read; status=%u; again=%u s", waitms, status, again);
  ddst_say("rule 6 %s", r6_off ? "OFF (guard=0): a config cycle may directly follow the card write" : "on: after a write to 8220-822F, one read of 822C comes before any config or DDMA-window access");
  if (repeat > 1) ddst_say("options: repeat=%u (card access and config check, stopping at the first slow read)", repeat);
  if (nthen) ddst_say("options: then=: %u read(s) after the card access, before the config check (first %04X)", nthen, thenp);
  if (nseq) ddst_say("options: seq=: %u DSP byte(s) to %04X first (first %02X, last %02X), each after a bit-7-clear poll", nseq, (unsigned)((port & 0xFFF0u) + 0x0C), seqv[0], seqv[nseq - 1]);
  if (tight) ddst_say("options: wgap=%u ms (last write to the then= reads), gap=%u ms (last read to the config check), drain=%u: lines buffered from the card access to the end of the check", waitms, gapms, drain);
  else if (drain) ddst_say("options: drain=1 after the then= reads");
  if (!r6_off) ddst_say("options: rule 6 guardgap=%u ms", r6_gap_ms);
  ddst_say("log: %s (flushed before every step; after a freeze the last line is the step that hung)", logpath);
  /* Preflight (read-only) */
  re = ddst_reinstalled(h, m, sizeof(m));
  ddst_say("preflight: %s", m);
  f = ddst_features(h);
  if ((f & 3u) != 3u && !force) { ddst_say("preflight: FAIL - driver features %08X lack the config settle bits 00000003", f); ok = 0; }
  if (re == 1 && !force) { ddst_say("preflight: FAIL - driver reinstalled after this power-on, or the card was not reset after a hibernation or Fast Startup (see above)"); ok = 0; }
  if (re < 0 && !force) { ddst_say("preflight: FAIL - cannot tell when the driver was installed (force=1 to run anyway)"); ok = 0; }
  memset(&inf, 0, sizeof(inf));
  memset(cw, 0, sizeof(cw));
  for (i = 0; i < 6; ++i) { cw[i].Offset = (uint16_t)(0x58 + 4 * i); cw[i].Width = 4; }
  ddst_say("preflight: settle read, GET_INFO, config 58h-6Ch (driver path)");
  cfg_settle(h);
  if (!ioctl(h, IOCTL_IT8888_GET_INFO, NULL, 0, &inf, sizeof(inf), &r) ||
      !ioctl(h, IOCTL_IT8888_CFG_READ, &cw[0], sizeof(cw[0]), &cw[0], sizeof(cw[0]), &r) ||
      !ioctl(h, IOCTL_IT8888_CFG_READ, &cw[1], sizeof(cw[1]), &cw[1], sizeof(cw[1]), &r) ||
      !ioctl(h, IOCTL_IT8888_CFG_READ, &cw[2], sizeof(cw[2]), &cw[2], sizeof(cw[2]), &r) ||
      !ioctl(h, IOCTL_IT8888_CFG_READ, &cw[3], sizeof(cw[3]), &cw[3], sizeof(cw[3]), &r) ||
      !ioctl(h, IOCTL_IT8888_CFG_READ, &cw[4], sizeof(cw[4]), &cw[4], sizeof(cw[4]), &r) ||
      !ioctl(h, IOCTL_IT8888_CFG_READ, &cw[5], sizeof(cw[5]), &cw[5], sizeof(cw[5]), &r)) {
    ddst_say("preflight: FAIL - cannot read the IT8888 config");
    rc = 3; goto out;
  }
  ddst_say("preflight: cmd/status=%08X cfg40=%08X cfg44=%08X cfg48=%08X cfg4C=%08X cfg50=%08X cfg54=%08X cfg58=%08X cfg5C=%08X cfg60=%08X cfg64=%08X cfg68=%08X cfg6C=%08X started=%u",
           inf.PciCommandStatus, inf.Cfg40, inf.Cfg44, inf.Cfg48, inf.Cfg4C, inf.Cfg50, inf.Cfg54,
           (unsigned)cw[0].Value, (unsigned)cw[1].Value, (unsigned)cw[2].Value, (unsigned)cw[3].Value,
           (unsigned)cw[4].Value, (unsigned)cw[5].Value, inf.Started);
  if (inf.PciCommandStatus == 0xFFFFFFFFu || cw[0].Value == 0xFFFFFFFFu || cw[1].Value == 0xFFFFFFFFu || cw[2].Value == 0xFFFFFFFFu ||
      cw[3].Value == 0xFFFFFFFFu || cw[4].Value == 0xFFFFFFFFu || cw[5].Value == 0xFFFFFFFFu) {
    ddst_say("preflight: FAIL - config reads all ones: the IT8888 is not answering, reboot"); rc = 3; goto out; }
  if ((inf.PciCommandStatus & 0x7) != 0x7) { ddst_say("preflight: FAIL - IT8888 command register lacks I/O, memory or bus master"); ok = 0; }
  if (inf.Cfg40 != 0x83918381u || inf.Cfg44 != 0x83B183A1u || inf.Cfg48 != 0x83D30000u ||
      inf.Cfg4C != 0x83F383E3u || inf.Cfg50 != 0x01FFF023u || inf.Cfg54 != 0x8C003F3Fu) {
    ddst_say("preflight: FAIL - cfg40-54 differ from what init writes: run this boot's setup first"); ok = 0; }
  if (!inf.Started) { ddst_say("preflight: FAIL - driver not started"); ok = 0; }
  for (i = 0; i < 6; ++i) {
    uint32_t c = (uint32_t)cw[i].Value, base = c & 0xFFFFu, size = 1u << ((c >> 24) & 7u);
    int alias = (c >> 28) & 1;
    static const char *const spd[4] = { "subtractive", "slow", "medium", "fast" };
    int hit = alias ? ((port & 0x3FFu) >= (base & 0x3FFu) && (port & 0x3FFu) < (base & 0x3FFu) + size)
                    : (port >= base && port < base + size);
    if ((c & 0x80000000u) && hit) {
      snprintf(tag, sizeof(tag), "cfg%02X (%s DEVSEL, %u bytes at %04X%s)", 0x58 + 4 * i, spd[(c >> 29) & 3], size, base, alias ? ", alias" : "");
      ddst_say("preflight: %04X is mapped by %s", port, tag);
      if (!win) win = "window";
    }
  }
  if (!win) ddst_say("preflight: %04X is in no I/O window: it reaches ISA only by subtractive decode (cfg50 bit 0 = %u)", port, inf.Cfg50 & 1u);
  if (!ok) { ddst_say("preflight failed: nothing was sent to the card"); rc = 3; goto out; }
  ddst_say("preflight: OK");
  if (status && pcp_status(h, "before the card access", 0)) { rc = 1; goto out; }
  for (rp = 1; rp <= repeat; ++rp) {
  if (repeat > 1) ddst_say("repeat %u of %u", rp, repeat);
  if (tight) {
    ddst_say("tight section: the card access%s, wgap, reads, gap and the config check run with buffered log lines; after a freeze the step is inside this section", nseq ? "es (seq=)" : "");
    ddst_hold = 1;
  }
  if (nseq) {
    unsigned j;
    for (j = 0; j < nseq; ++j)
      if (sbst_dsp_write(h, (uint16_t)(port & 0xFFF0u), (uint8_t)seqv[j], "seq=")) { ddst_release(); rc = 1; goto out; }
  }
  /* ONE card access, then the check */
  if ((wr || !nseq) && sbpr_io(h, wr, port, wv, &v, wr ? "the one write" : "the one read")) { ddst_release(); rc = 1; goto out; }
  {
    double ta = sbst_ms(), tw, tr;
    int crc;
    if (waitms) {
      while (sbst_ms() - ta < (double)waitms) { /* spin off the bus */ }
    }
    tw = sbst_ms() - ta;
    snprintf(tag, sizeof(tag), "%s %04X%s", wr ? "write" : (nseq ? "seq to" : "read"), wr || !nseq ? port : (unsigned)((port & 0xFFF0u) + 0x0C), waitms ? " and the wait" : "");
    if (waitms) ddst_say("waited %.3f ms off the bus after the card access (no log line in between%s)", tw, tight ? "; buffered" : "");
    if (nthen) {
      unsigned j;
      uint8_t tv = 0;
      for (j = 0; j < nthen; ++j)
        if (sbpr_io(h, 0, (uint16_t)thenv[j], 0, &tv, "then= read")) { ddst_release(); rc = 1; goto out; }
      snprintf(tag, sizeof(tag), "%s %04X%s, %u read(s), last %04X", wr ? "write" : "seq/read", port, waitms ? ", the wait" : "", nthen, thenv[nthen - 1]);
    }
    if (drain) {
      int nd = sbst_drain(h, (uint16_t)(port & 0xFFF0u), 16, "drain=1");
      if (nd < 0) { ddst_release(); rc = 1; goto out; }
      if (!nd) ddst_say("drain=1: nothing queued (%04X bit 7 clear)", (unsigned)((port & 0xFFF0u) + 0x0E));
    }
    tr = sbst_ms();
    if (gapms) {
      while (sbst_ms() - tr < (double)gapms) { /* spin off the bus */ }
      ddst_say("gap: %.3f ms off the bus after the last card access, before the config check", sbst_ms() - tr);
    }
    crc = sbpr_check(h, tag);
    if (tight) ddst_release();
    if (crc && again) {
      ddst_say("again=%u: one more raw config read of 00h after %u s off the bus (persistence test)", again, again);
      Sleep(again * 1000u);
      (void)sbpr_cfg(h, 0x00, 1, 0, "(again)", NULL);
    }
    if (status && (crc || rp == repeat)) (void)pcp_status(h, crc ? "after the slow read" : "after the check", crc);
    if (crc) { rc = 1; goto out; }
  }
  }
out:
  if (rc == 3) ddst_say("end: port-cfg-probe refused by the preflight (nothing sent to the card)");
  else ddst_say("end: port-cfg-probe %s", rc ? "STOPPED (see above): no more card or config access" : "done: all three config reads fast, no freeze");
  CloseHandle(ddst_log);
  ddst_log = INVALID_HANDLE_VALUE;
  return rc;
}

/* apogee= (2026-12-13): the Apogee Sound System's DSP reset as the bridge
   passes it on with the ring armed: 2x6 = 01, read base+0, 2x6 = 00, read
   base+0, then the AAh answer (wait for 2xEh bit 7, read 2xAh). */
static int sbst_apo_reset(HANDLE h, uint16_t b, const char *what) {
  uint8_t v = 0;
  int r;
  ddst_say("DSP reset (%s): %04X = 01, read %04X, %04X = 00, read %04X, then the AAh answer", what,
           (unsigned)(b + 6), (unsigned)b, (unsigned)(b + 6), (unsigned)b);
  if (sbst_out(h, (uint16_t)(b + 6), 0x01) || sbst_in(h, b, &v)) return 1;
  sbst_spin_ms(0.05);
  if (sbst_out(h, (uint16_t)(b + 6), 0x00) || sbst_in(h, b, &v)) return 1;
  r = sbst_dsp_read(h, b, &v, "reset answer");
  if (r == 1) return 1;
  if (r || v != 0xAA) { ddst_say("DSP reset (%s): answer %s instead of AA: stopping", what, r ? "missing" : "wrong"); return 1; }
  return 0;
}
static int sbst_apo_version(HANDLE h, uint16_t b) {
  uint8_t hi = 0, lo = 0;
  if (sbst_dsp_write(h, b, 0xE1, "DSP version")) return 1;
  if (sbst_dsp_read(h, b, &hi, "version major") || sbst_dsp_read(h, b, &lo, "version minor")) return 1;
  ddst_say("DSP version %u.%02u", hi, lo);
  return 0;
}

/* mode=scloop (2026-12-13): Scream Tracker 3 and Second Reality on SB 2.0, as
   the DOSBox-X bridge passes them on (SB_STEP_TEST_REVIEW.md sections 39-40).
   One new thing per step, all with the session ring armed after the 40h and
   a read of base+0 after every card write:
     step=1  20000 Hz plain auto-init session (256-byte blocks, DAh stop): only
             the rate is new (a DMA byte every 50 us instead of 90 us)
     step=2  three 14h 04 00 (5 bytes, single cycle) at 8000 Hz on the armed
             ring, each waiting for its block-end IRQ (the programs' detection)
     step=3  14h E8 FD (65001 bytes) at 20000 Hz, re-issued once at its IRQ;
             the second one ends by itself; idle exit (about 6.5 s of tone)
     step=4  the same, the second one stopped 1 s in by the bridge's exit:
             DSP reset on the live channel, 2 ms, read base+Ch, finish
     step=5  ST3's restart: the first stopped 1 s in by the program's reset
             (AAh read), D3h, reset, D3h, reset, D1h, 40h, 14h E8 FD; that one
             ends by itself; idle exit
   PicoGUS v4.1.1 sbdsp.cpp (read): a single cycle's last byte raises the IRQ,
   clears dma_enabled and chains no request, so DREQ is low (506-511); a DSP
   reset (value 1, 1138-1148) and D0h call sbdsp_dma_disable (307-314), which
   clears dma_enabled and dma_pending but never cancels the request the PIO
   already holds, in single cycle as in auto-init: one more DACK, which the
   live ring gives within microseconds. */
static int scl_states(HANDLE h, uint16_t b, const char *when) {
  uint8_t m = 0, sc = 0, se = 0;
  if (sbst_in(h, (uint16_t)(b + 5), &m) || sbst_in(h, (uint16_t)(b + 0x0C), &sc) || sbst_in(h, (uint16_t)(b + 0x0E), &se)) return 1;
  ddst_say("scloop: states %s: mixer 82h = %02X (%s), %04X = %02X (bit 7 %s), %04X = %02X (bit 7 %s; this read also acknowledges any 8-bit IRQ)",
           when, m, m == 0xFF ? "no mixer answer" : (m & 1) ? "an 8-bit block-end IRQ was pending" : "no block-end IRQ pending",
           (unsigned)(b + 0x0C), sc, (sc & 0x80) ? "set: DSP busy" : "clear: DSP ready",
           (unsigned)(b + 0x0E), se, (se & 0x80) ? "set: a byte waits" : "clear: nothing to read");
  return 0;
}
/* Mixer 82h bit 0 from 25 ms before the expected block end (sleeping before
   that), every 1 ms (0.1 ms for short blocks), until 0.5 % + 100 ms late. */
static int scl_wait_irq(HANDLE h, uint16_t b, double t0, double exp_ms, double *seen) {
  double lim = exp_ms * 1.005 + 100.0, step = exp_ms < 20.0 ? 0.1 : 1.0, t;
  *seen = -1.0;
  while (sbst_ms() < t0 + exp_ms - 25.0) Sleep(1);
  ddst_flush = 0;
  while ((t = sbst_ms()) < t0 + lim) {
    uint8_t m = 0;
    double until;
    if (sbst_mix82(h, b, &m)) { ddst_flush = 1; return 1; }
    if (m != 0xFF && (m & 1)) { *seen = sbst_ms() - t0; sbst_last_irq_t = sbst_ms(); break; }
    until = t + step;
    while (sbst_ms() < until) YieldProcessor();
  }
  ddst_flush = 1;
  return 0;
}
/* The bridge's exit with a single cycle still playing (ses_exit): reset on
   the live channel, a read of base+0 after each write, 2 ms. */
static int scl_bridge_reset(HANDLE h, uint16_t b) {
  uint8_t s = 0;
  ddst_say("scloop: DSP reset on the live channel, as the bridge's exit does it: %04X = 01, read %04X, %04X = 00, read %04X, then 2 ms for the card's last request (the live ring serves it)",
           (unsigned)(b + 6), (unsigned)b, (unsigned)(b + 6), (unsigned)b);
  if (sbst_out(h, (uint16_t)(b + 6), 0x01) || sbst_in(h, b, &s)) return 1;
  sbst_spin_ms(0.01);
  if (sbst_out(h, (uint16_t)(b + 6), 0x00) || sbst_in(h, b, &s)) return 1;
  sbst_spin_ms(2.0);
  return 0;
}
static int scl_finish(HANDLE h, uint16_t b, int *started) {
  uint8_t s = 0;
  int rc;
  ddst_say("scloop: read %04X so the last card access before the finish is a read", (unsigned)(b + 0x0C));
  if (sbst_in(h, (uint16_t)(b + 0x0C), &s)) return 1;
  rc = sbst_finish(h, "scloop") ? 1 : 0;
  *started = 0;
  if (!rc) {
    ddst_say("scloop acknowledge: read %04X", (unsigned)(b + 0x0E));
    if (sbst_in(h, (uint16_t)(b + 0x0E), &s)) rc = 1;
  }
  return rc;
}
/* No block-end IRQ: the card may still be asking: the bridge's stop. */
static int scl_no_irq(HANDLE h, uint16_t b, int *started, const char *what, double lim) {
  ddst_say("scloop: %s: NO block-end IRQ within %.0f ms: the card may still be playing; stopping it with a DSP reset on the live channel", what, lim);
  if (scl_bridge_reset(h, b)) return 1;
  sbst_live = 0;
  if (scl_states(h, b, "after the stop")) return 1;
  scl_finish(h, b, started);
  return 1;
}
static int sbst_scloop(HANDLE h, uint16_t b, unsigned step, uint32_t rate, uint8_t tc, int *started) {
  const uint32_t n = 65001u;
  const double exp_ms = (double)n * 1000.0 / (double)rate;
  double irq_ms[2] = {-1.0, -1.0};
  unsigned k;
  uint8_t s = 0;
  sbst_raw = 1; sbst_raw_w = 0; sbst_ww = 0; sbst_live_writes = 0;
  ddst_say("scloop step %u: the ring is armed (after 40h %02X, %u Hz, as the bridge does); from now on every card write is followed by a read of %04X",
           step, tc, (unsigned)rate, (unsigned)b);
  if (step == 2) {
    ddst_say("scloop probes: three 14h 04 00 (5 bytes, single cycle) at %u Hz on the armed ring, each waiting for its block-end IRQ, as Scream Tracker 3 and Second Reality detect the card; no D1h (speaker off, silent, as in the programs)",
             (unsigned)rate);
    for (k = 1; k <= 3; ++k) {
      double t0, seen, e = 5000.0 / (double)rate;
      if (sbst_dsp_write(h, b, 0x14, "8-bit single-cycle DMA output") || sbst_dsp_write(h, b, 0x04, "length-1 low (5 bytes)") ||
          sbst_dsp_write(h, b, 0x00, "length-1 high: the card takes 5 bytes from the ring")) return 1;
      t0 = sbst_ms();
      sbst_live = 1;
      if (scl_wait_irq(h, b, t0, e, &seen)) return 1;
      if (seen < 0.0) return scl_no_irq(h, b, started, "probe", e * 1.005 + 100.0);
      sbst_live = 0; /* the single cycle's end drops DREQ (sbdsp.cpp 506-511) */
      if (sbst_in(h, (uint16_t)(b + 0x0E), &s)) return 1;
      ddst_say("probe %u: block-end IRQ %.3f ms after the length byte (5 bytes at %u Hz = %.3f ms; the card raises it when it takes the last byte); acknowledged (read %04X)",
               k, seen, (unsigned)rate, e, (unsigned)(b + 0x0E));
      Sleep(5);
    }
  } else {
    unsigned tr;
    ddst_say("scloop step %u: %s", step,
             step == 3 ? "14h E8 FD (65001 bytes) at 20000 Hz, re-issued once at its IRQ; the second one ends by itself; idle exit" :
             step == 4 ? "14h E8 FD at 20000 Hz, re-issued once at its IRQ; the second one stopped 1 s in by the bridge's exit (DSP reset on the live channel)" :
                         "ST3's restart: 14h E8 FD stopped 1 s in by the program's reset, D3h, reset, D3h, reset, D1h, 40h, 14h E8 FD; that one ends by itself");
    ddst_say("scloop: the ring holds a steady tone of whole periods, so the card's laps over it are seamless; no refill");
    if (sbst_dsp_write(h, b, 0xD1, "speaker on (after the startup reset, before the tone)")) return 1;
    for (tr = 1; tr <= 2; ++tr) {
      double t0, seen;
      if (sbst_dsp_write(h, b, 0x14, "8-bit single-cycle DMA output") || sbst_dsp_write(h, b, 0xE8, "length-1 low") ||
          sbst_dsp_write(h, b, 0xFD, "length-1 high: 65001 bytes, the card starts asking")) return 1;
      t0 = sbst_ms();
      sbst_live = 1;
      ddst_say("transfer %u: playing 65001 bytes, %.1f ms expected at %u Hz", tr, exp_ms, (unsigned)rate);
      if ((step == 4 && tr == 2) || (step == 5 && tr == 1)) {
        while (sbst_ms() < t0 + 1000.0) Sleep(5);
        if (step == 4) {
          if (scl_bridge_reset(h, b)) return 1;
          sbst_live = 0;
          if (scl_states(h, b, "2 ms after the bridge's reset")) return 1;
          return scl_finish(h, b, started);
        }
        ddst_say("scloop ST3 restart (channel live, card in the transfer): the program's DSP reset, D3h, reset, D3h, reset, D1h, 40h %02X, then 14h E8 FD again", tc);
        if (sbst_apo_reset(h, b, "ST3's, mid-transfer, channel live")) return 1;
        sbst_live = 0; /* the reset ended the transfer; its last request was served by the live ring */
        if (sbst_dsp_write(h, b, 0xD3, "speaker off") || sbst_apo_reset(h, b, "ST3's, again") ||
            sbst_dsp_write(h, b, 0xD3, "speaker off") || sbst_apo_reset(h, b, "ST3's, third") ||
            sbst_dsp_write(h, b, 0xD1, "speaker on") || sbst_dsp_write(h, b, 0x40, "set time constant (no re-arm)") ||
            sbst_dsp_write(h, b, tc, "time constant")) return 1;
        continue;
      }
      if (scl_wait_irq(h, b, t0, exp_ms, &seen)) return 1;
      if (seen < 0.0) return scl_no_irq(h, b, started, "long single cycle", exp_ms * 1.005 + 100.0);
      sbst_live = 0; /* the single cycle's end drops DREQ */
      if (sbst_in(h, (uint16_t)(b + 0x0E), &s)) return 1;
      irq_ms[tr - 1] = seen;
      ddst_say("transfer %u: block-end IRQ %.1f ms after the length byte; expected %.1f ms (65001 bytes at %u Hz): card clock %+.0f ppm against the host; acknowledged (read %04X)",
               tr, seen, exp_ms, (unsigned)rate, (exp_ms / seen - 1.0) * 1e6, (unsigned)(b + 0x0E));
      if (tr == 1) ddst_say("transfer 1: 14h E8 FD again at once, as the programs do from their IRQ handler (the card waits idle in between, DREQ low)");
    }
    if (irq_ms[0] > 0.0 && irq_ms[1] > 0.0)
      ddst_say("scloop: both transfers %.1f / %.1f ms (expected %.1f each)", irq_ms[0], irq_ms[1], exp_ms);
  }
  if (scl_states(h, b, "with the card idle (its last single cycle ended by itself)")) return 1;
  return scl_finish(h, b, started);
}

static int cmd_sb_step_test(HANDLE h, int ac, char **av) {
  unsigned cardoff = 0;
  unsigned warm = 0;          /* warm=1: the PC restarted after a wedge but the card kept power */
  unsigned stage = 2, ch = 1, force = 0, poll_ms = 1, poll_set = 0, count = 8, seconds = 10, rate_req = 11025, hz = 440;
  unsigned probe = 0, cfgafter = 0, cfgafter_set = 0;   /* probe: 0 none, 1 each, 2 end */
  unsigned mode7 = 0, mode7_set = 0, refill = 1, refill_set = 0, via = 2, via_set = 0, pollus = 0, poll_us = 0, spin = 0, irqtime = 0;
  unsigned session = 0;      /* stage 7 mode=autoinit session=1: the DOSBox-X session ring's bus traffic */
  unsigned apogee = 0;       /* stage 7 mode=autoinit: 1 start, 2 stop, 3 restart (the Apogee Sound System's pattern) */
  unsigned apowait = 300;    /* apogee=stop|restart: ms off the bus after the game's reset */
  unsigned scl = 0, scl_mode = 0; /* mode=scloop step=1..5 (Scream Tracker 3 / Second Reality) */
  unsigned bytes_set = 0, rate_set = 0;
  unsigned ackdelay = 0;     /* session=1: microseconds from seeing the card IRQ to the 2xEh read */
  unsigned mixer = 1;        /* session=1 mixer=0: no mixer 82h reads; block ends from the clock */
  unsigned pollwrite = 0;    /* 1: write the mixer index before every poll (the old way; wedge-rate test) */
  unsigned opl = 0;          /* stage 7 session=1: OPL data writes per second during the ring (0 = none) */
  unsigned oplhz = 140;      /* ... sent in this many bursts per second (Doom's music tick: 140 Hz) */
  unsigned oplnote = 0;       /* 1: an audible note on channel 0 during the opl= bursts (stage 7 session=1, stage 11) */
  unsigned oplread = 0;      /* 1: a status read of base+0 after each OPL write (the bridge answers status itself) */
  unsigned repeat = 10;      /* stage 8: rounds */
  unsigned mixdump = 0;      /* stage 2 mixdump=1: read the PicoGUS mixer registers (card idle, no DMA) */
  unsigned mixset_n = 0; uint8_t mixset_r[16], mixset_v[16]; /* stage 2 mixset=RR:VV,...: write these first, card idle */
  unsigned wgap = 0;         /* OPL: us between select and data */
  unsigned oplgap = 0;       /* OPL: us after each data write (with wgap: every write this far apart, no read) */
  unsigned oplro = 0;        /* oplreadonly=N: N status reads of base+0 a second instead of OPL writes */
  unsigned mixw = 0, mixrestore = 1, mixrestore_set = 0; /* stage 7 session=1: mixwrite=N ms, mixrestore=0|1 */
  unsigned stereo = 0;       /* stage 7 session=1: stereo=1 (1Ch, DAh exit) | 2 (90h, exit by DSP reset) */
  unsigned sb16 = 0;         /* stage 7 session=1: sb16=1 C6h 8-bit mono | 2 B6h 16-bit mono | 3 C6h 8-bit stereo | 4 B6h 16-bit stereo */
  unsigned sb16_w16 = 0, sb16_bpf = 1, sb16_ibit = 1;
  uint16_t sb16_ack = 0x0E;
  double winlo = 0.0, winhi = 0.0; /* stage 7 session opl=: oplwin=lo-hi ms after the last card IRQ */
  uint32_t ringlen = 32768;
  /* mode7: 0 segments (proven), 1 autoinit, 2 fastrearm.  via: 0 port, 1 driver, 2 auto */
  uint32_t bytes = 2048;
  uint16_t b = 0x8220;
  char logpath[MAX_PATH] = "";
  uint8_t tc, v = 0;
  uint32_t rate;
  int i, rc = 0, started = 0;
  IT8888_DMA_WRITE *wr = NULL;
  DWORD r;

  if (ac > 2 && (!strcmp(av[2], "list") || !strcmp(av[2], "help"))) {
    puts("sb-step-test [stage 2..7] [base=0x8220] [rate=11025] [bytes=2048] [count=8] [seconds=10]\n"
         "             [poll=1] [hz=440] [ch=1] [log=path] [force=0|1]\n"
         "sb-step-test 2 [probe=each|end] [cfgafter=N]   (freeze probe: config checks after card access)\n"
         "sb-step-test 4 probe=each   (config check (i)-(iii) after the FINISH, the mixer read, the 822E read and D3)\n"
         "sb-step-test 7 mode=autoinit [refill=1|0] [via=auto|port|driver] [irqtime=1]   (8237 auto-init ring, no re-arm; via=auto = port;\n"
         "             irqtime=1: time the card's block IRQs by mixer 82h every 1 ms -> card clock vs host clock)\n"
         "sb-step-test 7 mode=fastrearm   (segments re-armed back to back, no log line in between)\n"
         "sb-step-test 7 mode=autoinit session=1 [bytes=128] [ringlen=32768] [seconds=300]   (the bridge's session ring\n"
         "             without DOSBox-X: one ring of ringlen bytes armed once, block bytes=, mixer 82h read only from 3 ms\n"
         "             before each expected block end, 2xEh read per card IRQ as the game does, one DMA_WRITE per IRQ;\n"
         "             ackdelay=us waits that long before the 2xEh read: does the card wait for the ack before the next block?;\n"
         "             mixer=0: no mixer 82h access at all, block ends from the clock (card -932 ppm), 2xEh read at each)\n"
         "mixer polls (irqtime=1, session=1, stop paths) write the index 82h once before the card starts asking, then\n"
         "only read 2x5 (no card write during DMA). pollwrite=1 writes 2x4 before every read (the old way, for a\n"
         "deliberate wedge-rate test only).\n"
         "sb-step-test 8 [repeat=10] | 9 | 10   (OPL at base+0/1, the PicoGUS SB build's AdLib alias; no DMA)\n"
         "sb-step-test 7 mode=autoinit session=1 opl=N [oplhz=140] [oplread=0|1]   (the session ring plus N OPL\n"
         "             register writes per second in oplhz bursts, silent registers A0-A8 with all keys off: the\n"
         "             wedge-rate test for AdLib music during SB DMA; oplread=1 reads the status after each)\n"
         "sb-step-test 7 mode=autoinit session=1 stereo=1|2   (SB Pro stereo: mixer 0Eh bit 1 set first and put back after;\n"
         "             ring 3 s LEFT hz, 3 s RIGHT 1.5*hz, 3 s both; stereo=1: 40h D2 (21739 bytes/s), 48h FF 01, 1Ch, DAh;\n"
         "             stereo=2: 40h D3 (22222), 90h high-speed, exit by DSP reset; rate= up to 44100 with stereo=2)\n"
         "sb-step-test 7 mode=autoinit session=1 sb16=1|2|3|4   (SB16, card must answer DSP 4.xx; 41h rate (default 22050 Hz),\n"
         "             1: C6h 8-bit mono, 2: B6h 16-bit signed mono (82h bit 1, 2xFh acknowledge, D9h exit),\n"
         "             3: C6h 8-bit stereo, 4: B6h 16-bit stereo; bytes= is the block in bytes (default 2048))\n"
         "sb-step-test 7 mode=autoinit session=1 mixwrite=N [mixrestore=1|0]   (every N ms a game's mixer write\n"
         "             during the ring, 2x4=04h 2x5=DDh/FFh, each followed by a read of base+0; mixrestore=1 adds the\n"
         "             bridge's planned 2x4=82h + read so the 82h polls go on; mixrestore=0 = today's clock fallback)\n"
         "sb-step-test 11 [opl=500] [oplhz=140] [seconds=300]   (the same OPL writes with NO DMA at all)\n"
         "OPL options for 7 and 11: oplread=2 (a status read between select and data too), wgap=us (spin between\n"
         "             select and data); 7 only: oplwin=lo-hi (bursts only lo..hi ms after the last card IRQ)\n"
         "             oplread=3 (a status read before each write, none after), oplgap=us (spin after each data write;\n"
         "             oplnote=1 (a high ~1760 Hz OPL beep pulsing 250 ms on/off during the ring), oplnote=2 (stage 7\n"
         "             session=1: a steady high note keyed on 2 s before the ring, held through it and 2 s after);\n"
         "             stage 10 also takes oplread=\n"
         "             with wgap= and oplread=0: every write that far apart and no read at all)\n"
         "sb-step-test 2 mixdump=1 [mixset=RR:VV,...]   (card idle, no DMA: DSP reset, then the PicoGUS mixer registers read and\n"
         "                compared with their reset values; mixset= writes registers first, e.g. mixset=22:FF,04:AA)\n"
         "sb-step-test 2 warm=1   (first card access after a plain restart that followed a wedge: clears the card-state\n"
         "             marker only if it ends clean; run 'alive' first)\n"
         "sb-step-test 7 mode=autoinit session=1 oplreadonly=N   (N status reads of base+0 a second in the same bursts,\n"
         "             no OPL write: the read-only soak during DMA; also with stage 11 for no DMA)\n"
         "sb-step-test 7 mode=autoinit apogee=start|stop|restart [apowait=300] [seconds=10] [opl=400 oplread=2]\n"
         "             (the Apogee Sound System of Duke3D and ROTT as the bridge passes it: reset, E1h, 40h D2, ring\n"
         "             armed, 2x D0h/D3h/reset/reset/E1h/40h, D0h/D3h/40h A5/D1h, 48h FF 00 (256-byte blocks), 1Ch at 10989 Hz.  start: DAh stop;\n"
         "             stop: the game's D0h/D3h/D0h/D3h/reset, apowait ms, states, read, finish; restart: that stop, then\n"
         "             40h/48h/1Ch again for 5 s and the DAh stop.  A read of base+0 after every card write once armed)\n"
         "sb-step-test 7 mode=scloop step=1..5   (Scream Tracker 3 / Second Reality as the bridge passes them; ring\n"
         "             armed after 40h, a read of base+0 after every card write; 1: 20000 Hz auto-init, 256-byte blocks,\n"
         "             DAh stop [seconds=10]; 2: three 14h 04 00 probes at 8000 Hz; 3: 14h E8 FD at 20000 Hz re-issued at\n"
         "             its IRQ, the second ends by itself; 4: the second stopped 1 s in by a DSP reset on the live channel;\n"
         "             5: ST3's restart (reset, D3h, reset, D3h, reset, D1h, 40h, 14h) then one to its end)\n"
         "sb-step-test ... guardgap=ms   (rule 6: off-bus wait from the guard read to the config/DDMA call, 0..100, default 10)\n"
         "sb-step-test 5|7 pollus=N   (read 2xEh every N us, 50..50000, spin-wait: pollus=1000 is really 1 ms)\n"
         "PicoGUS in SB mode (IRQ 5, DMA 1) behind the IT8888. Needs this boot's init, bridge-iowin and\n"
         "dev_sb_setup.ps1 (cfg58 = E4008220); stages 4-7 also `dma-alloc-low 65536`.\n"
         "Run with DOSBox-X closed. One stage per run; after a freeze, reboot and read the log's last line.\n"
         "Every run ends with 3 timed raw config reads (health:); after a BAD health line, reboot first.\n"
         "mode=autoinit ends with DAh, the card's last block IRQ, then FINISH (never FINISH under a playing card).\n"
         "A run that does not end cleanly (freeze, slow access, possible stranded DREQ1) leaves sb-card-dirty.txt next\n"
         "to the exe; every stage then refuses until the card has been without power, then run it with cardoff=1.");
    for (i = 2; i <= 11; ++i) printf("  stage %d: %s\n", i, sbst_what[i]);
    return 0;
  }
  if (ac > 2 && !strchr(av[2], '=')) stage = (unsigned)u32(av[2]);
  if (stage < 2 || stage > 11) { fprintf(stderr, "stage must be 2..11 (sb-step-test list)\n"); return 2; }
  for (i = 2; i < ac; ++i) {
    const char *a = av[i], *val = strchr(a, '=');
    if (!val) continue;
    val++;
    if (!strncmp(a, "base=", 5)) b = (uint16_t)u32(val);
    else if (!strncmp(a, "rate=", 5)) { rate_req = (unsigned)u32(val); rate_set = 1; }
    else if (!strncmp(a, "bytes=", 6)) { bytes = u32(val); bytes_set = 1; }
    else if (!strncmp(a, "apogee=", 7)) {
      if (!strcmp(val, "start")) apogee = 1; else if (!strcmp(val, "stop")) apogee = 2; else if (!strcmp(val, "restart")) apogee = 3;
      else { fprintf(stderr, "apogee=start, apogee=stop or apogee=restart\n"); return 2; } }
    else if (!strncmp(a, "apowait=", 8)) apowait = (unsigned)u32(val);
    else if (!strncmp(a, "count=", 6)) count = (unsigned)u32(val);
    else if (!strncmp(a, "seconds=", 8)) seconds = (unsigned)u32(val);
    else if (!strncmp(a, "poll=", 5)) { poll_ms = (unsigned)u32(val); poll_set = 1; }
    else if (!strncmp(a, "guardgap=", 9)) { unsigned g = (unsigned)u32(val); if (g > 100) { fprintf(stderr, "guardgap 0..100 ms\n"); return 2; } r6_gap_ms = g; }
    else if (!strncmp(a, "hz=", 3)) hz = (unsigned)u32(val);
    else if (!strncmp(a, "ch=", 3)) ch = (unsigned)u32(val);
    else if (!strncmp(a, "force=", 6)) force = (unsigned)u32(val);
    else if (!strncmp(a, "probe=", 6)) {
      if (!strcmp(val, "each")) probe = 1; else if (!strcmp(val, "end")) probe = 2;
      else { fprintf(stderr, "probe=each or probe=end\n"); return 2; } }
    else if (!strncmp(a, "cfgafter=", 9)) { cfgafter = (unsigned)u32(val); cfgafter_set = 1; }
    else if (!strncmp(a, "mode=", 5)) {
      mode7_set = 1;
      if (!strcmp(val, "segments")) mode7 = 0; else if (!strcmp(val, "autoinit")) mode7 = 1; else if (!strcmp(val, "fastrearm")) mode7 = 2;
      else if (!strcmp(val, "scloop")) { mode7 = 1; scl_mode = 1; }
      else { fprintf(stderr, "mode=segments, mode=autoinit, mode=fastrearm or mode=scloop\n"); return 2; } }
    else if (!strncmp(a, "step=", 5)) scl = (unsigned)u32(val);
    else if (!strncmp(a, "refill=", 7)) { refill = (unsigned)u32(val); refill_set = 1; }
    else if (!strncmp(a, "via=", 4)) {
      via_set = 1;
      if (!strcmp(val, "port")) via = 0; else if (!strcmp(val, "driver")) via = 1; else if (!strcmp(val, "auto")) via = 2;
      else { fprintf(stderr, "via=auto, via=port or via=driver\n"); return 2; } }
    else if (!strncmp(a, "pollus=", 7)) pollus = (unsigned)u32(val);
    else if (!strncmp(a, "irqtime=", 8)) irqtime = (unsigned)u32(val);
    else if (!strncmp(a, "session=", 8)) session = (unsigned)u32(val);
    else if (!strncmp(a, "ringlen=", 8)) ringlen = u32(val);
    else if (!strncmp(a, "ackdelay=", 9)) ackdelay = (unsigned)u32(val);
    else if (!strncmp(a, "mixer=", 6)) mixer = (unsigned)u32(val);
    else if (!strncmp(a, "pollwrite=", 10)) pollwrite = (unsigned)u32(val);
    else if (!strncmp(a, "opl=", 4)) opl = (unsigned)u32(val);
    else if (!strncmp(a, "oplhz=", 6)) oplhz = (unsigned)u32(val);
    else if (!strncmp(a, "oplread=", 8)) oplread = (unsigned)u32(val);
    else if (!strncmp(a, "oplnote=", 8)) oplnote = (unsigned)u32(val);
    else if (!strncmp(a, "repeat=", 7)) repeat = (unsigned)u32(val);
    else if (!strncmp(a, "wgap=", 5)) wgap = (unsigned)u32(val);
    else if (!strncmp(a, "oplgap=", 7)) oplgap = (unsigned)u32(val);
    else if (!strncmp(a, "oplreadonly=", 12)) oplro = (unsigned)u32(val);
    else if (!strncmp(a, "mixwrite=", 9)) mixw = (unsigned)u32(val);
    else if (!strncmp(a, "stereo=", 7)) stereo = (unsigned)u32(val);
    else if (!strncmp(a, "sb16=", 5)) sb16 = (unsigned)u32(val);
    else if (!strncmp(a, "mixrestore=", 11)) { mixrestore = (unsigned)u32(val); mixrestore_set = 1; }
    else if (!strncmp(a, "oplwin=", 7)) {
      if (isa8888_sscanf(val, "%lf-%lf", &winlo, &winhi) != 2 || winlo < 0.0 || winhi <= winlo || winhi > 100.0) { fprintf(stderr, "oplwin=lo-hi in ms after the last card IRQ, e.g. oplwin=3-8\n"); return 2; } }
    else if (!strncmp(a, "cardoff=", 8)) cardoff = (unsigned)u32(val);
    else if (!strncmp(a, "warm=", 5)) warm = (unsigned)u32(val);
    else if (!strncmp(a, "mixdump=", 8)) mixdump = (unsigned)u32(val);
    else if (!strncmp(a, "mixset=", 7)) {
      const char *q = val;
      while (*q) {
        unsigned rr, vv; int n = 0;
        if (mixset_n >= 16 || isa8888_sscanf(q, "%x:%x%n", &rr, &vv, &n) != 2 || rr > 0xFF || vv > 0xFF) { fprintf(stderr, "mixset=RR:VV[,RR:VV...] in hex, at most 16, e.g. mixset=22:FF,04:AA\n"); return 2; }
        if (rr == 0x80 || rr == 0x81 || rr == 0x82) { fprintf(stderr, "mixset: %02X is the card's IRQ/DMA select or IRQ status: not written by this tool\n", rr); return 2; }
        mixset_r[mixset_n] = (uint8_t)rr; mixset_v[mixset_n] = (uint8_t)vv; mixset_n++;
        q += n; if (*q == ',') q++; else if (*q) { fprintf(stderr, "mixset=RR:VV[,RR:VV...]\n"); return 2; }
      }
    }
    else if (!strncmp(a, "log=", 4)) snprintf(logpath, sizeof(logpath), "%s", val);
    else { fprintf(stderr, "unknown option %s\n", a); return 2; }
  }
  /* Refuse what is known to freeze or makes no sense. */
  if ((mixdump || mixset_n) && stage != 2) { fprintf(stderr, "mixdump=1 and mixset= belong to stage 2 (DSP reset and version, no DMA, card idle)\n"); return 2; }
  if (mixdump > 1) { fprintf(stderr, "mixdump=1\n"); return 2; }
  if (ch != 1 && ch != 3) { fprintf(stderr, "ch must be 1, or 3 for a Sound Blaster that `setup` lists with DMA 3 (nothing drives the other DREQs)\n"); return 2; }
  if (b != 0x8220) { fprintf(stderr, "base must be 0x8220 (cfg58 = E4008220 maps SB 220h there)\n"); return 2; }
  if (stereo) {
    if (stereo > 2 || stage != 7 || mode7 != 1 || session != 1 || apogee || scl_mode || scl || mixw || mixrestore_set || opl || oplro || irqtime || !mixer || pollwrite || oplnote) {
      fprintf(stderr, "stereo=1|2 belongs to stage 7 mode=autoinit session=1 (no apogee=, mode=scloop, mixwrite=, opl=, oplreadonly=, oplnote=, irqtime=, mixer=0 or pollwrite=1)\n"); return 2; }
    if (!rate_set) rate_req = stereo == 2 ? 22222 : 21739;   /* 40h D3 (Doom, 90h) / 40h D2 (Duke3D, ROTT, 1Ch) */
    if (!bytes_set) bytes = 512;                             /* 48h FF 01, as Duke3D / ROTT in stereo */
    if (bytes & 1u) { fprintf(stderr, "stereo: bytes must be even (whole L/R pairs)\n"); return 2; }
    if (stereo == 1 && rate_req > 22050) { fprintf(stderr, "stereo=1 (normal-speed 1Ch): rate at most 22050 bytes/s; stereo=2 (90h) up to 44100\n"); return 2; }
  }
  if (sb16) {
    if (sb16 > 4 || stereo || stage != 7 || mode7 != 1 || session != 1 || apogee || scl_mode || scl || mixw || mixrestore_set || opl || oplro || irqtime || !mixer || pollwrite || oplnote) {
      fprintf(stderr, "sb16=1..4 belongs to stage 7 mode=autoinit session=1 (no stereo=, apogee=, mode=scloop, mixwrite=, opl=, oplreadonly=, oplnote=, irqtime=, mixer=0 or pollwrite=1)\n"); return 2; }
    sb16_w16 = (sb16 == 2 || sb16 == 4);
    sb16_bpf = (sb16_w16 ? 2u : 1u) * (sb16 >= 3 ? 2u : 1u);
    sb16_ibit = sb16_w16 ? 2u : 1u;
    sb16_ack = sb16_w16 ? 0x0F : 0x0E;
    if (!rate_set) rate_req = 22050;
    if (bytes % sb16_bpf) { fprintf(stderr, "sb16=%u: bytes must be a multiple of %u (whole frames)\n", sb16, sb16_bpf); return 2; }
  }
  if (rate_req < 4000 || rate_req > (stereo == 2 ? 44100u : 22050u)) { fprintf(stderr, "rate 4000..22050 (8-bit mono, DSP time constant; stereo=2: up to 44100 bytes/s)\n"); return 2; }
  if (bytes < 64 || bytes > 16384) { fprintf(stderr, "bytes 64..16384\n"); return 2; }
  if (count < 1 || count > 100) { fprintf(stderr, "count 1..100\n"); return 2; }
  if (seconds < 1 || seconds > ((stage == 7 && mode7 == 1) ? 300u : stage == 11 ? 600u : 60u)) { fprintf(stderr, "seconds 1..60 (1..300 for stage 7 mode=autoinit)\n"); return 2; }
  if (apogee) {
    if (stage != 7 || mode7 != 1) { fprintf(stderr, "apogee= belongs to stage 7 mode=autoinit\n"); return 2; }
    if (!mixer || irqtime || oplnote == 2) { fprintf(stderr, "apogee= polls mixer 82h itself: no mixer=0, irqtime= or oplnote=2\n"); return 2; }
    if (apowait > 5000) { fprintf(stderr, "apowait=0..5000 (ms)\n"); return 2; }
    session = 1;                   /* the session ring's polling and refill */
    if (!bytes_set) bytes = 256;   /* 48h FF 00 */
    if (!rate_set) rate_req = 10989; /* 40h A5 */
  } else if (apowait != 300) { fprintf(stderr, "apowait= belongs to apogee=stop or apogee=restart\n"); return 2; }
  if (session > 1 || (session && (stage != 7 || mode7 != 1))) { fprintf(stderr, "session=1 belongs to stage 7 mode=autoinit only\n"); return 2; }
  if (session && (irqtime || pollus || poll_set || !refill)) { fprintf(stderr, "session=1 does its own polling and refill: no irqtime=, poll=, pollus= or refill=0\n"); return 2; }
  if (scl_mode || scl) {
    if (!scl_mode || stage != 7 || scl < 1 || scl > 5) { fprintf(stderr, "mode=scloop step=1..5 (stage 7; sb-step-test list)\n"); return 2; }
    if (apogee || session || opl || oplro || irqtime || !mixer || pollwrite || ackdelay || oplnote || pollus || poll_set || refill_set || via_set) {
      fprintf(stderr, "mode=scloop does its own session, polling and refill: no apogee=, session=, opl=, irqtime=, mixer=0, pollwrite=, ackdelay=, poll=, refill= or via=\n"); return 2; }
    if (scl >= 2 && (bytes_set || rate_set)) { fprintf(stderr, "mode=scloop step=2..5 fix rate (8000 / 20000 Hz) and length; bytes= and rate= belong to step=1\n"); return 2; }
    session = 1;
    if (!bytes_set) bytes = 256;
    if (!rate_set) rate_req = scl == 2 ? 8000 : 20000;
    if (scl >= 2) refill = 0; /* a steady tone of whole periods over the ring: no refill */
  }
  if (pollwrite > 1) { fprintf(stderr, "pollwrite=0|1\n"); return 2; }
  if (mixw || mixrestore_set) {
    if (!session || apogee || scl || !mixer || pollwrite || opl || oplro) {
      fprintf(stderr, "mixwrite= belongs to stage 7 mode=autoinit session=1 (no apogee=, mode=scloop, mixer=0, pollwrite=1, opl= or oplreadonly=)\n"); return 2; }
    if (mixw < 100 || mixw > 10000 || mixrestore > 1) { fprintf(stderr, "mixwrite=100..10000 (ms between game-like mixer writes), mixrestore=0|1\n"); return 2; }
  }
  if (mixer > 1 || (!mixer && (!session || ackdelay))) { fprintf(stderr, "mixer=0 belongs to session=1 (and not with ackdelay=)\n"); return 2; }
  if (ackdelay > 20000u || (ackdelay && !session)) { fprintf(stderr, "ackdelay=0..20000 (us), with session=1 only\n"); return 2; }
  if (session && (ringlen < 4096 || ringlen > 65536 || ringlen < 4u * bytes)) { fprintf(stderr, "ringlen 4096..65536 and at least 4 blocks\n"); return 2; }
  if (poll_ms > 50) { fprintf(stderr, "poll 0..50 ms\n"); return 2; }
  if (opl && !session && stage != 11) { fprintf(stderr, "opl= belongs to stage 7 mode=autoinit session=1 and stage 11\n"); return 2; }
  if (oplro) {
    if (opl || oplread || wgap || oplgap) { fprintf(stderr, "oplreadonly=N replaces opl=, oplread= and wgap=\n"); return 2; }
    if (oplro > 20000) { fprintf(stderr, "oplreadonly 1..20000 reads/s\n"); return 2; }
    if (!session && stage != 11) { fprintf(stderr, "oplreadonly= belongs to stage 7 mode=autoinit session=1 and stage 11\n"); return 2; }
    opl = oplro;
  }
  if (stage == 11 && !opl) opl = 500;
  if (oplnote > 2 || (oplnote && (!opl || oplro || winhi > 0.0 || seconds < 4)) || (oplnote == 2 && !(stage == 7 && session))) { fprintf(stderr, "oplnote=1|2 needs opl= (stage 7 session=1, or stage 11 for oplnote=1), seconds=4 or more, and not oplreadonly= or oplwin=\n"); return 2; }
  if ((opl > 5000 && !oplro) || oplhz < 1 || oplhz > 1000 || oplread > 3 || wgap > 1000 || oplgap > 1000) { fprintf(stderr, "opl 0..5000 writes/s, oplhz 1..1000, oplread 0|1|2|3, wgap 0..1000 us, oplgap 0..1000 us\n"); return 2; }
  if (winhi > 0.0 && (!session || !mixer)) { fprintf(stderr, "oplwin= needs stage 7 session=1 with mixer polls (card IRQ times)\n"); return 2; }
  if (repeat < 1 || repeat > 100) { fprintf(stderr, "repeat 1..100\n"); return 2; }
  if (hz < 50 || hz > 4000) { fprintf(stderr, "hz 50..4000\n"); return 2; }
  if (cfgafter_set && stage != 2) { fprintf(stderr, "cfgafter= belongs to stage 2 only\n"); return 2; }
  if (probe && stage != 2 && !(stage == 4 && probe == 1)) { fprintf(stderr, "probe=each belongs to stages 2 and 4, probe=end to stage 2\n"); return 2; }
  if (cfgafter > 120) { fprintf(stderr, "cfgafter 0..120 seconds\n"); return 2; }
  if (mode7_set && stage != 7) { fprintf(stderr, "mode= belongs to stage 7 only\n"); return 2; }
  if ((refill_set || via_set) && mode7 != 1) { fprintf(stderr, "refill= and via= belong to stage 7 mode=autoinit only\n"); return 2; }
  if (refill > 1) { fprintf(stderr, "refill=0 or refill=1\n"); return 2; }
  if (irqtime > 1 || (irqtime && mode7 != 1)) { fprintf(stderr, "irqtime=1 belongs to stage 7 mode=autoinit only\n"); return 2; }
  if (irqtime && (pollus || poll_set)) { fprintf(stderr, "irqtime=1 does its own 1 ms polling: no poll= or pollus=\n"); return 2; }
  if (pollus && stage != 5 && stage != 7) { fprintf(stderr, "pollus= belongs to stages 5 and 7\n"); return 2; }
  if (pollus && poll_set) { fprintf(stderr, "poll= or pollus=, not both\n"); return 2; }
  if (pollus && (pollus < 50 || pollus > 50000)) { fprintf(stderr, "pollus 50..50000 us\n"); return 2; }
  if (stage == 7 && mode7 == 1 && !session && 8u * bytes > 65536u) { fprintf(stderr, "stage 7 mode=autoinit: bytes at most 8192 (a ring of 8 blocks in the 64 KB buffer)\n"); return 2; }
  if (stage == 7 && mode7 != 1 && 8u * bytes + 2048u > 65536u) { fprintf(stderr, "stage 7: bytes at most 7936 (8 blocks + 2 KB slack in the 64 KB buffer)\n"); return 2; }
  if (stage != 5 && !(stage == 7 && poll_set)) poll_ms = 0;    /* 5 polls; 7 only with poll= */
  if (pollus) { poll_us = pollus; spin = 1; poll_ms = 0; }
  else poll_us = poll_ms * 1000u;
  tc = (uint8_t)(256u - 1000000u / rate_req);
  rate = 1000000u / (256u - tc);
  if (sb16) { tc = 0; rate = rate_req * sb16_bpf; } /* 41h takes the sample rate itself; the clock runs in bytes */
  if (stage >= 4 && stage <= 7) { /* every stage that arms a channel */
    sbst_stop_req = 0;
    if (!sbst_done_ev) sbst_done_ev = CreateEventA(NULL, TRUE, FALSE, NULL);
    else ResetEvent(sbst_done_ev);
    SetConsoleCtrlHandler(sbst_ctrl, TRUE);
  }

  if (!logpath[0]) {
    SYSTEMTIME st;
    GetLocalTime(&st);
    snprintf(logpath, sizeof(logpath), "sb-step-%u-%04u%02u%02u-%02u%02u%02u.log", stage, st.wYear,
             st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
  }
  ddst_log = CreateFileA(logpath, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS,
                         FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH, NULL);
  if (ddst_log == INVALID_HANDLE_VALUE) { fprintf(stderr, "cannot create %s\n", logpath); return 1; }
  ddst_flush = 1;
  sbst_dead = 0;
  sbst_mixidx = -1; sbst_live = 0; sbst_live_writes = 0; sbst_pollwrite = (int)pollwrite;
  sbst_mixw_ms = mixw; sbst_mixw_restore = mixrestore; sbst_mixw_n = sbst_mixw_w = sbst_mixw_lost = 0; sbst_mixw_next = 0.0; sbst_mixw_maxms = 0.0;
  sbst_raw = 0; sbst_raw_w = 0; sbst_ww = 0; sbst_lastw = 0;
  sbst_opl_w = 0; sbst_opl_w_live = 0; sbst_opl_maxms = 0.0; sbst_opl_read = (int)oplread;
  sbst_opl_reg = 0; sbst_opl_bursts = 0; sbst_opl_late = 0; sbst_opl_next = 0.0; sbst_opl_acc = 0.0;
  sbst_opl_ro = oplro ? 1 : 0; sbst_opl_r = 0;
  sbst_opl_note = (int)oplnote; sbst_opl_note_st = 0; sbst_opl_note_on = 0; sbst_opl_note_t0 = 0.0; sbst_opl_note_len = seconds * 1000.0;
  sbst_opl_gap2_us = oplgap;
  sbst_opl_gap_us = wgap; sbst_opl_win_lo = winlo; sbst_opl_win_hi = winhi; sbst_last_irq_t = 0.0;
  QueryPerformanceFrequency(&ddst_qpf);
  QueryPerformanceCounter(&ddst_t0);
  {
    IT8888_IRQ_STATUS is;
    memset(&is, 0, sizeof(is));
    ioctl(h, IOCTL_IT8888_IRQ_STATUS, NULL, 0, &is, sizeof(is), &r);
    ddst_say("sb-step-test stage %u: %s", stage, sbst_what[stage]);
    ddst_say("settings: base=%04X ch=%u rate=%u (time constant %02X = %u Hz) bytes=%u count=%u seconds=%u poll=%u ms hz=%u; driver IRQ count %u",
             b, ch, rate_req, tc, (unsigned)rate, (unsigned)bytes, count, seconds, poll_ms, hz, is.IrqCount);
    if (sb16)
      ddst_say("sb16=%u (NEW on this card): 41h %u Hz, %s %s %s, %u bytes a frame = %u bytes/s; block %u bytes; IRQ: mixer 82h bit %u, acknowledge by reading %04X; exit %s",
               sb16, rate_req, sb16_w16 ? "B6h" : "C6h", sb16_w16 ? "16-bit signed" : "8-bit unsigned", sb16 >= 3 ? "stereo" : "mono",
               sb16_bpf, (unsigned)rate, (unsigned)bytes, sb16_w16 ? 1u : 0u, (unsigned)(b + sb16_ack), sb16_w16 ? "D9h" : "DAh");
    ddst_say("rule 6: after a card write, one read of %04X, then %u ms off the bus, before any config or DDMA call (guardgap=)", (unsigned)(b + 0x0C), r6_gap_ms);
    ddst_say("log: %s (flushed before every step; after a freeze the last line is the step that hung)", logpath);
    if (stage == 7)
      ddst_say("stage 7 mode=%s%s%s%s", mode7 == 0 ? "segments (the proven re-arm every 8 blocks)" : mode7 == 1 ? "autoinit (8237 auto-init ring, never re-armed)" : "fastrearm (re-armed every 8 blocks, back to back)",
               mode7 == 1 ? (refill ? " refill=1" : " refill=0") : "", mode7 == 1 ? (via == 0 ? " via=port" : via == 1 ? " via=driver" : " via=auto") : "",
               pollus ? " (dense poll)" : "");
    if (pollus) ddst_say("pollus=%u: reads of 2xEh %u us apart by spin-wait", pollus, pollus);
    if (probe || cfgafter_set)
      ddst_say("freeze probe: probe=%s cfgafter=%s (stops at the first refusal, all-ones after the first read, or access of 20 ms or more)",
               probe == 1 ? "each" : probe == 2 ? "end" : "none", cfgafter_set ? "set" : "none");
  }
  sbst_strand_risk = 0;
  sbst_nowin = 0;
  {
    char m[600];
    if (warm == 1 && cardoff == 1) {
      ddst_say("refusing: warm=1 (the card kept power) and cardoff=1 (it did not) contradict each other");
      ddst_say("end: stage %u refused (nothing sent)", stage);
      CloseHandle(ddst_log); ddst_log = INVALID_HANDLE_VALUE;
      return 2;
    }
    if (warm == 1 && stage != 2) {
      ddst_say("refusing: warm=1 belongs to stage 2 only (DSP reset and version, no DMA): the first card access after a warm restart");
      ddst_say("end: stage %u refused (nothing sent)", stage);
      CloseHandle(ddst_log); ddst_log = INVALID_HANDLE_VALUE;
      return 2;
    }
    if (sbst_marker_read(m, sizeof(m)) && warm == 1) {
      ddst_say("card-state marker (%s): warm=1 says the PC restarted but the card kept power", m);
      ddst_say("  The card may still be in auto-init with its DMA request (DREQ1) held: this stage does no DMA; it only resets the DSP and reads the version.");
      ddst_say("  The marker is removed only if this stage ends clean; the next DMA stage should be stage 4 (one short single-cycle tone).");
      sbst_marker_clear();
      sbst_marker_set(stage, logpath);
    } else if (sbst_marker_read(m, sizeof(m))) {
      if (cardoff != 1) {
        ddst_say("refusing: an earlier SB run did not end cleanly (%s).", m);
        ddst_say("  It froze, stopped on a slow access, or could not rule out that the card still holds its DMA request (DREQ1).");
        ddst_say("  The card keeps that through a PC reset; at 16:59:47 it hung the IT8888 at the first DDMA access of the next boot.");
        ddst_say("  The card must be without power before the next run; then dev_sb_setup.ps1, dma-alloc-low, and this with cardoff=1.");
        ddst_say("  (After a plain restart instead: it8888ctl_dev.exe alive first, then sb-step-test 2 warm=1.)");
        ddst_say("end: stage %u refused (card-state marker; nothing sent)", stage);
        CloseHandle(ddst_log); ddst_log = INVALID_HANDLE_VALUE;
        return 1;
      }
      ddst_say("card-state marker (%s): cardoff=1 says the card has been without power since; marker removed", m);
      sbst_marker_clear();
    } else if (cardoff == 1) {
      ddst_say("cardoff=1: no card-state marker was set (nothing to clear)");
    }
  }
  if (stage == 7 && mode7 == 1) {
    uint32_t f = ddst_features(h);
    /* 2026-12-14: via=auto (also mode=scloop) keeps the proven port path on every
       driver until the driver path has passed on the card; via=driver tests it. */
    if (via == 2) via = 0u;
    if (via == 1 && !(f & IT8888_FEATURE_DDMA_AUTOINIT)) {
      ddst_say("preflight: FAIL - via=driver but the loaded driver (features %08X) lacks the auto-init flag (feature 00000008)", f);
      ddst_say("end: stage 7 refused by the preflight (nothing sent)");
      CloseHandle(ddst_log); ddst_log = INVALID_HANDLE_VALUE;
      return 1;
    }
    ddst_say("auto-init via %s", via ? "the driver's DDMA_ARM flag (feature 08h)" :
             "the installed driver's DDMA_ARM, then one write of the 8237 mode register (its base+0Bh) with bit 4 added, after a throw-away config read");
  }
  sbst_marker_set(stage, logpath); /* removed again only after a clean ending */
  if (sbst_preflight(h, ch, stage >= 4 && stage <= 7, force, stage == 7 ? (mode7 == 1 ? (session ? ringlen : 8u * bytes) : 8u * bytes + 2048u) : bytes)) {
    if (!sbst_dead) sbst_marker_clear();
    ddst_say("preflight failed: nothing was sent to the card");
    ddst_say("end: stage %u refused by the preflight (nothing sent)", stage);
    CloseHandle(ddst_log); ddst_log = INVALID_HANDLE_VALUE;
    return 1;
  }

  if (probe == 1 && stage == 2) {
    rc = sbpr_each(h, b);
    if (!rc && cfgafter_set) rc = sbpr_after(h, cfgafter);
    goto out;
  }
  /* Every stage starts with the SB check: first a plain read of 2xEh, then
     the DSP reset.  Without AAh nothing more is sent. */
  ddst_say("check: read %04X (DSP read status) once", (unsigned)(b + 0x0E));
  if (sbst_in(h, (uint16_t)(b + 0x0E), &v)) { rc = 1; goto out; }
  ddst_say("check:   %04X = %02X", (unsigned)(b + 0x0E), v);
  rc = sbst_dsp_reset(h, b);
  if (rc) goto out;
  if (sbst_dsp_write(h, b, 0xE1, "version")) { rc = 1; goto out; }
  {
    uint8_t maj = 0, min = 0;
    if (sbst_dsp_read(h, b, &maj, "version major") || sbst_dsp_read(h, b, &min, "version minor")) { rc = 1; goto out; }
    ddst_say("DSP version %u.%02u (%s)", maj, min,
             maj == 1 ? "SB 1.x" : maj == 2 ? "SB 2.0" : maj == 3 ? "SB Pro" : maj == 4 ? "SB16" : "unexpected");
    if (sb16 && maj != 4) {
      ddst_say("sb16=: the card answers DSP %u.%02u, not 4.xx (SB16): nothing armed, nothing more sent. Set SB type 6 first (pgus_set_sb_mode_safe.ps1 -SbType 6)", maj, min);
      rc = 1; goto out;
    }
  }
  if (stage == 11) {
    double t0, t;
    uint8_t st = 0;
    ddst_say("opl: stage 11: %u OPL register writes a second in %u bursts a second for %u s (A0-A8, keys off: silent)%s; the DMA channel is never armed, the card never asks",
             opl, oplhz, seconds, oplread == 3 ? ", status read before each write, none after" : oplread == 2 ? ", status read between select and data and after each" : oplread ? ", a status read after each" : ", writes only");
    if (wgap) ddst_say("opl: wgap=%u us between each select and its data write", wgap);
    if (oplgap) ddst_say("opl: oplgap=%u us after each data write (spin, no bus access)", oplgap);
    if (!oplro && sbst_opl_keyoff(h, b)) { rc = 1; goto out; }
    if (oplro) ddst_say("opl: oplreadonly=%u: the bursts are reads of %04X only", oplro, (unsigned)b);
    sbst_opl_w = 0; sbst_opl_maxms = 0.0;
    ddst_flush = 0;
    t0 = sbst_ms();
    while ((t = sbst_ms()) < t0 + seconds * 1000.0) {
      if (sbst_opl_burst(h, b, opl, oplhz, t)) { rc = 1; break; }
      { double until = t + 0.5; while (sbst_ms() < until) YieldProcessor(); }
    }
    ddst_flush = 1;
    if (!rc && sbst_in(h, b, &st)) rc = 1; /* the last card access is a read */
    ddst_say("opl: %u OPL register writes (address + data) in %u bursts over %.0f ms, no DMA; %u bursts started late; longest OPL write%s %.3f ms; status %02X",
             sbst_opl_w, sbst_opl_bursts, sbst_ms() - t0, sbst_opl_late, oplread ? " + reads" : "", sbst_opl_maxms, st);
    goto out;
  }
  if (stage >= 8) {
    rc = sbst_opl_stage(h, b, stage, repeat);
    ddst_say("opl: %u register writes (address + data), longest OPL access %.3f ms", sbst_opl_w, sbst_opl_maxms);
    goto out;
  }
  if (stage == 2 && (mixdump || mixset_n)) {
    /* 2026-12-13 (ST3 silent on the card, then every tone silent): the
       PicoGUS v4.1.1 mixer (sbdsp.cpp sbmixer_read/sbmixer_write).  Card
       idle, no channel armed: the same access pattern as the bridge's start
       (index write, data write, a read after it) and the 82h poll setup.
       Reads have no side effect in the firmware (sbmixer_read only returns
       values).  A DSP reset does not touch the mixer (DSP_Reset_EventHandler,
       sbdsp_reset); register 00h resets it (sbmixer_reset). */
    static const struct { uint8_t r, def; const char *what; } mx[] = {
      {0x00, 0x00, "mixer reset (write any value resets the mixer)"},
      {0x02, 0x00, "SB Pro master alias (a write chains to 22h)"},
      {0x04, 0xEE, "voice (PCM) volume, SB Pro nibbles L/R"},
      {0x0A, 0x00, "mic (stored only)"},
      {0x0C, 0x00, "input/filter (stored only)"},
      {0x0E, 0x00, "output: bit 1 stereo (read at each 8-bit DMA start, sbdsp.cpp:649), bit 5 filter"},
      {0x22, 0xFF, "MASTER volume (scales PCM and OPL)"},
      {0x26, 0xEE, "FM (OPL) volume"},
      {0x28, 0xEE, "CD volume"},
      {0x2E, 0x00, "line volume"},
      {0x30, 0xF8, "SB16 master L"}, {0x31, 0xF8, "SB16 master R"},
      {0x32, 0xE8, "SB16 voice L"},  {0x33, 0xE8, "SB16 voice R"},
      {0x34, 0xE8, "SB16 FM L"},     {0x35, 0xE8, "SB16 FM R"},
      {0x36, 0xE8, "SB16 CD L"},     {0x37, 0xE8, "SB16 CD R"},
      {0x38, 0x00, "SB16 line L"},   {0x39, 0x00, "SB16 line R"},
      {0x3C, 0x06, "SB16 output switches"},
      {0x80, 0xF2, "IRQ select (IRQ 5)"}, {0x81, 0x02, "DMA select (DMA 1)"}, {0x82, 0x70, "IRQ status (no IRQ pending)"},
    };
    unsigned reg, k, odd = 0;
    uint8_t mv = 0;
    for (k = 0; k < mixset_n && !rc; ++k) {
      ddst_say("mixset: %04X = %02X, %04X = %02X, read %04X", (unsigned)(b + 4), mixset_r[k], (unsigned)(b + 5), mixset_v[k], (unsigned)(b + 5));
      if (sbst_out(h, (uint16_t)(b + 4), mixset_r[k]) || sbst_out(h, (uint16_t)(b + 5), mixset_v[k]) || sbst_in(h, (uint16_t)(b + 5), &mv)) { rc = 1; break; }
      ddst_say("mixset: %02Xh written %02X, reads back %02X", mixset_r[k], mixset_v[k], mv);
    }
    if (!rc && mixdump) {
      ddst_say("mixer dump (PicoGUS v4.1.1 values after a mixer reset in brackets; the bridge writes 26h=FF and 04h=AA at a DOSBox-X start, which gives 34/35=F8 and 32/33=A8):");
      for (reg = 0; reg < sizeof(mx) / sizeof(mx[0]) && !rc; ++reg) {
        if (sbst_out(h, (uint16_t)(b + 4), mx[reg].r) || sbst_in(h, (uint16_t)(b + 5), &mv)) { rc = 1; break; }
        ddst_say("  mixer %02Xh = %02X  [%02X]%s  %s", mx[reg].r, mv, mx[reg].def, mv == mx[reg].def ? "   " : " * ", mx[reg].what);
        if (mv != mx[reg].def) odd++;
      }
      if (!rc) {
        ddst_say("mixer dump: %u of %u registers differ from the reset values (marked *)", odd, (unsigned)(sizeof(mx) / sizeof(mx[0])));
        ddst_say("  silent PCM and OPL together: look at 22h/30h/31h (master); PCM only: 04h/32h/33h; OPL only: 26h/34h/35h");
      }
    }
    if (!rc && sbst_in(h, (uint16_t)(b + 0x0C), &mv)) rc = 1; /* the last card access is a read */
    goto out;
  }
  if (stage == 2) {
    if (probe == 2 && sbpr_check(h, "the whole stage 2")) { rc = 1; goto out; }
    if (cfgafter_set) rc = sbpr_after(h, cfgafter);
    goto out;
  }

  if (stage == 3) {
    IT8888_IRQ_STATUS i0, i1;
    uint8_t m0 = 0, m1 = 0, m2 = 0, s = 0;
    memset(&i0, 0, sizeof(i0)); memset(&i1, 0, sizeof(i1));
    sbst_mixer(h, b, 0x82, &m0);        /* SB Pro/16 IRQ status; older types may not answer */
    if (sbst_dead) { rc = 1; goto out; }
    ioctl(h, IOCTL_IT8888_IRQ_STATUS, NULL, 0, &i0, sizeof(i0), &r);
    if (sbst_dsp_write(h, b, 0xF2, "raise the 8-bit IRQ")) { rc = 1; goto out; }
    Sleep(10);
    ioctl(h, IOCTL_IT8888_IRQ_STATUS, NULL, 0, &i1, sizeof(i1), &r);
    ddst_say("driver IRQ count %u -> %u (%s)", i0.IrqCount, i1.IrqCount,
             i1.IrqCount != i0.IrqCount ? "an ISA IRQ reached the host" : "no IRQ reached the host: expected, the bridge synthesizes it");
    if (sbst_mixer(h, b, 0x82, &m1)) { rc = 1; goto out; }
    ddst_say("acknowledge: read %04X", (unsigned)(b + 0x0E));
    if (sbst_in(h, (uint16_t)(b + 0x0E), &s)) { rc = 1; goto out; }
    if (sbst_mixer(h, b, 0x82, &m2)) { rc = 1; goto out; }
    ddst_say("mixer 82h before %02X, after F2h %02X, after the acknowledge %02X: %s", m0, m1, m2,
             ((m1 & 1) && !(m2 & 1)) ? "8-bit IRQ raised and acknowledged" :
             (m1 == 0xFF ? "no mixer answer (older SB type): judge by no hang" : "IRQ bit did not behave as expected (note it, not fatal)"));
    goto out;
  }

  /* DMA stages. */
  wr = (IT8888_DMA_WRITE *)calloc(1, sizeof(*wr));
  if (!wr) { rc = 1; goto out; }
  if (!(stage == 7 && mode7)) {
    uint32_t n = stage == 7 ? 8u * bytes + 2048u : bytes;
    sbst_tone(wr->Data, n, rate, hz);
    wr->Offset = 0; wr->Count = n;
    ddst_say("DMA_WRITE %u bytes of a %u Hz square wave into the host buffer", (unsigned)n, hz);
    if (!ioctl(h, IOCTL_IT8888_DMA_WRITE, wr, sizeof(*wr), NULL, 0, &r)) { rc = 1; goto out; }
  }
  if (stereo) {
    ddst_say("stereo=%u: SB Pro stereo, %u bytes/s (40h %02X) = %u Hz a side, %u-byte blocks (48h %02X %02X), %s; ring: 3 s LEFT only %u Hz, 3 s RIGHT only %u Hz, 3 s both, repeating (first byte of each pair = left)",
             stereo, (unsigned)rate, tc, (unsigned)(rate / 2u), (unsigned)bytes, (unsigned)((bytes - 1) & 0xFF), (unsigned)((bytes - 1) >> 8),
             stereo == 2 ? "90h high-speed auto-init, exit by DSP reset with the channel live (NEW on this card in the tool)" : "1Ch normal-speed auto-init, DAh exit",
             hz, hz * 3u / 2u);
    if (sbst_st_set(h, b)) { rc = 1; goto out; }
  }
  if (apogee) {
    ddst_say("apogee=%s: the Apogee Sound System (Duke3D, ROTT) as the bridge passes it to the card; %u-byte blocks at %u Hz (40h %02X)",
             apogee == 1 ? "start" : apogee == 2 ? "stop" : "restart", (unsigned)bytes, (unsigned)rate, tc);
    ddst_say("apogee: startup as the game does it (card idle, no channel armed): DSP reset, E1h (version), then the game's first 40h (D2): the bridge arms its session ring right after it");
    if (sbst_apo_reset(h, b, "startup") || sbst_apo_version(h, b) ||
        sbst_dsp_write(h, b, 0x40, "set time constant (the game's first 40h: the bridge arms after it)") ||
        sbst_dsp_write(h, b, 0xD2, "time constant D2 (21739 Hz)")) { rc = 1; goto out; }
  } else if (scl >= 2) {
    ddst_say("scloop step %u: startup as the programs do it (card idle, no channel armed): DSP reset, then 40h %02X (%u Hz): the bridge arms its session ring right after it",
             scl, tc, (unsigned)rate);
    if (sbst_apo_reset(h, b, "startup") || sbst_dsp_write(h, b, 0x40, "set time constant (the bridge arms after it)") ||
        sbst_dsp_write(h, b, tc, "time constant")) { rc = 1; goto out; }
  } else if (sb16) {
    if (sbst_dsp_write(h, b, 0xD1, "speaker on (SB16: always on; harmless)") || sbst_dsp_write(h, b, 0x41, "set output sample rate (SB16)") ||
        sbst_dsp_write(h, b, (uint8_t)(rate_req >> 8), "rate high byte") ||
        sbst_dsp_write(h, b, (uint8_t)(rate_req & 0xFF), "rate low byte")) { rc = 1; goto out; }
  } else if (sbst_dsp_write(h, b, 0xD1, "speaker on") || sbst_dsp_write(h, b, 0x40, "set time constant") ||
      sbst_dsp_write(h, b, tc, "time constant")) { rc = 1; goto out; }

  if (stage >= 4 && stage <= 6) {
    unsigned blk, nblk = stage == 6 ? count : 1;
    double ms = (double)bytes * 1000.0 / (double)rate;
    for (blk = 1; blk <= nblk && !rc; ++blk) {
      char tag[16];
      double t0;
      uint8_t m = 0, s = 0;
      snprintf(tag, sizeof(tag), "#%u", blk);
      i = sbst_arm(h, ch, bytes, tag);
      if (i) { if (i == 2) sbst_emergency(h, b, ch, 2); rc = 1; break; }
      started = 1;
      if (sbst_mix_prime(h, b) || sbst_dsp_write(h, b, 0x14, "8-bit single-cycle DMA output") ||
          sbst_dsp_write(h, b, (uint8_t)((bytes - 1) & 0xFF), "length-1 low") ||
          sbst_dsp_write(h, b, (uint8_t)((bytes - 1) >> 8), "length-1 high: the card starts asking for data")) { rc = 1; break; }
      t0 = sbst_ms();
      ddst_say("%s playing %u bytes, %.1f ms at %u Hz", tag, (unsigned)bytes, ms, (unsigned)rate);
      if (sbst_wait(h, b, t0, ms + 5.0, poll_us, spin, tag)) { rc = 1; break; }
      if (sbst_finish(h, tag)) { rc = 1; started = 0; break; }
      started = 0;
      if (sbst_dead) { rc = 1; break; }
      if (probe == 1 && sbpr_check(h, "DDMA_FINISH (window writes, then its own config read)")) { rc = 1; break; }
      if (!poll_us) {
        if (sbst_mixer(h, b, 0x82, &m)) { rc = 1; break; }
        if (probe == 1 && sbpr_check(h, "the mixer read (write 8224 = 82h, read 8225)")) { rc = 1; break; }
        ddst_say("%s block end IRQ %s (mixer 82h = %02X)", tag, m == 0xFF ? "unknown (no mixer)" : (m & 1) ? "pending: the card finished the block" : "NOT pending", m);
      }
      ddst_say("%s acknowledge: read %04X", tag, (unsigned)(b + 0x0E));
      if (sbst_in(h, (uint16_t)(b + 0x0E), &s)) { rc = 1; break; }
      if (probe == 1 && sbpr_check(h, "read 822E (IRQ acknowledge)")) { rc = 1; break; }
      if (!poll_us && m != 0xFF && !(m & 1)) {
        ddst_say("%s the card did not report the block done: it may still be asking under the finished channel", tag);
        sbst_emergency(h, b, ch, 0);
        rc = 1; break;
      }
    }
  } else if (mode7 == 1) {
    /* Stage 7 mode=autoinit: the host buffer is a ring of 8 blocks, armed
       once with 8237 auto-initialize.  At each terminal count the IT8888
       reloads address and count by itself, so the card's DREQ is never left
       unanswered.  refill=1 rewrites the ring ahead of the card (position
       from the sample clock), as the bridge would; refill=0 plays a steady
       tone of whole periods. */
    uint32_t L = session ? ringlen : 8u * bytes, polls = 0, fills = 0, nirq = 0;
    uint32_t s_timed = 0, s_ack = 0;
    double c_anchor = 0.0, t_anchor = 0.0, play_ms = seconds * 1000.0, apo_base = 0.0, t_d0 = 0.0;
    int apo_round = 0, apo_done = 0;
    unsigned apk;
    double s_gap = 0.0, s_last_irq = 0.0, s_first = 0.0;
    static double irq_t[4096];
    double blk_ms = (double)bytes * 1000.0 / (double)rate, t0, t, last_fill = 0.0, last = 0.0, gmax = 0.0;
    sbst_gen g;
    uint8_t s = 0;
    memset(&g, 0, sizeof(g));
    g.rate = rate;
    g.stereo = (int)stereo;
    g.sb16 = (int)sb16;
    if (refill) { g.fa = (double)hz; g.fb = (double)hz * 1.5; }
    else {
      uint32_t k = (uint32_t)((double)hz * (double)L / (double)rate + 0.5);
      if (!k) k = 1;
      g.fa = g.fb = (double)k * (double)rate / (double)L;
    }
    if (refill)
      ddst_say("DMA_WRITE the ring: %u bytes (%s %u), square wave alternating %u / %u Hz each second, continuous phase",
               (unsigned)L, session ? "a session ring; blocks of" : "8 blocks of", (unsigned)bytes, hz, hz * 3u / 2u);
    else
      ddst_say("DMA_WRITE the ring: %u bytes (8 blocks of %u), steady %.2f Hz square wave of whole periods, continuous phase across the wrap",
               (unsigned)L, (unsigned)bytes, g.fa);
    if (sbst_fill(h, wr, &g, L, L)) { rc = 1; goto out; }
    /* 2026-12-13: arm where stages 4-6 do (gate right after A6h), then send
       48h lo hi and the start command with the channel live.  A config cycle
       after 48h FF 07 failed 3 of 7 (16:59, 19:26, 20:43); after A6h it never
       has.  48h only stores the block size (sbdsp.cpp), and the card asks for
       data only after 1Ch, so an unmasked channel waits as in stage 4. */
    if (oplro) {
      ddst_say("oplreadonly=%u: %u reads of %04X (OPL status) a second in %u bursts a second during the ring; NO card write except the usual DSP commands and DAh",
               oplro, oplro, (unsigned)b, oplhz);
      if (winhi > 0.0) ddst_say("opl: oplwin=%.1f-%.1f ms after the last card IRQ", winlo, winhi);
    } else if (opl) {
      ddst_say("opl=%u: %u OPL register writes a second in %u bursts a second during the ring (A0-A8, keys off: silent)%s; first key off on all 9 channels, card idle",
               opl, opl, oplhz, oplread == 3 ? ", a status read of base+0 before each write (select and data), none after" : oplread == 2 ? ", a status read of base+0 between select and data and after each" : oplread ? ", a status read of base+0 after each" : ", writes only, as the bridge sends them");
      if (wgap) ddst_say("opl: wgap=%u us between each select and its data write", wgap);
      if (oplgap) ddst_say("opl: oplgap=%u us after each data write (spin, no bus access)", oplgap);
      if (oplnote == 1) ddst_say("oplnote=1: a HIGH OPL beep (about 1760 Hz) on channel 0, pulsing 250 ms on / 250 ms off from 1 s into the ring to 1 s before its end; the bursts use A1-A8 only");
      if (sbst_opl_keyoff(h, b)) { rc = 1; goto out; }
      if (oplnote == 2) {
        ddst_say("oplnote=2: a steady HIGH OPL note (about 1760 Hz) on channel 0 NOW, 2 s with no DMA, then the ring starts with the note held, then 2 s after the ring, then key off. Listen: does the high note drop out while the SB tone plays?");
        if (sbst_hinote_on(h, b)) { rc = 1; goto out; }
        { double tw = sbst_ms() + 2000.0; while (sbst_ms() < tw) Sleep(10); }
        ddst_say("oplnote=2: 2 s of the high note alone done; the ring starts now (the note stays keyed on)");
      }
      if (winhi > 0.0) ddst_say("opl: oplwin=%.1f-%.1f: bursts only %.1f to %.1f ms after the last card IRQ seen (block %.3f ms); the rate is kept by larger bursts", winlo, winhi, winlo, winhi, blk_ms);
      sbst_opl_w = 0; sbst_opl_maxms = 0.0;
    }
    if ((apogee || scl) && sbst_mix_prime(h, b)) { rc = 1; goto out; }
    i = sbst_arm_ai(h, ch, L, (int)via, "ring");
    if (i) { if (i == 2) sbst_emergency(h, b, ch, 2); rc = 1; goto out; }
    started = 1;
    if (scl >= 2) {
      if (sbst_scloop(h, b, scl, rate, tc, &started)) rc = 1;
      goto scl_end;
    }
    if (scl == 1) {
      sbst_raw = 1; sbst_raw_w = 0; sbst_ww = 0;
      ddst_say("scloop step 1: the ring is armed (after 40h %02X, %u Hz); a plain auto-init session with %u-byte blocks and the DAh stop; only the rate is new; every card write now followed by a read of %04X",
               tc, (unsigned)rate, (unsigned)bytes, (unsigned)b);
    }
    if (apogee) {
      sbst_raw = 1; sbst_raw_w = 0; sbst_ww = 0;
      ddst_say("apogee: the ring is armed (after 40h D2, as the bridge does); from now on every card write is followed by a read of %04X", (unsigned)b);
      for (apk = 1; apk <= 2 && !rc; ++apk) {
        /* the order logged from Duke3D (sim duke-dsp, 15:08): D0h, D3h,
           reset, reset, E1h, 40h A5 (ROTT: one such cycle) */
        ddst_say("apogee: init cycle %u/2, channel live, card idle: D0h, D3h, DSP reset, DSP reset, E1h, 40h A5 (as Duke3D sends it)", apk);
        if (sbst_dsp_write(h, b, 0xD0, "pause (card idle)") || sbst_dsp_write(h, b, 0xD3, "speaker off") ||
            sbst_apo_reset(h, b, "init, ring armed") || sbst_apo_reset(h, b, "init, again") || sbst_apo_version(h, b) ||
            sbst_dsp_write(h, b, 0x40, "set time constant") || sbst_dsp_write(h, b, tc, "time constant")) rc = 1;
      }
      if (rc) goto out;
      /* 2026-12-13 14:46: with D1h at startup the card played nothing (clicks
         only): the PicoGUS honours the init cycles' D3h, so the game's one
         D1h must come after them, right before it plays */
      ddst_say("apogee: start as Duke3D and ROTT send it: D0h, D3h, 40h %02X, D1h, 48h %02X %02X, 1Ch (the one D1h comes after the last D3h/reset, or the card stays silent)",
               tc, (unsigned)((bytes - 1) & 0xFF), (unsigned)((bytes - 1) >> 8));
      if (sbst_dsp_write(h, b, 0xD0, "pause (card idle)") || sbst_dsp_write(h, b, 0xD3, "speaker off") ||
          sbst_dsp_write(h, b, 0x40, "set time constant (no re-arm: the bridge only changes its clock)") ||
          sbst_dsp_write(h, b, tc, "time constant") || sbst_dsp_write(h, b, 0xD1, "speaker on")) { rc = 1; goto out; }
    }
    /* 2026-12-14: read after write from 48h on (was: from after 48h FF 01).
       The 01h write was followed straight by the mixer prime's 8224 = 82
       write, a real back-to-back pair on the armed ring (card not asking
       yet): "1 of them right after another card write" at 01:13. */
    if (stereo || sb16) {
      sbst_raw = 1; sbst_raw_w = 0; sbst_ww = 0;
      ddst_say("%s: from the %s command on, every card write is followed by a read of %04X (the bridge's read after write)",
               sb16 ? "sb16" : "stereo", sb16 ? "start" : "block size", (unsigned)b);
    }
    if (sb16) {
      uint32_t len = bytes / (sb16_w16 ? 2u : 1u) - 1u;
      uint8_t cmd = sb16_w16 ? 0xB6 : 0xC6, md = (uint8_t)((sb16_w16 ? 0x10 : 0x00) | (sb16 >= 3 ? 0x20 : 0x00));
      if (sbst_mix_prime(h, b) ||
          sbst_dsp_write(h, b, cmd, sb16_w16 ? "SB16 16-bit auto-init DMA output (B6h)" : "SB16 8-bit auto-init DMA output (C6h)") ||
          sbst_dsp_write(h, b, md, md == 0x00 ? "mode 00h: unsigned mono" : md == 0x10 ? "mode 10h: signed mono" : md == 0x20 ? "mode 20h: unsigned stereo" : "mode 30h: signed stereo") ||
          sbst_dsp_write(h, b, (uint8_t)(len & 0xFF), "length-1 low (samples, both channels counted)") ||
          sbst_dsp_write(h, b, (uint8_t)(len >> 8), "length-1 high: the card starts asking")) { rc = 1; goto out; }
      goto sb16_started;
    }
    if (sbst_dsp_write(h, b, 0x48, "set block size") ||
        sbst_dsp_write(h, b, (uint8_t)((bytes - 1) & 0xFF), "block-1 low") ||
        sbst_dsp_write(h, b, (uint8_t)((bytes - 1) >> 8), "block-1 high")) { rc = 1; goto out; }
    if (sbst_mix_prime(h, b) || sbst_dsp_write(h, b, stereo == 2 ? 0x90 : 0x1C,
                                               stereo == 2 ? "8-bit HIGH-SPEED auto-init DMA output: the card starts asking and ignores DSP commands until a reset"
                                                           : "8-bit auto-init DMA output: the card starts asking")) { rc = 1; goto out; }
sb16_started:
apo_again:
    sbst_live = 1;
    if (!apo_round) sbst_live_writes = 0;
    polls = 0; fills = 0; nirq = 0; s_timed = 0; s_ack = 0; s_gap = 0.0; s_last_irq = 0.0; s_first = 0.0;
    t0 = sbst_ms();
    ddst_say("ring: playing %.0f s with no re-arm%s%s (lines not flushed one by one)", play_ms / 1000.0,
             refill ? "; rewriting the ring half a ring ahead every 50 ms" : "",
             poll_us ? "; reading 2xEh between" : "");
    ddst_flush = 0;
    if (session) {
      /* The bridge's session ring (core/isa8888_bridge.c ses_service):
         position from the clock, re-anchored at each card IRQ; mixer 82h
         (index write + data read) about every 1 ms only from 3 ms before
         the expected block end; on bit 0 the game's 2xEh read; with no IRQ
         by 5 ms + 0.2 % late, a timed block end.  After each block end one
         DMA_WRITE keeps the ring 40 ms ahead of the card (host memory). */
      double win = 3.0 * rate / 1000.0;
      c_anchor = 0.0; t_anchor = t0;
      uint32_t lead = (uint32_t)(0.040 * rate) + 1u;
      ddst_say("session: block %u bytes (%.3f ms), ring %u bytes, mixer 82h from %.1f bytes before each block end, refill %u bytes ahead",
               (unsigned)bytes, blk_ms, (unsigned)L, win, (unsigned)lead);
      double per_ms = blk_ms * 1.000932; /* the card's measured clock */
      if (!mixer)
        ddst_say("session mixer=0: no mixer access; a 2xEh read (the game's acknowledgement) %.4f ms apart, 0.5 ms after each expected block end", per_ms);
      while (!mixer && !sbst_stop_req && (t = sbst_ms()) < t0 + play_ms) {
        if (sbst_opl_burst(h, b, opl, oplhz, t)) { rc = 1; break; }
        double due = t0 + (double)(nirq + 1u) * per_ms + 0.5;
        if (t >= due) {
          if (sbst_in(h, (uint16_t)(b + 0x0E), &s)) { rc = 1; break; }
          s_ack++;
          nirq++;
          if (sbst_fill(h, wr, &g, (uint32_t)((sbst_ms() - t0) * rate / 1000.0) + lead, L)) { rc = 1; break; }
          fills++;
        } else if (!opl && due - t > 25.0) {
          Sleep(1);
        } else {
          double until = t + 0.5;
          while (sbst_ms() < until) YieldProcessor();
        }
      }
      if (mixw)
        ddst_say("mixwrite=%u: every %u ms 2x4 = 04h, 2x5 = DDh/FFh (a game's voice volume), each followed by a read of %04X%s",
                 mixw, mixw, (unsigned)b, mixrestore ? "; then the bridge's restore: 2x4 = 82h and a read (NEW: a bridge write during the transfer)"
                                                     : "; mixrestore=0: no restore, no poll after the first: block ends from the clock (the bridge's fallback)");
      while (mixer && !sbst_stop_req && (t = sbst_ms()) < t0 + play_ms) {
        if (sbst_opl_burst(h, b, opl, oplhz, t)) { rc = 1; break; }
        if (sbst_mixw(h, b, t)) { rc = 1; break; }
        double est = c_anchor + (t - t_anchor) * rate / 1000.0, kb = (double)(nirq + 1u) * bytes;
        /* 2026-12-14 (sb16=2 sounded glitchy): the refill ran only at each block
           end, lead bytes ahead; with a lead shorter than the block (2048-byte
           blocks: lead 445 at 11111, 883 at 22050, 1765 at 44100 bytes/s) the
           card read the rest of each block before it was written and played the
           ring's previous lap there.  Keep the lead between block ends too, as
           the bridge does every tick (host memory only, no bus access). */
        /* Bounds: writes go only from the written end g.n (already lead - 256
           bytes or more ahead of the card) up to the card's position + lead,
           the position taken no further than the next block end kb (no IRQ
           yet, so the card is not past it); lead (40 ms) is far below the ring
           (32768), so nothing the card has yet to read is rewritten. */
        double pos_c = est < kb ? est : kb;
        if (refill && apo_base + pos_c + (double)lead >= (double)g.n + 256.0) {
          if (sbst_fill(h, wr, &g, (uint32_t)(apo_base + pos_c) + lead, L)) { rc = 1; break; }
          fills++;
        }
        /* the card's IRQ may come late (does it wait for the ack?): keep
           polling for three blocks before counting a timed block end */
        double late = 3.0 * bytes + kb / 500.0;
        if (est + win >= kb && sbst_mixw_lost) {
          /* mixrestore=0: the card's index is 04h: no poll; at the clock's
             block end the game's 2xEh read, as with the bridge's fallback */
          if (est < kb) { double until = t + 0.5; while (sbst_ms() < until) YieldProcessor(); continue; }
          if (sbst_in(h, (uint16_t)(b + 0x0E), &s)) { rc = 1; break; }
          s_timed++;
          nirq++;
          if (sbst_fill(h, wr, &g, (uint32_t)(apo_base + c_anchor + (sbst_ms() - t_anchor) * rate / 1000.0) + lead, L)) { rc = 1; break; }
          fills++;
        } else if (est + win >= kb) {
          uint8_t m = 0;
          if (sbst_mix82(h, b, &m)) { rc = 1; break; }
          polls++;
          if (m != 0xFF && (m & sb16_ibit)) {
            double t_irq = sbst_ms();
            if (ackdelay) { double until = t_irq + ackdelay / 1000.0; while (sbst_ms() < until) YieldProcessor(); }
            if (sbst_in(h, (uint16_t)(b + sb16_ack), &s)) { rc = 1; break; }
            s_ack++;
            if (s_ack == 1) s_first = t_irq;
            c_anchor = kb; t_anchor = t_irq;
            if (nirq && t_anchor - s_last_irq > s_gap) s_gap = t_anchor - s_last_irq;
            s_last_irq = t_anchor;
            sbst_last_irq_t = t_irq;
            nirq++;
          } else if (est >= kb + late) {
            s_timed++;
            nirq++;
          } else {
            double until = t + 1.0;
            while (sbst_ms() < until) YieldProcessor();
            continue;
          }
          if (sbst_fill(h, wr, &g, (uint32_t)(apo_base + c_anchor + (sbst_ms() - t_anchor) * rate / 1000.0) + lead, L)) { rc = 1; break; }
          fills++;
        } else if (!opl && (kb - win - est) * 1000.0 / rate > 25.0) {
          Sleep(1); /* Windows may sleep 15.6 ms: only when the window is far off (never with opl=: bursts on time) */
        } else {
          double until = t + 0.5;
          while (sbst_ms() < until) YieldProcessor();
        }
      }
    } else
    while (!sbst_stop_req && (t = sbst_ms()) < t0 + play_ms) {
      if (refill && t - last_fill >= 50.0) {
        uint32_t est = (uint32_t)((t - t0) * (double)rate / 1000.0);
        if (sbst_fill(h, wr, &g, est + L / 2u, L)) { rc = 1; break; }
        fills++;
        last_fill = t;
      }
      if (irqtime) {
        /* mixer 82h bit 0: the card's own 8-bit IRQ (its real block end);
           reading 2xEh acknowledges it */
        uint8_t m = 0;
        double until = t + 1.0;
        if (polls && t - last > gmax) gmax = t - last;
        last = t;
        if (sbst_mix82(h, b, &m)) { rc = 1; break; }
        polls++;
        if (m != 0xFF && (m & 1)) {
          if (nirq < sizeof(irq_t) / sizeof(irq_t[0])) irq_t[nirq++] = sbst_ms() - t0;
          if (sbst_in(h, (uint16_t)(b + 0x0E), &s)) { rc = 1; break; }
        }
        while (sbst_ms() < until) YieldProcessor();
      } else if (poll_us) {
        if (polls && t - last > gmax) gmax = t - last;
        last = t;
        if (sbst_in(h, (uint16_t)(b + 0x0E), &s)) { rc = 1; break; }
        polls++;
        if (!spin) Sleep(poll_us / 1000u);
        else { double until = t + (double)poll_us / 1000.0; while (sbst_ms() < until) YieldProcessor(); }
      } else {
        Sleep(1);
      }
    }
    ddst_flush = 1;
    if (session)
      ddst_say("session: %.0f ms played, %u card IRQs acknowledged, %u timed block ends (card IRQ late or missed), %u mixer 82h polls, %u refills; longest time between two card IRQs %.3f ms (block %.3f ms)",
               sbst_ms() - t0, s_ack, s_timed, polls, fills, s_gap, blk_ms);
    if (mixw)
      ddst_say("mixwrite: %u game-like mixer writes (%u card writes%s), slowest pattern %.3f ms; then %u card IRQs seen and %u block ends from the clock%s",
               sbst_mixw_n, sbst_mixw_w, mixrestore ? ", restores included" : "", sbst_mixw_maxms, s_ack, s_timed,
               mixrestore ? " (expected: all from the card, as before the first write)" : " (expected: from the clock after the first write)");
    if (session && !mixer)
      ddst_say("session mixer=0: %u 2xEh reads at clock block ends, no mixer access", s_ack);
    else if (session && s_ack > 1 && sbst_mixw_lost)
      ddst_say("session: no card block period: the card IRQs stopped at the first mixer write (mixrestore=0), so first-to-last card IRQ does not span the timed ends");
    else if (session && s_ack > 1)
      ddst_say("session: card block period %.4f ms measured (first to last card IRQ, %u periods; timed ends count as one), %.4f ms expected at %u Hz; ack delay %u us",
               (s_last_irq - s_first) / (double)(s_ack - 1u + s_timed), (unsigned)(s_ack - 1u + s_timed), blk_ms, (unsigned)rate, ackdelay);
    else
    ddst_say("ring: %.0f ms played, %u refills, %u %s (last %02X, longest time between two polls %.3f ms)",
             sbst_ms() - t0, fills, polls, irqtime ? "mixer 82h polls" : "reads of 2xEh", s, gmax);
    if (irqtime) {
      if (nirq < 3) ddst_say("irqtime: only %u card IRQs seen (mixer 82h bit 0): no clock comparison", nirq);
      else {
        /* least-squares slope of IRQ time against IRQ number */
        double sx = 0, sy = 0, sxx = 0, sxy = 0, slope, exp_ms = (double)bytes * 1000.0 / (double)rate, jmax = 0.0;
        uint32_t k2;
        for (k2 = 0; k2 < nirq; ++k2) { sx += k2; sy += irq_t[k2]; sxx += (double)k2 * k2; sxy += (double)k2 * irq_t[k2]; }
        slope = (nirq * sxy - sx * sy) / (nirq * sxx - sx * sx);
        for (k2 = 1; k2 < nirq; ++k2) { double d = irq_t[k2] - irq_t[k2 - 1] - exp_ms; if (d < 0) d = -d; if (d > jmax) jmax = d; }
        ddst_say("irqtime: %u card IRQs, first at %.3f ms, last at %.3f ms; block period %.4f ms measured, %.4f ms expected: card clock %+.0f ppm against the host; largest single-period error %.3f ms",
                 nirq, irq_t[0], irq_t[nirq - 1], slope, exp_ms, (exp_ms / slope - 1.0) * 1e6, jmax);
        ddst_say("irqtime: a missing period (about %.0f ms between two IRQs) would mean the card waited on DREQ", 2.0 * exp_ms);
      }
    }
    /* apogee=stop|restart: stop the card the way the Apogee games do at
       quit, with the ring armed and live: D0h, D3h, DSP reset.  PicoGUS
       v4.1.1 keeps a raised DREQ across D0h and a reset until one more DACK;
       the live channel gives it within microseconds.  Then apowait ms (the
       game's reset to the bridge's exit or its next start), the states, a
       read, the gate and the FINISH (the bridge's exit when the card is
       idle: read 022C, finish). */
    if (!rc && (apogee == 2 || (apogee == 3 && apo_round == 0))) {
      uint8_t m = 0, sc = 0, se = 0;
      ddst_flush = 1;
      ddst_say("apogee: the game's stop as logged (sim, both games): D0h, D3h, D0h, D3h, DSP reset while the card is asking in auto-init, each write followed by a read of %04X", (unsigned)b);
      if (sbst_dsp_write(h, b, 0xD0, "pause: the card stops; it keeps a raised request until one more DACK, which the live ring gives")) rc = 1;
      t_d0 = sbst_ms();
      if (!rc && (sbst_dsp_write(h, b, 0xD3, "speaker off") || sbst_dsp_write(h, b, 0xD0, "pause again (already paused)") ||
                  sbst_dsp_write(h, b, 0xD3, "speaker off again"))) rc = 1;
      if (!rc && sbst_apo_reset(h, b, "the game's, at quit")) rc = 1;
      if (!rc) {
        sbst_live = 0;
        /* the card's ring position: the bytes it took (from the last IRQ and the clock) and the one request served after D0h */
        apo_base += c_anchor + (t_d0 - t_anchor) * rate / 1000.0 + 1.0;
        ddst_say("apogee: card idle (the reset's AAh came %.1f ms after D0h); the ring stays armed and live, as in the bridge; now %u ms off the bus (apowait=)",
                 sbst_ms() - t_d0, apowait);
        { double tw = sbst_ms() + (double)apowait; while (sbst_ms() < tw) Sleep(1); }
        if (sbst_in(h, (uint16_t)(b + 5), &m) || sbst_in(h, (uint16_t)(b + 0x0C), &sc) || sbst_in(h, (uint16_t)(b + 0x0E), &se)) rc = 1;
        else
          ddst_say("apogee: states after the wait: mixer 82h = %02X (%s), %04X = %02X (bit 7 %s), %04X = %02X (bit 7 %s; this read also acknowledges any 8-bit IRQ)",
                   m, m == 0xFF ? "no mixer answer" : (m & 1) ? "an 8-bit block-end IRQ was pending" : "no block-end IRQ pending",
                   (unsigned)(b + 0x0C), sc, (sc & 0x80) ? "set: DSP busy" : "clear: DSP ready",
                   (unsigned)(b + 0x0E), se, (se & 0x80) ? "set: a byte waits" : "clear: nothing to read");
      }
      if (!rc && apogee == 3) {
        ddst_say("apogee restart: a second transfer on the same armed ring: D1h (the stop's D3h silenced the card), 40h %02X, 48h, 1Ch, then 5 s, then the DAh stop", tc);
        if (sbst_dsp_write(h, b, 0xD1, "speaker on") || sbst_dsp_write(h, b, 0x40, "set time constant") || sbst_dsp_write(h, b, tc, "time constant") ||
            sbst_dsp_write(h, b, 0x48, "set block size") ||
            sbst_dsp_write(h, b, (uint8_t)((bytes - 1) & 0xFF), "block-1 low") ||
            sbst_dsp_write(h, b, (uint8_t)((bytes - 1) >> 8), "block-1 high") ||
            sbst_dsp_write(h, b, 0x1C, "8-bit auto-init DMA output: the card starts asking again")) rc = 1;
        if (!rc) { apo_round = 1; play_ms = 5000.0; goto apo_again; }
      } else if (!rc) {
        ddst_say("apogee stop: read %04X so the last card access before the finish is a read (the bridge's exit with the card idle)", (unsigned)(b + 0x0C));
        if (sbst_in(h, (uint16_t)(b + 0x0C), &sc)) rc = 1;
        else {
          if (sbst_finish(h, "apogee")) rc = 1;
          started = 0;
        }
      }
      apo_done = 1;
    }
    /* End (stop rule, see sbst_emergency): stop the card while the channel
       is live.  DAh: the card plays to the end of its current block, raises
       its block IRQ and stops asking (sbdsp.cpp: the DMA ISR sees autoinit 0
       at the block end, clears dma_enabled and starts no new request, so
       DRQ is low).  Wait for that IRQ (mixer 82h bit 0), at most one block +
       50 ms, and only then FINISH.  No DSP reset after the FINISH: in run
       16:27:36 the reset after a FINISH under a playing card left DRQ high
       and the next command froze. */
    if (!rc) {
      uint8_t m = 0;
      double ts, tw, lim = blk_ms + 50.0, seen = -1.0;
      int pend = 0;
      if (apo_done) goto apo_end;
      if (stereo == 2) {
        /* high-speed: the DSP takes no command until a reset (DAh would be
           ignored): DSP reset with the channel live, as the no-IRQ path below
           and Doom's exit; one more DACK serves the card's last request */
        ddst_say("ring stop (stereo=2, high-speed): DSP reset while the channel is live (01, read, 1 ms, 00, read), 2 ms, then a read of %04X", (unsigned)(b + 0x0C));
        if (sbst_out(h, (uint16_t)(b + 6), 0x01) || sbst_in(h, b, &s)) rc = 1;
        else { Sleep(1); if (sbst_out(h, (uint16_t)(b + 6), 0x00) || sbst_in(h, b, &s)) rc = 1; else sbst_spin_ms(2.0); }
        if (!rc && sbst_in(h, (uint16_t)(b + 0x0C), &s)) rc = 1;
        goto st2_fin;
      }
      if (sbst_dsp_write(h, b, sb16_w16 ? 0xD9 : 0xDA, sb16_w16 ? "exit 16-bit auto-init (D9h): the card finishes its current block, then stops asking"
                                                         : "exit auto-init: the card finishes its current block, then stops asking")) rc = 1;
      ts = sbst_ms();
      if (!rc && sbst_mixw_lost) {
        /* mixrestore=0: the card's index is 04h; no index write while it
           still plays its last block: wait one block + 50 ms off the bus
           (it has stopped by then), then 82h with the card idle */
        ddst_say("ring stop (mixrestore=0): no mixer poll while the card plays its last block: %.0f ms off the bus, then index 82h with the card idle", lim);
        while (sbst_ms() < ts + lim) Sleep(1);
        sbst_live = 0;
        if (sbst_mixer(h, b, 0x82, &m)) rc = 1;
        else {
          ddst_say("ring stop: mixer 82h = %02X%s", m, (m != 0xFF && (m & 1)) ? ": the block-end IRQ after DAh is pending, the card has stopped" : ": NO block-end IRQ pending");
          if (m != 0xFF && (m & 1)) seen = lim;
          m = 0; /* the paths below: already handled */
        }
      } else
      if (!rc && sbst_mixer(h, b, 0x82, &m)) rc = 1;
      if (!rc && m != 0xFF && (m & sb16_ibit)) {
        pend = 1;
        ddst_say("ring stop: a block IRQ was already pending: acknowledge it (read %04X), then wait for the next one", (unsigned)(b + sb16_ack));
        if (sbst_in(h, (uint16_t)(b + sb16_ack), &s)) rc = 1;
      }
      if (!rc && m == 0xFF) {
        ddst_say("ring stop: no mixer answer: waiting %.0f ms (one block + 50 ms) off the bus", lim);
        while (sbst_ms() < ts + lim) Sleep(1);
      } else if (!rc && !sbst_mixw_lost) {
        ddst_say("ring stop: reading mixer 82h about every 1 ms for the block-end IRQ, at most %.0f ms (lines not flushed one by one)", lim);
        ddst_flush = 0;
        while ((tw = sbst_ms()) < ts + lim) {
          if (sbst_mix82(h, b, &m)) { rc = 1; break; }
          if (m & sb16_ibit) { seen = sbst_ms() - ts; break; }
          while (sbst_ms() < tw + 1.0) YieldProcessor();
        }
        ddst_flush = 1;
        if (!rc && seen >= 0.0)
          ddst_say("ring stop: block-end IRQ %.1f ms after %s (mixer 82h = %02X): the card has stopped asking", seen, sb16_w16 ? "D9h" : "DAh", m);
        if (!rc && seen >= 0.0) sbst_live = 0;
      }
      if (!rc && seen < 0.0 && pend) {
        /* 2026-12-13: an IRQ was pending at DAh and none came within one
           block + 50 ms, so the acknowledged one was the card's last block
           end (after DAh it stops at its next block end, which would have
           come by now).  No DSP reset: that is two card writes, and the
           card is not asking.  The read below still comes before the finish. */
        ddst_say("ring stop: no further block-end IRQ within %.0f ms: the acknowledged one was the last, the card has stopped asking (no DSP reset)", lim);
        sbst_live = 0;
        ddst_say("ring stop: read %04X so the last card access before the finish is a read", (unsigned)(b + 0x0C));
        if (sbst_in(h, (uint16_t)(b + 0x0C), &s)) rc = 1;
      } else if (!rc && seen < 0.0) {
        /* No IRQ at all: the card may still be playing (slower clock).  A
           DSP reset while the channel is live ends it: one more DACK serves
           its last request. */
        ddst_say("ring stop: no block-end IRQ within %.0f ms%s: DSP reset while the channel is live, then 2 ms for its last request",
                 lim, pend ? " (the acknowledged one may have been the last)" : "");
        if (sbst_out(h, (uint16_t)(b + 6), 0x01) || (sbst_raw && sbst_in(h, b, &s))) rc = 1;
        else { Sleep(1); if (sbst_out(h, (uint16_t)(b + 6), 0x00) || (sbst_raw && sbst_in(h, b, &s))) rc = 1; else sbst_spin_ms(2.0); }
        if (!rc) {
          /* the last card access before the finish gate is a read (reads
             before a config cycle: never a wedge today); 2xCh has no side effect */
          ddst_say("ring stop: read %04X so the last card access before the finish is a read", (unsigned)(b + 0x0C));
          if (sbst_in(h, (uint16_t)(b + 0x0C), &s)) rc = 1;
        }
      }
st2_fin:
      sbst_live = 0; /* the reset above or the finish below ends any request */
      if (!rc) {
        if (sbst_finish(h, "ring")) { rc = 1; started = 0; }
        else {
          started = 0;
          ddst_say("ring acknowledge: read %04X", (unsigned)(b + sb16_ack));
          if (sbst_in(h, (uint16_t)(b + sb16_ack), &s)) rc = 1;
        }
      }
      if (!rc && stereo && !started && sbst_st_restore(h, b)) rc = 1;
apo_end:;
    }
scl_end:
    sbst_raw = 0;
  } else if (mode7 == 2) {
    /* Stage 7 mode=fastrearm: as mode=segments, but each segment holds whole
       periods of the tone (no phase jump at the restart from offset 0), and
       FINISH + ARM + START run back to back with no log line between them. */
    uint32_t seg = 8u * bytes, armed = seg + 2048u, k32;
    double seg_ms = (double)seg * 1000.0 / (double)rate, t0, tt[5], gap_max = 0.0;
    unsigned nseg = (unsigned)((seconds * 1000.0 + seg_ms - 1.0) / seg_ms), k;
    sbst_gen g;
    uint8_t s = 0;
    memset(&g, 0, sizeof(g));
    g.rate = rate;
    k32 = (uint32_t)((double)hz * (double)seg / (double)rate + 0.5);
    if (!k32) k32 = 1;
    g.fa = g.fb = (double)k32 * (double)rate / (double)seg;
    ddst_say("DMA_WRITE %u bytes: steady %.2f Hz square wave, whole periods per %u-byte segment (the slack continues the same wave)",
             (unsigned)armed, g.fa, (unsigned)seg);
    if (sbst_fill(h, wr, &g, armed, 65536u)) { rc = 1; goto out; }
    /* 2026-12-13: arm where stages 4-6 do (gate right after A6h), then send
       48h lo hi and the start command with the channel live.  A config cycle
       after 48h FF 07 failed 3 of 7 (16:59, 19:26, 20:43); after A6h it never
       has.  48h only stores the block size (sbdsp.cpp), and the card asks for
       data only after 1Ch, so an unmasked channel waits as in stage 4. */
    i = sbst_arm(h, ch, armed, "seg 1");
    if (i) { if (i == 2) sbst_emergency(h, b, ch, 2); rc = 1; goto out; }
    started = 1;
    if (sbst_dsp_write(h, b, 0x48, "set block size") ||
        sbst_dsp_write(h, b, (uint8_t)((bytes - 1) & 0xFF), "block-1 low") ||
        sbst_dsp_write(h, b, (uint8_t)((bytes - 1) >> 8), "block-1 high")) { rc = 1; goto out; }
    if (sbst_mix_prime(h, b) || sbst_dsp_write(h, b, 0x1C, "8-bit auto-init DMA output: the card starts asking")) { rc = 1; goto out; }
    t0 = sbst_ms();
    for (k = 1; k <= nseg && !rc; ++k) {
      char tag[16];
      if (sbst_stop_req && nseg > k) nseg = k; /* Ctrl-C: this segment is the last (DAh, finish) */
      snprintf(tag, sizeof(tag), "seg %u/%u", k, nseg);
      if (k == nseg && sbst_dsp_write(h, b, 0xDA, "exit auto-init after the current block")) { rc = 1; break; }
      if (sbst_wait(h, b, t0, k == nseg ? (double)bytes * 1000.0 / rate + 5.0 : seg_ms, poll_us, spin, tag)) { rc = 1; break; }
      if (k == nseg) {
        if (sbst_finish(h, tag)) { rc = 1; started = 0; break; }
        started = 0;
        break;
      }
      {
        IT8888_DDMA_FINISH_RESULT fr;
        ddst_say("%s -> %u: throw-away config read, DDMA_FINISH, DDMA_ARM count %u, DDMA_START back to back, no log line in between (times follow)",
                 tag, k + 1, (unsigned)armed);
        i = sbst_rearm_quiet(h, ch, armed, tt, &fr);
        t0 = tt[4];
        ddst_say("%s   config read %.3f ms, FINISH %.3f ms (cfg04=%08X retries=%u), ARM %.3f ms, START %.3f ms: channel masked at most %.3f ms (card ring lasts %.2f ms)",
                 tag, tt[1] - tt[0], tt[2] - tt[1], fr.CfgCmdStatus, fr.ReadRetries, tt[3] - tt[2], tt[4] - tt[3], tt[4] - tt[1], 8000.0 / (double)rate);
        if (tt[4] - tt[1] > gap_max) gap_max = tt[4] - tt[1];
        if (i == 3) { ddst_say("%s   finish gate: the throw-away config read was slow or refused: NO DDMA_FINISH, no more card or window access; power the PC off", tag); rc = 1; started = 0; break; }
        if (i == 1) { ddst_say("%s   IT8888 NOT RESPONDING after FINISH: touch nothing, reboot", tag); rc = 1; started = 0; break; }
        if (i == 2) { ddst_say("%s   ARM or START failed: stop path", tag); sbst_emergency(h, b, ch, 0); rc = 1; started = 0; break; }
        if (sbst_slow(h, tt[4] - tt[0], "the re-arm")) { ddst_say("%s   SLOW re-arm (%.1f ms): stopping", tag, tt[4] - tt[0]); rc = 1; break; }
      }
    }
    ddst_say("fastrearm: longest masked time %.3f ms", gap_max);
    if (!rc) {
      ddst_say("acknowledge: read %04X", (unsigned)(b + 0x0E));
      if (sbst_in(h, (uint16_t)(b + 0x0E), &s)) rc = 1;
    }
  } else {
    /* Stage 7: auto-init.  The DSP block is `bytes`; the host buffer holds 8
       blocks + 2 KB slack; each segment is armed for all of it and finished
       after 8 blocks of time, then armed again (the card waits on DREQ in
       between, as with the bridge). */
    uint32_t seg = 8u * bytes, armed = seg + 2048u;
    double seg_ms = (double)seg * 1000.0 / (double)rate, t0;
    unsigned nseg = (unsigned)((seconds * 1000.0 + seg_ms - 1.0) / seg_ms), k;
    uint8_t s = 0;
    /* 2026-12-13: arm where stages 4-6 do (gate right after A6h), then send
       48h lo hi and the start command with the channel live.  A config cycle
       after 48h FF 07 failed 3 of 7 (16:59, 19:26, 20:43); after A6h it never
       has.  48h only stores the block size (sbdsp.cpp), and the card asks for
       data only after 1Ch, so an unmasked channel waits as in stage 4. */
    i = sbst_arm(h, ch, armed, "seg 1");
    if (i) { if (i == 2) sbst_emergency(h, b, ch, 2); rc = 1; goto out; }
    started = 1;
    if (sbst_dsp_write(h, b, 0x48, "set block size") ||
        sbst_dsp_write(h, b, (uint8_t)((bytes - 1) & 0xFF), "block-1 low") ||
        sbst_dsp_write(h, b, (uint8_t)((bytes - 1) >> 8), "block-1 high")) { rc = 1; goto out; }
    for (k = 1; k <= nseg && !rc; ++k) {
      char tag[16];
      if (sbst_stop_req && nseg > k) nseg = k; /* Ctrl-C: this segment is the last (DAh, finish) */
      snprintf(tag, sizeof(tag), "seg %u/%u", k, nseg);
      if (k > 1) {
        i = sbst_arm(h, ch, armed, tag);
        if (i) { if (i == 2) sbst_emergency(h, b, ch, 0); rc = 1; started = 0; break; }
        started = 1;
      }
      if (k == 1 && (sbst_mix_prime(h, b) || sbst_dsp_write(h, b, 0x1C, "8-bit auto-init DMA output: the card starts asking"))) { rc = 1; break; }
      t0 = sbst_ms();
      if (k == nseg) {
        if (sbst_dsp_write(h, b, 0xDA, "exit auto-init after the current block")) { rc = 1; break; }
      }
      if (sbst_wait(h, b, t0, k == nseg ? (double)bytes * 1000.0 / rate + 5.0 : seg_ms, poll_us, spin, tag)) { rc = 1; break; }
      if (sbst_finish(h, tag)) { rc = 1; started = 0; break; }
      started = 0;
    }
    if (!rc) {
      ddst_say("acknowledge: read %04X", (unsigned)(b + 0x0E));
      if (sbst_in(h, (uint16_t)(b + 0x0E), &s)) rc = 1;
    }
  }
  if (!rc && !sbst_dead) {
    sbst_dsp_write(h, b, 0xD3, "speaker off");
    if (probe == 1 && stage == 4 && !sbst_dead && sbpr_check(h, "write 822C = D3 (after reading 822C bit 7)")) rc = 1;
  }

out:
  if (stage >= 4 && stage <= 7) {
    if (sbst_stop_req) ddst_say("Ctrl-C: the play loop was cut short; the stop above ran as usual (check the finish and health lines)");
    if (sbst_done_ev) SetEvent(sbst_done_ev);
  }
  if (apogee || scl || stereo || sb16)
    ddst_say("%s: %u card writes while the ring was armed, %u of them right after another card write with no read between (expected 0, with oplread=2 or no opl=)",
             apogee ? "apogee" : scl ? "scloop" : stereo ? "stereo" : "sb16", sbst_raw_w, sbst_ww);
  if (stereo && sbst_st_old >= 0)
    ddst_say("stereo: the stage ended early: mixer 0Eh is still %02X (stereo); a DSP reset does not clear it. Put it back with: sb-step-test 2 mixset=0E:%02X",
             (unsigned)(sbst_st_old | 2), (unsigned)sbst_st_old);
  if (stage == 7 && mode7 == 1)
    ddst_say("card writes while the card was asking (auto-init ring, from 1Ch to its last block end): %u (expected %s%s)%s",
             sbst_live_writes, apogee == 2 ? "6: D0h, D3h, D0h, D3h and the reset's two writes" : apogee == 3 ? "7: the stop's 6, then DAh" :
             (scl == 2 || scl == 3) ? "0: every 14h was sent with the card idle" : scl == 4 ? "2: the bridge's reset, 01 and 00" :
             scl == 5 ? "2: ST3's reset, 01 and 00" : stereo == 2 ? "2: the DSP reset's 01 and 00 (high-speed exit)" : sb16_w16 ? "1: D9h, the 16-bit auto-init exit" : "1: DAh, the auto-init exit", sbst_live ? "; the stop ended early, so the count stops here" : "",
             sbst_pollwrite ? "; pollwrite=1: every mixer poll wrote the index" : "");
  if (oplro)
    ddst_say("oplreadonly: %u status reads of %04X in %u bursts%s; %u bursts started late; longest read %.3f ms",
             sbst_opl_r, (unsigned)b, sbst_opl_bursts, stage == 11 ? " (no DMA)" : " while the card was asking", sbst_opl_late, sbst_opl_maxms);
  else if (opl && stage != 11)
    ddst_say("opl: %u OPL register writes (address + data) in %u bursts, %u while the card was asking; %u bursts started late; longest OPL write%s %.3f ms",
             sbst_opl_w, sbst_opl_bursts, sbst_opl_w_live, sbst_opl_late, oplread ? " + status read" : "", sbst_opl_maxms);
  sbst_live = 0;
  if (started) sbst_emergency(h, b, ch, 1);
  if (sbst_opl_note == 2 && stage == 7 && !sbst_dead) {
    double tw = sbst_ms() + 2000.0;
    ddst_say("oplnote=2: the ring has stopped; the high note goes on alone for 2 s");
    while (sbst_ms() < tw) Sleep(10);
    if (sbst_opl(h, b, 0xB0, 0x1A, sbst_opl_read, NULL) && rc == 0) rc = 1;
    else ddst_say("oplnote=2: key off (silence)");
  }
  {
    int hb = stage >= 2 ? sbst_health(h) : 0;
    if (hb && rc == 0) rc = 1;
    if (!hb && !sbst_dead && !sbst_strand_risk) sbst_marker_clear();
    else ddst_say("card-state marker left set: the next sb-step-test refuses until the card has been without power (then cardoff=1)");
  }
  if (rc == 4)
    ddst_say("end: stage %u: NO SB DSP at %04X, nothing more was sent (card not in SB mode?), no freeze", stage, b);
  else
    ddst_say("end: stage %u %s", stage, rc ? "STOPPED on an error (see above)" : "done, no freeze");
  CloseHandle(ddst_log);
  ddst_log = INVALID_HANDLE_VALUE;
  free(wr);
  return rc;
}

/*
 * dma16-test (2026-12-29): DMA channel 5, the first 16-bit channel ever armed
 * behind this IT8888.  A Sound Blaster 16 whose mixer 81h takes a 16-bit
 * channel (CT2230) plays, then records, 16-bit samples through DRQ5/DACK5#
 * (slot pins D11/D10).
 *
 * The datasheet does not say if +0..+5 of channels 5-7 count bytes, or words
 * as an AT's second 8237 does.  The driver writes a byte address and a byte
 * count.  So the buffer holds one tone where a plain byte address points and
 * another where the same registers, shifted as on an AT (A16-A1, page bit 0
 * unused), point.  Both lie inside the buffer.  The card's own length is the
 * shorter one either way, and the registers read back after the finish show
 * the step per word.
 *
 * play only reads host memory.  record writes it, so it needs heard= from
 * play and both places inside the buffer.
 */
#define D16_CH    5u
#define D16_BASE  0x83D0u
#define D16_WORDS 4096u
#define D16_BYTES (D16_WORDS * 2u)
#define D16_RATE  11025u

/* The two places for buffer offset *at: 0 = found. */
static int d16_place(uint32_t phys, uint32_t size, uint32_t *at, uint32_t *shifted) {
  uint32_t a;
  for (a = 0; a + D16_BYTES <= size; a += 0x1000u) {
    uint32_t x = phys + a, low = x & 0xFFFFu, s;
    if (low + D16_BYTES > 0x10000u) continue;
    if (((x >> 16) & 1u) != (low >> 15)) continue;                     /* page bit 0 used or not: the same place */
    if ((low & 0x7FFFu) + D16_BYTES > 0x8000u) continue;               /* ... for the whole block */
    s = (x & 0xFFFE0000u) + 2u * low;
    if (s < phys || s - phys + 2u * D16_BYTES > size) continue;        /* the whole register range, not only the card's length */
    s -= phys;
    if (s < a + D16_BYTES && a < s + 2u * D16_BYTES) continue;
    *at = a; *shifted = s;
    return 0;
  }
  return 1;
}

static int d16_r8(HANDLE h, unsigned off, uint8_t *v) {
  IT8888_DDMA_REG8 op;
  DWORD r;
  double t0, dt;
  if (sbst_dead) return 1;
  memset(&op, 0, sizeof(op));
  op.Channel = D16_CH; op.Offset = (uint8_t)off;
  t0 = sbst_ms();
  if (!ioctl(h, IOCTL_IT8888_DDMA_R8, &op, sizeof(op), &op, sizeof(op), &r)) { ddst_say("DDMA %04X: read refused", D16_BASE + off); return 1; }
  dt = sbst_ms() - t0;
  *v = op.Value;
  if (sbst_slow(h, dt, "a DDMA register read")) {
    ddst_say("DDMA %04X: SLOW read, %.1f ms: stopping", D16_BASE + off, dt);
    sbst_dead = 1; sbst_nowin = 1;
    return 1;
  }
  return 0;
}
/* address and count registers; only with the channel masked and finished */
static int d16_regs(HANDLE h, const char *when, uint32_t *addr, uint32_t *cnt) {
  uint8_t v[6];
  unsigned i;
  for (i = 0; i < 6; ++i) if (d16_r8(h, i, &v[i])) return 1;
  *addr = v[0] | ((uint32_t)v[1] << 8) | ((uint32_t)v[2] << 16) | ((uint32_t)v[3] << 24);
  *cnt = v[4] | ((uint32_t)v[5] << 8);
  ddst_say("registers %s: address %08X, count %04X", when, (unsigned)*addr, (unsigned)*cnt);
  return 0;
}
/* a card write followed by a card read */
static int d16_mix(HANDLE h, uint16_t b, uint8_t idx, int set, uint8_t *v) {
  uint8_t x;
  if (sbst_out(h, (uint16_t)(b + 4), idx) || sbst_in(h, (uint16_t)(b + 4), &x)) return 1;
  if (set >= 0 && (sbst_out(h, (uint16_t)(b + 5), (uint8_t)set))) return 1;
  return sbst_in(h, (uint16_t)(b + 5), v);
}
static int d16_channels(HANDLE h, uint32_t mask, uint32_t *old) {
  IT8888_CHANNELS c;
  DWORD r;
  memset(&c, 0, sizeof(c));
  c.Mask = mask;
  if (!ioctl(h, IOCTL_IT8888_SET_CHANNELS, &c, sizeof(c), &c, sizeof(c), &r)) return 1;
  if (old) *old = c.OldMask;
  return 0;
}
static int d16_fill(HANDLE h, IT8888_DMA_WRITE *wr, uint32_t at, uint32_t n, unsigned hz, int pattern) {
  DWORD r;
  uint32_t i, done;
  for (done = 0; done < n; done += wr->Count) {
    wr->Offset = at + done;
    wr->Count = n - done > 4096u ? 4096u : n - done;
    for (i = 0; i < wr->Count; i += 2) {
      uint32_t s = (done + i) / 2u;
      uint16_t v = pattern ? 0x5A5Au : !hz ? 0u : ((s * 2u * hz / D16_RATE) & 1u) ? 0xE000u : 0x2000u;
      wr->Data[i] = (uint8_t)v; wr->Data[i + 1] = (uint8_t)(v >> 8);
    }
    if (!ioctl(h, IOCTL_IT8888_DMA_WRITE, wr, sizeof(*wr), NULL, 0, &r)) { ddst_say("DMA_WRITE failed"); return 1; }
  }
  return 0;
}
/* record: which words of the buffer are no longer the pattern */
static int d16_changed(HANDLE h, uint32_t size, uint32_t at, uint32_t sh, uint32_t n[3], uint32_t *first, uint32_t *last) {
  IT8888_DMA_DUMP d;
  DWORD r;
  uint32_t o, i;
  n[0] = n[1] = n[2] = 0; *first = 0xFFFFFFFFu; *last = 0;
  for (o = 0; o < size; o += d.Count) {
    memset(&d, 0, sizeof(d));
    d.Offset = o; d.Count = size - o > IT8888_DMA_DUMP_MAX ? IT8888_DMA_DUMP_MAX : size - o;
    if (!ioctl(h, IOCTL_IT8888_DMA_DUMP, &d, sizeof(d), &d, sizeof(d), &r) || !d.Count) { ddst_say("DMA_DUMP failed"); return 1; }
    for (i = 0; i + 1 < d.Count; i += 2) {
      uint32_t p = o + i;
      if (d.Data[i] == 0x5A && d.Data[i + 1] == 0x5A) continue;
      n[p >= at && p < at + D16_BYTES ? 0 : p >= sh && p < sh + D16_BYTES ? 1 : 2]++;
      if (p < *first) *first = p;
      if (p > *last) *last = p;
    }
  }
  return 0;
}

static int cmd_dma16_test(HANDLE h, int ac, char **av) {
  static const char use[] =
    "dma16-test check | play | record heard=low|high   [cardoff=1]\n"
    "  16-bit DMA on channel 5 with a Sound Blaster 16 (CT2230) at 220h, after `setup`.\n"
    "  check:  finds the card, gives it channel 5, reads the idle request line and the DMA registers; no transfer\n"
    "  play:   check, then four short beeps, 16-bit; note if they are low (440 Hz) or high (880 Hz)\n"
    "  record: check, then 0.4 s of 16-bit recording into the buffer; heard= is what play sounded like\n"
    "  The card's settings and the driver's channel list are put back at the end.\n"
    "  DRQ5 (D11) and DACK5# (D10) must reach the card: an open DRQ5 can freeze the PC.\n";
  const uint16_t b = 0x8220;
  int mode = 0, heard = 0, cardoff = 0, force = 0, rc = 1, i, live = 0, chan_set = 0, mix_set = 0, sent = 0, bad = 0, plain = 0, words = 0, odd = 0, blocks;
  uint32_t old_mask = 0, at = 0, sh = 0, phys = 0, addr = 0, cnt = 0, size = 0;
  uint8_t r81 = 0, v = 0, maj = 0, min = 0;
  char logpath[MAX_PATH], m[600];
  const char *res = "NOT RUN";
  IT8888_DMA_WRITE *wr = NULL;
  IT8888_DMA_INFO di;
  IT8888_STATE st;
  SYSTEMTIME now;
  DWORD r;

  if (ac < 3) { fputs(use, stderr); return 2; }
  if (!strcmp(av[2], "check")) mode = 1; else if (!strcmp(av[2], "play")) mode = 2; else if (!strcmp(av[2], "record")) mode = 3;
  for (i = 3; i < ac; ++i) {
    if (!strcmp(av[i], "heard=low")) heard = 1;
    else if (!strcmp(av[i], "heard=high")) heard = 2;
    else if (!strcmp(av[i], "cardoff=1")) cardoff = 1;
    else if (!strcmp(av[i], "force=1")) force = 1;      /* the preflight's, as in sb-step-test: the simulated card needs it */
    else mode = 0;
  }
  if (!mode || (mode == 3) != (heard != 0)) { fputs(use, stderr); return 2; }

  GetLocalTime(&now);
  snprintf(logpath, sizeof(logpath), "dma16-%s-%04u%02u%02u-%02u%02u%02u.log", av[2], now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond);
  ddst_log = CreateFileA(logpath, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH, NULL);
  if (ddst_log == INVALID_HANDLE_VALUE) { fprintf(stderr, "cannot create %s\n", logpath); return 1; }
  ddst_flush = 1;
  sbst_dead = sbst_nowin = sbst_strand_risk = 0;
  sbst_mixidx = -1; sbst_live = 0; sbst_pollwrite = 0; sbst_lastw = 0; sbst_last_irq_t = 0.0;
  sbst_raw = 1;                                 /* a read after every DSP write */
  QueryPerformanceFrequency(&ddst_qpf);
  QueryPerformanceCounter(&ddst_t0);
  ddst_say("dma16-test %s: 16-bit DMA, channel %u; log %s", av[2], D16_CH, logpath);
  sbst_stop_req = 0;
  if (!sbst_done_ev) sbst_done_ev = CreateEventA(NULL, TRUE, FALSE, NULL); else ResetEvent(sbst_done_ev);
  SetConsoleCtrlHandler(sbst_ctrl, TRUE);

  if (sbst_marker_read(m, sizeof(m))) {
    if (!cardoff) {
      ddst_say("refusing: an earlier Sound Blaster run did not end cleanly (%s). Power the PC off at the wall, run `setup`, then this with cardoff=1", m);
      goto end;
    }
    sbst_marker_clear();
  }
  sbst_marker_set(D16_CH, logpath);
  if (sbst_preflight(h, 1, 1, (unsigned)force, 65536)) { if (!sbst_dead) sbst_marker_clear(); goto end; }
  {
    IT8888_INFO inf;
    memset(&inf, 0, sizeof(inf));
    if (!ioctl(h, IOCTL_IT8888_GET_INFO, NULL, 0, &inf, sizeof(inf), &r) || inf.DdmaBase[D16_CH] != D16_BASE) {
      ddst_say("channel %u has its DMA registers at %04X, not at %04X: stopping", D16_CH, inf.DdmaBase[D16_CH], D16_BASE);
      sbst_marker_clear(); goto end;
    }
  }
  memset(&di, 0, sizeof(di));
  if (!ioctl(h, IOCTL_IT8888_DMA_INFO, NULL, 0, &di, sizeof(di), &r)) { sbst_marker_clear(); goto end; }
  phys = (uint32_t)di.LogicalAddress; size = di.Size;
  if (d16_place(phys, size, &at, &sh)) {
    ddst_say("the DMA buffer at %08X has no room for both address readings: run `dma-alloc-low 65536` or restart the PC", (unsigned)phys);
    sbst_marker_clear(); goto end;
  }
  ddst_say("buffer %08X, %u bytes: LOW tone at +%05X (address used as written), HIGH tone at +%05X (address shifted, as on an AT)",
           (unsigned)phys, (unsigned)size, (unsigned)at, (unsigned)sh);
  wr = (IT8888_DMA_WRITE *)calloc(1, sizeof(*wr));
  if (!wr || drv_state(h, &st)) { sbst_marker_clear(); goto end; }

  sent = 1; res = "STOPPED ON AN ERROR";
  i = sbst_dsp_reset(h, b);
  if (i) { res = "NO SOUND BLASTER"; goto stop; }
  if (sbst_dsp_write(h, b, 0xE1, "version") || sbst_dsp_read(h, b, &maj, "version major") || sbst_dsp_read(h, b, &min, "version minor")) goto stop;
  ddst_say("DSP version %u.%02u", maj, min);
  if (maj != 4) { ddst_say("not a Sound Blaster 16 (DSP 4.xx): stopping"); res = "NO SOUND BLASTER 16"; goto stop; }
  if (d16_mix(h, b, 0x81, -1, &r81)) goto stop;
  ddst_say("mixer 81h (the card's DMA channels) = %02X", r81);
  mix_set = 1;
  if (d16_mix(h, b, 0x81, (r81 & 0x0F) | 0x20, &v)) goto stop;
  ddst_say("mixer 81h = %02X written, %02X read back", (r81 & 0x0F) | 0x20, v);
  if ((v & 0xE0) != 0x20) {
    ddst_say("this card does not take a 16-bit channel in mixer 81h (Plug and Play cards and the CT4170 do not): use the CT2230");
    res = "CARD HAS NO CHANNEL 5"; goto stop;
  }

  /* the card now drives DRQ5 low: the 8237's request bits must be 0 */
  for (i = 0; i < 16; ++i) {
    if (d16_r8(h, 8, &v)) goto stop;
    if (v == 0xFF) { ddst_say("DMA status FF: the channel's registers do not answer: stopping"); res = "NO DMA REGISTERS"; goto stop; }
    if (v & 0xF0) ++bad;
    Sleep(2);
  }
  ddst_say("DMA status, card idle: last %02X, a request seen in %d of 16 reads", v, bad);
  if (bad) {
    ddst_say("DRQ5 is not quiet though the card is idle: pin D11 may be open between the card and the ISA8888. Channel %u stays closed", D16_CH);
    res = "DRQ5 NOT QUIET"; goto stop;
  }

  /* the registers: written with the channel masked, then a master clear */
  {
    IT8888_DDMA_REQUEST q;
    IT8888_DDMA_STATUS s;
    memset(&q, 0, sizeof(q));
    q.Channel = D16_CH; q.Direction = IT8888_DIR_RAM_TO_ISA; q.BufferOffset = at; q.Count = D16_BYTES;
    q.Flags = IT8888_DDMA_FLAG_MASTER_CLEAR | IT8888_DDMA_FLAG_NO_CFG_INIT;
    if (sbst_arm_gate(h, "registers")) goto stop;
    if (!ioctl(h, IOCTL_IT8888_DDMA_ARM, &q, sizeof(q), &s, sizeof(s), &r)) { ddst_say("DDMA_ARM refused"); goto stop; }
    if (!ioctl(h, IOCTL_IT8888_DDMA_CLEAR, NULL, 0, NULL, 0, &r)) { ddst_say("DDMA_CLEAR refused"); goto stop; }
    if (d16_regs(h, "after writing them, no transfer", &addr, &cnt)) goto stop;
    if ((addr & 0xFFFFFFu) != phys + at || cnt != D16_BYTES - 1u) {
      ddst_say("they should read %08X and %04X: stopping before any transfer", (unsigned)(phys + at), D16_BYTES - 1u);
      res = "DMA REGISTERS WRONG"; goto stop;
    }
  }
  if (mode == 1) { rc = 0; res = "PASS"; goto stop; }

  /* the buffer: all of it known */
  if (d16_fill(h, wr, 0, size & ~1u, 0, mode == 3)) goto stop;
  if (mode == 2 && (d16_fill(h, wr, at, D16_BYTES, 440, 0) || d16_fill(h, wr, sh, 2u * D16_BYTES, 880, 0))) goto stop;
  if (d16_channels(h, st.ChannelAllowMask | (1u << D16_CH), &old_mask)) { ddst_say("the driver did not open channel %u", D16_CH); goto stop; }
  chan_set = 1;
  if (sbst_dsp_write(h, b, mode == 2 ? 0xD1 : 0xD3, mode == 2 ? "speaker on" : "speaker off") ||
      sbst_dsp_write(h, b, mode == 2 ? 0x41 : 0x42, "sample rate") ||
      sbst_dsp_write(h, b, (uint8_t)(D16_RATE >> 8), "rate high") || sbst_dsp_write(h, b, (uint8_t)(D16_RATE & 0xFF), "rate low")) goto stop;

  blocks = mode == 2 ? 4 : 1;
  for (i = 1; i <= blocks && !sbst_stop_req; ++i) {
    IT8888_DDMA_REQUEST q;
    IT8888_DDMA_STATUS s;
    double t0, ms = D16_WORDS * 1000.0 / D16_RATE, took = 0.0;
    uint32_t da, dc;
    char tag[16];
    int done = 0;
    snprintf(tag, sizeof(tag), "#%d", i);
    memset(&q, 0, sizeof(q));
    q.Channel = D16_CH; q.Direction = mode == 2 ? IT8888_DIR_RAM_TO_ISA : IT8888_DIR_ISA_TO_RAM; q.BufferOffset = at; q.Count = D16_BYTES;
    q.Flags = IT8888_DDMA_FLAG_MASTER_CLEAR | IT8888_DDMA_FLAG_NO_CFG_INIT;
    if (sbst_arm_gate(h, tag)) goto stop;
    ddst_say("%s DDMA_ARM channel %u, then DDMA_START (the channel goes live)", tag, D16_CH);
    if (!ioctl(h, IOCTL_IT8888_DDMA_ARM, &q, sizeof(q), &s, sizeof(s), &r)) { ddst_say("%s DDMA_ARM refused", tag); goto stop; }
    live = 2;                                   /* the card is idle until its command is complete */
    if (!ioctl(h, IOCTL_IT8888_DDMA_START, NULL, 0, &s, sizeof(s), &r)) { ddst_say("%s DDMA_START refused", tag); goto stop; }
    if (sbst_mix_prime(h, b) || sbst_in(h, b, &v) ||
        sbst_dsp_write(h, b, mode == 2 ? 0xB0 : 0xB8, mode == 2 ? "16-bit single-cycle output" : "16-bit single-cycle input") ||
        sbst_dsp_write(h, b, 0x10, "signed mono") || sbst_dsp_write(h, b, (uint8_t)((D16_WORDS - 1u) & 0xFF), "length-1 low")) goto stop;
    live = 1;
    if (sbst_dsp_write(h, b, (uint8_t)((D16_WORDS - 1u) >> 8), "length-1 high: the card starts asking")) goto stop;
    t0 = sbst_ms();
    ddst_flush = 0;
    while (sbst_ms() < t0 + 2.0 * ms + 200.0) {
      Sleep(5);
      if (sbst_mix82(h, b, &v)) { ddst_flush = 1; goto stop; }
      if (v != 0xFF && (v & 2)) { done = 1; took = sbst_ms() - t0; break; }
    }
    ddst_flush = 1;
    if (!done) {
      ddst_say("%s the card did not finish %u words in %.0f ms (mixer 82h = %02X): stopping it", tag, D16_WORDS, 2.0 * ms + 200.0, v);
      sbst_emergency(h, b, D16_CH, 1);
      live = 0;
      if (!sbst_dead && !sbst_strand_risk && !d16_regs(h, "after the stop", &addr, &cnt))
        ddst_say("%s", (addr & 0xFFFFu) == ((phys + at) & 0xFFFFu) ? "the address never moved: no request or acknowledge got through. Check pins D11 (DRQ5) and D10 (DACK5#)"
                       : "the address moved: requests arrive, but the card did not count the words. Check pin D10 (DACK5#)");
      res = "NO TRANSFER"; goto stop;
    }
    ddst_say("%s the card finished its %u words after %.0f ms (%.0f expected)", tag, D16_WORDS, took, ms);
    if (sbst_finish(h, tag)) { live = 0; sbst_strand_risk = 1; goto stop; }
    live = 0;
    if (sbst_in(h, (uint16_t)(b + 0x0F), &v)) goto stop;   /* the 16-bit interrupt acknowledge */
    if (took < 0.8 * ms) { ddst_say("%s too early", tag); ++odd; }
    if (d16_regs(h, "after the transfer", &addr, &cnt)) goto stop;
    da = (addr - (phys + at)) & 0xFFFFu; dc = (D16_BYTES - 1u - cnt) & 0xFFFFu;
    ddst_say("%s for %u words the address went up by %u and the count down by %u", tag, D16_WORDS, (unsigned)da, (unsigned)dc);
    if (da == D16_WORDS && dc == D16_WORDS) ++words;
    else if (da == D16_BYTES && dc == D16_BYTES) ++plain;
    else ++odd;
    Sleep(200);
  }
  if (sbst_stop_req) { res = "STOPPED"; goto stop; }
  ddst_say("registers count: %s", words == blocks ? "WORDS, as on an AT" : plain == blocks ? "BYTES" : "NOT CLEAR");
  if (mode == 2) {
    res = odd ? "TRANSFERRED, REGISTERS NOT CLEAR" : "TRANSFERRED";
    rc = odd ? 1 : 0;
    ddst_say("What did you hear? Four LOW beeps (440 Hz, the A above middle C): next `dma16-test record heard=low`. Four HIGH beeps (880 Hz): `heard=high`. Noise or nothing: stop here");
  } else {
    uint32_t n[3], first, last;
    if (d16_changed(h, size, at, sh, n, &first, &last)) goto stop;
    ddst_say("recorded words: %u of %u at the LOW place, %u of %u at the HIGH place, %u anywhere else; first +%05X, last +%05X",
             (unsigned)n[0], D16_WORDS, (unsigned)n[1], D16_WORDS, (unsigned)n[2], first == 0xFFFFFFFFu ? 0u : (unsigned)first, (unsigned)last);
    /* a sample can equal the pattern by chance: a few may be missing */
    if (!n[2] && !odd && n[heard - 1] + 16u >= D16_WORDS && !n[2 - heard]) { res = "PASS"; rc = 0; }
    else res = "FAIL";
  }

stop:
  if (live) sbst_emergency(h, b, D16_CH, live == 2 ? 2 : 1);
  if (mix_set && !sbst_dead && !sbst_strand_risk) {
    if (!d16_mix(h, b, 0x81, r81, &v)) ddst_say("mixer 81h put back: %02X", v);
  }
  if (chan_set && d16_channels(h, st.ChannelAllowMask, NULL)) ddst_say("the driver's channel list was not put back: run `setup` again");
  if (sent) {
    if (sbst_health(h)) rc = 1;
    if (!sbst_dead && !sbst_strand_risk) sbst_marker_clear();
    else { rc = 1; ddst_say("power the PC off at the wall before the next Sound Blaster command (then cardoff=1)"); }
  }
end:
  ddst_say("DMA16 %s: %s", mode == 1 ? "CHECK" : mode == 2 ? "PLAY" : "RECORD", res);
  sbst_raw = 0;
  if (sbst_done_ev) SetEvent(sbst_done_ev);
  CloseHandle(ddst_log);
  ddst_log = INVALID_HANDLE_VALUE;
  free(wr);
  return rc;
}

/*
 * ddma-precheck [label] [rp=B:D.F] (added 2026-12-12): READ-ONLY snapshot of
 * the PCIe root port, the IT8893E PCIe-PCI bridge and the IT8888G before any
 * DDMA attempt.
 *
 * Only PCI configuration reads:
 *   - IOCTL_IT8888_PCI_DUMPCFG: HalGetBusDataByOffset, 256 bytes, HAL locked
 *     (the same call as `pci-dumpcfg`, used on 0:28.3 and on the IT8888 by
 *     the old restore scripts, removed 2026-12-20);
 *   - IOCTL_IT8888_PCI_CFGRW with Write=0: CF8/CFC dword reads (the same call
 *     as `pci-cfgread`, used by ddma_diag.ps1), only for the bus-0 VGA scan.
 * No I/O port access, no config writes, no DMA, no init, no GET_INFO.
 *
 * Read side effects (datasheets): none.  Status bits on all three are
 * write-1-to-clear, a read does not clear them (IT8893E V0.7 p.21 abbreviations,
 * IT8888G V0.9 p.25 "Reads to this register behave normally").  IT8893E 60h
 * (port 80 debug) is write-only and reads 0.  Nothing on the secondary buses is
 * probed except device 0: reading an empty PCI slot master-aborts and would set
 * the IT8893's received-master-abort bit we want to inspect.
 *
 * Prints and appends to ddma-precheck[-label]-YYYYMMDD-HHMMSS.log in the
 * current folder.
 */
#define PC_SAY ddst_say
static int pc_flags;            /* count of FLAG lines */
#define PC_FLAG(...) do { ++pc_flags; ddst_say("FLAG: " __VA_ARGS__); } while (0)

static int pc_rd32(HANDLE h, uint8_t b, uint8_t d, uint8_t f, uint8_t off, uint32_t *v) {
  IT8888_PCI_CFG_RW rw;
  DWORD r = 0;
  memset(&rw, 0, sizeof(rw));
  rw.Bus = b; rw.Device = d; rw.Function = f; rw.Offset = off; rw.Width = 4; rw.Write = 0;
  if (!DeviceIoControl(h, IOCTL_IT8888_PCI_CFGRW, &rw, sizeof(rw), &rw, sizeof(rw), &r, NULL))
    return 0;
  *v = rw.Value;
  return 1;
}

static int pc_dump(HANDLE h, uint8_t b, uint8_t d, uint8_t f, uint8_t *out) {
  IT8888_PCI_CFG_DUMP x;
  DWORD r = 0;
  memset(&x, 0, sizeof(x));
  x.Bus = b; x.Device = d; x.Function = f;
  if (!DeviceIoControl(h, IOCTL_IT8888_PCI_DUMPCFG, &x, sizeof(x), &x, sizeof(x), &r, NULL)) {
    uint32_t v = 0;
    DWORD e = GetLastError();
    int ok = pc_rd32(h, b, d, f, 0x00, &v);
    ddst_say("%u:%u.%u: HAL config read failed (error %lu); CF8 read of 00h: %s %08X", b, d, f, e, ok ? "ok" : "failed", v);
    return 0;
  }
  if (x.BytesRead < 64 || rd16u(x.Data, 0) == 0xFFFF) {
    uint32_t v = 0;
    int ok = pc_rd32(h, b, d, f, 0x00, &v);
    ddst_say("%u:%u.%u: HAL config read gave %u bytes, vendor/device %08X; CF8 read of 00h: %s %08X", b, d, f,
             (unsigned)x.BytesRead, rd32u(x.Data, 0), ok ? "ok" : "failed", v);
    return 0;
  }
  memcpy(out, x.Data, 256);
  return 1;
}

static void pc_hex(const char *who, const uint8_t *p, unsigned from, unsigned to) {
  unsigned off;
  for (off = from; off < to; off += 16)
    PC_SAY("%s %02X: %08X %08X %08X %08X", who, off, rd32u(p, off), rd32u(p, off + 4),
           rd32u(p, off + 8), rd32u(p, off + 12));
}

/* command + status of any header; returns command */
static uint16_t pc_cmdsts(const char *who, const uint8_t *p) {
  uint16_t c = rd16u(p, 4), s = rd16u(p, 6);
  PC_SAY("%s command %04X: I/O=%u memory=%u bus-master=%u parity-resp=%u SERR=%u INTx-off=%u",
         who, c, c & 1, (c >> 1) & 1, (c >> 2) & 1, (c >> 6) & 1, (c >> 8) & 1, (c >> 10) & 1);
  PC_SAY("%s status  %04X: parity-err=%u signaled-SERR=%u recv-master-abort=%u recv-target-abort=%u "
         "signaled-target-abort=%u master-data-parity=%u cap-list=%u",
         who, s, (s >> 15) & 1, (s >> 14) & 1, (s >> 13) & 1, (s >> 12) & 1, (s >> 11) & 1, (s >> 8) & 1, (s >> 4) & 1);
  if (s & 0xF900) PC_FLAG("%s status has error bits set (%04X)", who, s & 0xF900);
  return c;
}

typedef struct { uint32_t iob, iol, mb, ml, pb, pl; int io_on, mem_on, pf_on; uint16_t bc; } pc_win;

/* type-1 header decode; fills windows */
static void pc_type1(const char *who, const uint8_t *p, pc_win *w) {
  uint8_t iob = p[0x1C], iol = p[0x1D];
  uint16_t ss = rd16u(p, 0x1E), bc = rd16u(p, 0x3E);
  uint16_t mbr = rd16u(p, 0x20), mlr = rd16u(p, 0x22), pbr = rd16u(p, 0x24), plr = rd16u(p, 0x26);
  memset(w, 0, sizeof(*w));
  w->io_on = isa8888_path_io_window(rd32u(p, 0x1C), rd32u(p, 0x30), &w->iob, &w->iol);
  w->mb = (uint32_t)(mbr & 0xFFF0) << 16;
  w->ml = ((uint32_t)(mlr & 0xFFF0) << 16) | 0xFFFFF;
  w->mem_on = w->mb <= w->ml;
  w->pb = (uint32_t)(pbr & 0xFFF0) << 16;
  w->pl = ((uint32_t)(plr & 0xFFF0) << 16) | 0xFFFFF;
  w->pf_on = w->pb <= w->pl && rd32u(p, 0x28) == 0 && rd32u(p, 0x2C) == 0;
  if ((pbr & 0xF) == 1 && (rd32u(p, 0x28) | rd32u(p, 0x2C)))
    w->pf_on = 0;     /* above 4 GB: cannot contain 0x00FF0000 */
  w->bc = bc;
  PC_SAY("%s buses primary=%u secondary=%u subordinate=%u secondary-latency=%u",
         who, p[0x18], p[0x19], p[0x1A], p[0x1B]);
  PC_SAY("%s I/O window %s %08X-%08X (raw 1C=%02X 1D=%02X 30=%04X 32=%04X)", who,
         w->io_on ? "open" : "closed", w->iob, w->iol, iob, iol, rd16u(p, 0x30), rd16u(p, 0x32));
  PC_SAY("%s memory window %s %08X-%08X; prefetchable %s %08X%08X-%08X%08X", who,
         w->mem_on ? "open" : "closed", w->mb, w->ml,
         (w->pb <= w->pl) ? "open" : "closed", rd32u(p, 0x28), w->pb, rd32u(p, 0x2C), w->pl);
  PC_SAY("%s secondary status %04X: parity-err=%u recv-SERR=%u recv-master-abort=%u recv-target-abort=%u "
         "signaled-target-abort=%u master-data-parity=%u",
         who, ss, (ss >> 15) & 1, (ss >> 14) & 1, (ss >> 13) & 1, (ss >> 12) & 1, (ss >> 11) & 1, (ss >> 8) & 1);
  if (ss & 0xF900) PC_FLAG("%s secondary status has error bits set (%04X)", who, ss & 0xF900);
  PC_SAY("%s bridge control %04X: parity-resp=%u SERR-fwd=%u ISA-enable=%u VGA-enable=%u VGA-16bit=%u "
         "master-abort-mode=%u secondary-reset=%u primary-discard=%u secondary-discard=%s discard-status=%u discard-SERR=%u",
         who, bc, bc & 1, (bc >> 1) & 1, (bc >> 2) & 1, (bc >> 3) & 1, (bc >> 4) & 1, (bc >> 5) & 1, (bc >> 6) & 1,
         (bc >> 8) & 1, ((bc >> 9) & 1) ? "2^10 clocks" : "2^15 clocks", (bc >> 10) & 1, (bc >> 11) & 1);
  if (bc & 0x40) PC_FLAG("%s secondary bus reset is asserted", who);
  if (bc & 0x400) PC_FLAG("%s discard timer expired (a delayed transaction was discarded)", who);
}

static const char *pc_cto(unsigned v) {
  switch (v & 0xF) {
  case 0x0: return "default 50us-50ms";
  case 0x1: return "50us-100us"; case 0x2: return "1ms-10ms";
  case 0x5: return "16ms-55ms"; case 0x6: return "65ms-210ms";
  case 0x9: return "260ms-900ms"; case 0xA: return "1s-3.5s";
  case 0xD: return "4s-13s"; case 0xE: return "17s-64s";
  default: return "reserved";
  }
}

/* walk the capability list in 40h-FFh; decode the PCIe capability */
static void pc_caps(const char *who, const uint8_t *p) {
  uint8_t ptr, seen = 0;
  char list[160];
  size_t n = 0;
  list[0] = 0;
  if (!(rd16u(p, 6) & 0x10)) { PC_SAY("%s capability list: none", who); return; }
  for (ptr = p[0x34] & 0xFC; ptr >= 0x40 && seen < 48; ptr = p[ptr + 1] & 0xFC, ++seen) {
    uint8_t id = p[ptr];
    n += (size_t)snprintf(list + n, sizeof(list) - n, " %02X@%02X", id, ptr);
    if (n >= sizeof(list)) break;
    if (id == 0x10 && ptr <= 0xD4) {
      uint16_t cap = rd16u(p, ptr + 2), dctl = rd16u(p, ptr + 8), dsts = rd16u(p, ptr + 0xA);
      uint16_t lctl = rd16u(p, ptr + 0x10), lsts = rd16u(p, ptr + 0x12);
      uint32_t dcap = rd32u(p, ptr + 4), lcap = rd32u(p, ptr + 0xC);
      unsigned type = (cap >> 4) & 0xF, ver = cap & 0xF;
      PC_SAY("%s PCIe cap @%02X: version %u, port type %u (%s)", who, ptr, ver, type,
             type == 4 ? "root port" : type == 7 ? "PCIe-to-PCI bridge" : type == 0 ? "endpoint" : "other");
      PC_SAY("%s PCIe device cap %08X; control %04X: corr=%u nonfatal=%u fatal=%u UR=%u report-enables, "
             "max-payload=%u max-read=%u", who, dcap, dctl, dctl & 1, (dctl >> 1) & 1, (dctl >> 2) & 1,
             (dctl >> 3) & 1, 128u << ((dctl >> 5) & 7), 128u << ((dctl >> 12) & 7));
      PC_SAY("%s PCIe device status %04X: corr-err=%u nonfatal-err=%u fatal-err=%u unsupported-req=%u transaction-pending=%u",
             who, dsts, dsts & 1, (dsts >> 1) & 1, (dsts >> 2) & 1, (dsts >> 3) & 1, (dsts >> 5) & 1);
      if (dsts & 0x0E) PC_FLAG("%s PCIe device status shows non-fatal/fatal/UR errors (%04X)", who, dsts & 0xF);
      if (dsts & 0x20) PC_FLAG("%s has a non-posted request still pending (transaction pending)", who);
      PC_SAY("%s PCIe link cap %08X (max x%u gen%u, ASPM support %u); control %04X: ASPM=%u common-clock=%u; "
             "status %04X: x%u gen%u training=%u DLL-active=%u",
             who, lcap, (lcap >> 4) & 0x3F, lcap & 0xF, (lcap >> 10) & 3, lctl, lctl & 3, (lctl >> 6) & 1,
             lsts, (lsts >> 4) & 0x3F, lsts & 0xF, (lsts >> 11) & 1, (lsts >> 13) & 1);
      if (type == 4) {
        uint16_t rctl = rd16u(p, ptr + 0x1C);
        uint32_t rsts = rd32u(p, ptr + 0x20);
        PC_SAY("%s root control %04X: SERR-on-corr=%u SERR-on-nonfatal=%u SERR-on-fatal=%u PME-int=%u; root status %08X",
               who, rctl, rctl & 1, (rctl >> 1) & 1, (rctl >> 2) & 1, (rctl >> 3) & 1, rsts);
      }
      if (ver >= 2) {
        uint32_t dcap2 = rd32u(p, ptr + 0x24);
        uint16_t dctl2 = rd16u(p, ptr + 0x28);
        PC_SAY("%s device cap 2 %08X: completion-timeout ranges A(50us-10ms)=%u B(10-250ms)=%u C(250ms-4s)=%u "
               "D(4-64s)=%u, disable supported=%u", who, dcap2, dcap2 & 1, (dcap2 >> 1) & 1, (dcap2 >> 2) & 1,
               (dcap2 >> 3) & 1, (dcap2 >> 4) & 1);
        PC_SAY("%s device control 2 %04X: completion timeout value %X (%s), timeout DISABLED=%u",
               who, dctl2, dctl2 & 0xF, pc_cto(dctl2), (dctl2 >> 4) & 1);
        if (dctl2 & 0x10) PC_FLAG("%s has completion timeout disabled: a stuck downstream request never times out", who);
      } else {
        PC_SAY("%s PCIe cap version 1: no device cap 2 / control 2 (completion timeout fixed by the device)", who);
      }
    }
  }
  PC_SAY("%s capability list (id@offset):%s", who, list[0] ? list : " empty");
}

static int pc_in(uint32_t a, uint32_t lo, uint32_t hi) { return a >= lo && a <= hi; }

/* ISA Enable blocks downstream I/O whose A[9:8] != 0 (last 768 bytes of each 1 KB) */
static void pc_isa_check(const char *who, const pc_win *w) {
  static const uint16_t ports[] = {0x8240, 0x8340, 0x8390, 0x83B0};
  unsigned i;
  if (!(w->bc & 4)) { PC_SAY("%s ISA Enable is off: no 1 KB alias blocking", who); return; }
  for (i = 0; i < sizeof(ports) / sizeof(ports[0]); ++i)
    if (ports[i] & 0x300)
      PC_FLAG("%s ISA Enable is ON: downstream I/O to %04X (A[9:8]=%u) is blocked when it is decoded by the I/O window",
              who, xl_real(ports[i]), (ports[i] >> 8) & 3);
}

static void pc_upstream_check(const char *who, const pc_win *w, uint16_t cmd) {
  const uint32_t a = 0x00FF0000u;
  int blocked = 0;
  if (w->mem_on && pc_in(a, w->mb, w->ml)) { PC_FLAG("%s memory window contains 00FF0000: DMA reads to the buffer would not go upstream", who); blocked = 1; }
  if (w->pf_on && pc_in(a, w->pb, w->pl)) { PC_FLAG("%s prefetchable window contains 00FF0000: DMA reads to the buffer would not go upstream", who); blocked = 1; }
  if (!(cmd & 4)) { PC_FLAG("%s bus master is OFF: upstream DMA through it is refused", who); blocked = 1; }
  if (!blocked) PC_SAY("%s upstream DMA to 00FF0000: allowed (outside its windows, bus master on)", who);
}

static void pc_it8893(const uint8_t *p) {
  uint32_t tlcr = rd32u(p, 0x50), pcicr = rd32u(p, 0x64), see = rd32u(p, 0x6C);
  uint32_t t1 = rd32u(p, 0xE0), t2 = rd32u(p, 0xE4);
  PC_SAY("IT8893 40-FF raw (datasheet IT8892E/IT8893E V0.7 sec. 6.2.32-6.2.66):");
  pc_hex("IT8893", p, 0x40, 0x100);
  PC_SAY("IT8893 flow-control credits 40h=%08X 44h=%08X 48h=%08X  link-layer 4Ch=%08X  PHY 58h=%08X",
         rd32u(p, 0x40), rd32u(p, 0x44), rd32u(p, 0x48), rd32u(p, 0x4C), rd32u(p, 0x58));
  PC_SAY("IT8893 TLCR 50h=%08X (default 01B9ABF2): completion timeout %u ms, legacy/subtractive mode=%u, "
         "discard timer enable=%u, read prefetch=%u, MRdLk support=%u, completion cache=%u, port-80 forward=%u",
         tlcr, tlcr & 0x3F, (tlcr >> 13) & 1, (tlcr >> 11) & 1, (tlcr >> 19) & 1, (tlcr >> 7) & 1, (tlcr >> 6) & 1,
         (tlcr >> 14) & 1);
  PC_SAY("IT8893 PCICR 64h=%08X (default 00001DAA): hide-device bits=%02X, arbiter timeout=%u, arbiter priority=%02X, "
         "PCI pull-ups=%u", pcicr, (pcicr >> 26) & 0x3F, (pcicr >> 8) & 1, pcicr & 0xFF, (pcicr >> 11) & 1);
  PC_SAY("IT8893 PAD skew 68h=%08X  SEEPROM 6Ch=%08X: EEPROM present=%u valid=%u", rd32u(p, 0x68), see,
         (see >> 21) & 1, (see >> 20) & 1);
  PC_SAY("IT8893 TLCR1 E0h=%08X (default 3FFE0059): split enable=%u, slave latency timer enable=%u; TLCR2 E4h=%08X (default AFFEE25F)",
         t1, (t1 >> 8) & 1, (t1 >> 16) & 1, t2);
  if (tlcr & 0x2000)
    PC_SAY("IT8893 note: legacy mode hides the PCIe capability (70h-83h read 0) and forwards ALL downstream memory "
           "and I/O, whatever its I/O window says (datasheet sec. 6.9 p.59)");
  if (!(tlcr & 0x800)) PC_FLAG("IT8893 discard timer is disabled (TLCR bit 11 = 0)");
  if (pcicr >> 26) PC_FLAG("IT8893 hides PCI devices behind it (PCICR bits 31:26 = %02X)", (pcicr >> 26) & 0x3F);
  if (rd32u(p, 0x70) != 0) PC_SAY("IT8893 PCIe capability visible at 70h (legacy mode off)");
}

static void pc_it8888(const uint8_t *p) {
  static const struct { uint8_t off; uint8_t ch; } dd[] = {
    {0x40, 0}, {0x42, 1}, {0x44, 2}, {0x46, 3}, {0x4A, 5}, {0x4C, 6}, {0x4E, 7}};
  static const uint32_t init[6] = {0x83918381, 0x83B183A1, 0x83D30000, 0x83F383E3, 0x01FFF023, 0x8C003F3F};
  uint8_t c50 = p[0x50], c51 = p[0x51];
  uint32_t c54 = rd32u(p, 0x54);
  unsigned i;
  PC_SAY("IT8888 40-7F raw:");
  pc_hex("IT8888", p, 0x40, 0x80);
  for (i = 0; i < 6; ++i)
    if (xl_cfg((uint16_t)(0x40 + 4 * i), 4, rd32u(p, 0x40 + 4 * i), xl_canon) != init[i])
      PC_FLAG("IT8888 cfg%02X=%08X differs from what init writes (%08X)", 0x40 + 4 * i, rd32u(p, 0x40 + 4 * i), init[i]);
  for (i = 0; i < sizeof(dd) / sizeof(dd[0]); ++i) {
    uint16_t v = rd16u(p, dd[i].off);
    PC_SAY("IT8888 DDMA ch%u (%02Xh)=%04X: base %04X enable=%u extended-addr=%u width=%u-bit", dd[i].ch, dd[i].off, v,
           v & 0xFFF0, v & 1, (v >> 3) & 1, 8u << ((v >> 1) & 3));
  }
  PC_SAY("IT8888 PPD 48h=%02X  Type-F timing 49h=%02X", p[0x48], p[0x49]);
  PC_SAY("IT8888 50h=%02X: palette=%u port-80-snoop=%u F-seg-decode=%u delayed-transaction(PIO)=%u subtractive=%u; "
         "51h=%02X: DMA/master memory top %u MB, 16-bit recovery %u, 8-bit recovery %u; 52h=%02X forward-to-PCI; 53h=%02X ROM",
         c50, (c50 >> 6) & 3, (c50 >> 5) & 1, (c50 >> 3) & 1, (c50 >> 1) & 1, c50 & 1,
         c51, ((c51 >> 4) & 0xF) + 1, (c51 >> 2) & 3, c51 & 3, p[0x52], p[0x53]);
  PC_SAY("IT8888 54h=%08X: retry timer %u x8 (overflow=%u, to-SERR=%u), discard timer %u x256 clocks (overflow=%u, "
         "to-SERR=%u), DDMA-concurrent=%u, dummy-FRAME=%u, fixed-SA=%u, PCICLK-forced=%u, refresh=%u, IOCHCK=%u, byte-lane-err=%u",
         c54, c54 & 0x3F, (c54 >> 6) & 1, (c54 >> 7) & 1, (c54 >> 8) & 0x3F, (c54 >> 14) & 1, (c54 >> 15) & 1,
         (c54 >> 31) & 1, (c54 >> 29) & 1, (c54 >> 28) & 1, (c54 >> 27) & 1, (c54 >> 26) & 1, (c54 >> 18) & 1, (c54 >> 16) & 1);
  if (c54 & 0x40) PC_FLAG("IT8888 retry overflow: its PCI master gave up a retried transaction (54h bit 6)");
  if (c54 & 0x4000) PC_FLAG("IT8888 discard overflow: a delayed PIO transaction was discarded (54h bit 14)");
  if (c54 & 0x40000) PC_FLAG("IT8888 IOCHCK# was asserted on the ISA bus (54h bit 18)");
  if (c54 & 0x10000) PC_FLAG("IT8888 PCI I/O byte-lane error (54h bit 16)");
  for (i = 0; i < 6; ++i) {
    uint32_t v = rd32u(p, 0x58 + 4 * i);
    static const char *spd[4] = {"subtractive", "slow", "medium", "fast"};
    PC_SAY("IT8888 I/O space %u (%02Xh)=%08X: enable=%u speed=%s alias(10-bit)=%u size=%u base %04X", i, 0x58 + 4 * i, v,
           v >> 31, spd[(v >> 29) & 3], (v >> 28) & 1, 1u << ((v >> 24) & 7), v & 0xFFFF);
  }
  PC_SAY("IT8888 memory spaces 70h-7Ch: %08X %08X %08X %08X", rd32u(p, 0x70), rd32u(p, 0x74), rd32u(p, 0x78), rd32u(p, 0x7C));
}

/* bus 0 bridges with VGA Enable and 10-bit decode route the 3B0-3BB / 3C0-3DF
   aliases, including 83B0-83BB and 83C0-83DF (DDMA ch3 at 83B0, ch5 at 83D0) */
static void pc_vga_scan(HANDLE h) {
  unsigned d, f;
  int any = 0;
  for (d = 0; d < 32; ++d) {
    for (f = 0; f < 8; ++f) {
      uint32_t id, hdr, bc;
      if (!pc_rd32(h, 0, (uint8_t)d, (uint8_t)f, 0x00, &id) || (id & 0xFFFF) == 0xFFFF) { if (f == 0) break; continue; }
      if (!pc_rd32(h, 0, (uint8_t)d, (uint8_t)f, 0x0C, &hdr)) continue;
      if (((hdr >> 16) & 0x7F) == 1 && pc_rd32(h, 0, (uint8_t)d, (uint8_t)f, 0x3C, &bc)) {
        uint16_t b = (uint16_t)(bc >> 16);
        if (b & 8) {
          any = 1;
          PC_SAY("bus-0 bridge 0:%u.%u (%04X:%04X) has VGA Enable, 16-bit VGA decode=%u", d, f, id & 0xFFFF, id >> 16, (b >> 4) & 1);
          if (!(b & 0x10))
            PC_SAY("  -> 10-bit VGA decode: I/O 83B0-83BB and 83C0-83DF go to 0:%u.%u, not to the ISA card "
                   "(DDMA ch3 base 83B0 and ch5 base 83D0 overlap; ch1 at 8390 and the GUS at 8240/8340 do not)", d, f);
        }
      }
      if (f == 0 && !((hdr >> 16) & 0x80)) break;   /* not multi-function */
    }
  }
  if (!any) PC_SAY("bus-0 scan: no bridge has VGA Enable set");
}

/*
 * PCI path to the IT8888 (2026-12-17, PCIe-to-PCI adapters other than the
 * IT8893, first the ASMedia ASM1083/1085).
 *
 * The reference machine has the IT8888 behind an IT8893 in legacy
 * (subtractive) mode on root port 0:28.3, and the bring-up recipe was written
 * for exactly that: `bridge-iowin 0 28 3` (root port) and `bridge-iowin 3 0 0`
 * (which, as DDMA_LOCK_INVESTIGATION.md found, writes the IT8888 itself, not
 * the IT8893).  The IT8893 forwards 8000-8FFF only because it is subtractive.
 *
 * An ASM1083 comes up as a positive-decode bridge (prog-if 00h; ASM1083 data
 * sheet 2.3, 09h and 40h): it forwards downstream I/O only inside its own I/O
 * window (1Ch/1Dh/30h/32h).  The IT8888 has no I/O BARs, so Windows gives the
 * ASM1083 no I/O window and the alias window 8000-8FFF (card ports and the
 * DDMA registers at 8380-83FF) never reaches the card.  The root port is
 * whatever the slot is wired to, not 0:28.3.
 *
 * bridge-path (read-only) finds the bridges between bus 0 and the IT8888 and
 * reports what each one does with 8000-8FFF and with upstream DMA.
 * bridge-open opens the window on every positive-decode bridge in the path,
 * turns on I/O and bus master and turns off ISA Enable, and writes nothing to
 * a bridge that is already right (a second init + bridge-iowin in one boot
 * froze the PC on 2026-12-11; a no-op must stay a no-op).
 *
 * The walk reads 00h/0Ch/18h through CF8/CFC (IOCTL_IT8888_PCI_CFGRW, as
 * pc_vga_scan does): every device on bus 0, then on each bridge's secondary
 * bus device 0 first (a PCIe link has only device 0) and the others only if
 * device 0 is not the way on.  It never probes the IT8888's own bus.
 */
/* the walk, names and decode rules: core hw/pci_path.c (isa8888_path_*), on
   pc_rd32 through IOCTL_IT8888_PCI_CFGRW */
static int bp_rd(void *h, uint8_t b, uint8_t d, uint8_t f, uint8_t off, uint32_t *v) {
  return pc_rd32((HANDLE)h, b, d, f, off, v);
}




/* Where the IT8888 is: bus, device and function from Plug and Play
   (DEVPKEY_Device_BusNumber / DEVPKEY_Device_Address of the present
   PCI\VEN_1283&DEV_8888 devnode; no bus cycle).  The driver's GET_INFO
   Bus/Device/Function are never filled in (it8888_pci.c It8888GetInfo copies
   context fields nothing sets: 0:0.0, 2026-12-17), so they are only a last
   resort.  Behind the ASM1083 on the Q87 test machine the IT8888's instance ID
   ends in 0800, which looks like device 1, not 0. */
static uint8_t bp_it_dev, bp_it_fn;
static int bp_itbus(HANDLE h, uint8_t *bus) {
  DEVINST di = 0;
  DEVPROPTYPE t;
  ULONG sz, bn = 0, addr = 0;
  {
    if (it_devinst(&di)) {
      int ok = 1;
      sz = sizeof(bn);
      if (CM_Get_DevNode_PropertyW(di, &DEVPKEY_Device_BusNumber, &t, (PBYTE)&bn, &sz, 0) != CR_SUCCESS || t != DEVPROP_TYPE_UINT32) ok = 0;
      sz = sizeof(addr);
      if (ok && (CM_Get_DevNode_PropertyW(di, &DEVPKEY_Device_Address, &t, (PBYTE)&addr, &sz, 0) != CR_SUCCESS || t != DEVPROP_TYPE_UINT32)) ok = 0;
      if (ok && bn <= 255 && (addr >> 16) <= 31 && (addr & 0xFFFF) <= 7) {
        *bus = (uint8_t)bn;
        bp_it_dev = (uint8_t)(addr >> 16);
        bp_it_fn = (uint8_t)(addr & 0xFFFF);
        return 1;
      }
    }
  }
  fprintf(stderr, "the IT8888's location is not in Plug and Play; trying the driver's GET_INFO\n");
  {
    IT8888_INFO inf;
    DWORD r = 0;
    cfg_settle(h);
    memset(&inf, 0, sizeof(inf));
    if (!ioctl(h, IOCTL_IT8888_GET_INFO, NULL, 0, &inf, sizeof(inf), &r)) return 0;
    if (inf.Bus == 0 && inf.Device == 0) {
      fprintf(stderr, "GET_INFO says 0:0.0 (the driver does not fill it in): location unknown\n");
      return 0;
    }
    *bus = inf.Bus;
    bp_it_dev = inf.Device;
    bp_it_fn = inf.Function;
    return 1;
  }
}

/* The PCI host bridge (root bus) above the IT8888, from the PnP parent walk:
   0 until bp_find has run.  Servers have several root buses (DL380 Gen10:
   one per CPU PCIe stack, the IT8888 on bus 135 behind a root port on bus
   133), so the path does not start on bus 0. */
static DEVINST bp_root_di;
static unsigned bp_root_bus;

static void bp_fill(HANDLE h, isa8888_pci_node *x) {
  (void)isa8888_path_read_node(bp_rd, h, x->bus, x->dev, x->fn, x);
}

/* the bridges above the IT8888 from Plug and Play: CM_Get_Parent from the
   IT8888's devnode up to the first parent that is not a PCI device (the root
   bus, ACPI\PNP0A08 / PNP0A03).  Only the bridges found are read. */
static int bp_find_pnp(HANDLE h, uint8_t itbus, isa8888_pci_node *nd, unsigned *pn) {
  DEVINST di = 0, par = 0;
  isa8888_pci_node up[ISA8888_PATH_MAX];
  unsigned n = 0, k;
  if (!it_devinst(&di)) return 0;
  while (CM_Get_Parent(&par, di, 0) == CR_SUCCESS) {
    WCHAR id[512];
    DEVPROPTYPE t;
    ULONG sz, bn = 0, addr = 0;
    di = par;
    if (CM_Get_Device_IDW(di, id, (ULONG)(sizeof(id) / sizeof(id[0])), 0) != CR_SUCCESS) return 0;
    if (_wcsnicmp(id, L"PCI\\", 4) != 0) {   /* the root bus */
      sz = sizeof(bn);
      bp_root_di = di;
      bp_root_bus = (CM_Get_DevNode_PropertyW(di, &DEVPKEY_Device_BusNumber, &t, (PBYTE)&bn, &sz, 0) == CR_SUCCESS &&
                     t == DEVPROP_TYPE_UINT32) ? bn : (n ? up[n - 1].bus : itbus);
      break;
    }
    if (n >= ISA8888_PATH_MAX) return 0;
    sz = sizeof(bn);
    if (CM_Get_DevNode_PropertyW(di, &DEVPKEY_Device_BusNumber, &t, (PBYTE)&bn, &sz, 0) != CR_SUCCESS || t != DEVPROP_TYPE_UINT32) return 0;
    sz = sizeof(addr);
    if (CM_Get_DevNode_PropertyW(di, &DEVPKEY_Device_Address, &t, (PBYTE)&addr, &sz, 0) != CR_SUCCESS || t != DEVPROP_TYPE_UINT32) return 0;
    if (bn > 255 || (addr >> 16) > 31 || (addr & 0xFFFF) > 7) return 0;
    memset(&up[n], 0, sizeof(up[n]));
    up[n].bus = (uint8_t)bn; up[n].dev = (uint8_t)(addr >> 16); up[n].fn = (uint8_t)(addr & 0xFFFF);
    ++n;
  }
  if (!bp_root_di) return 0;
  for (k = 0; k < n; ++k) { nd[k] = up[n - 1 - k]; bp_fill(h, &nd[k]); }
  /* the host bridge's own BusNumber property is not its PCI bus (DL380: 0 for
     the root at 133); the top bridge sits on the root bus */
  bp_root_bus = n ? nd[0].bus : itbus;
  /* the chain must hang together: each bridge's secondary bus is the next one's bus */
  for (k = 0; k < n; ++k) {
    uint8_t below = (k + 1 < n) ? nd[k + 1].bus : itbus;
    if (nd[k].secondary != below) {
      fprintf(stderr, "PnP path: %u:%u.%u has secondary bus %u, expected %u; falling back to a bus scan\n",
              nd[k].bus, nd[k].dev, nd[k].fn, nd[k].secondary, below);
      bp_root_di = 0;
      return 0;
    }
  }
  *pn = n;
  return 1;
}

/* I/O ranges Windows gave the root bus (its allocated resources = the
   firmware's _CRS).  On a multi-root machine the CPU routes an I/O address
   only to the root bus whose range holds it, so 8000-8FFF must be inside one
   of these or no bridge window below helps.  1: inside, 0: not, -1: unknown */
#define BP_MAX_IO 16
/* the root bus's I/O ranges: count (0 = none), -1 = unknown */
static int bp_root_ranges(uint32_t *rb, uint32_t *re, int max) {
  LOG_CONF lc = 0;
  RES_DES rd = 0, nx = 0;
  RESOURCEID rid;
  int n = 0;
  if (!bp_root_di) return -1;
  if (CM_Get_First_Log_Conf(&lc, bp_root_di, ALLOC_LOG_CONF) != CR_SUCCESS &&
      CM_Get_First_Log_Conf(&lc, bp_root_di, BOOT_LOG_CONF) != CR_SUCCESS)
    return -1;
  if (CM_Get_Next_Res_Des(&rd, lc, ResType_IO, &rid, 0) == CR_SUCCESS) {
    for (;;) {
      IO_RESOURCE io;
      ULONG sz = 0;
      if (CM_Get_Res_Des_Data_Size(&sz, rd, 0) == CR_SUCCESS && sz >= sizeof(IO_DES) && sz <= sizeof(io) &&
          CM_Get_Res_Des_Data(rd, &io, sz, 0) == CR_SUCCESS && n < max) {
        rb[n] = (uint32_t)io.IO_Header.IOD_Alloc_Base;
        re[n] = (uint32_t)io.IO_Header.IOD_Alloc_End;
        ++n;
      }
      if (CM_Get_Next_Res_Des(&nx, rd, ResType_IO, &rid, 0) != CR_SUCCESS) { CM_Free_Res_Des_Handle(rd); break; }
      CM_Free_Res_Des_Handle(rd);
      rd = nx;
    }
  }
  CM_Free_Log_Conf_Handle(lc);
  return n;
}

/* the other cards' alias blocks (no bus cycle) */
static unsigned other_aliases(uint32_t *used) {
  unsigned n = 0;
#ifndef IT8888CTL_FAKE
  isa8888_card_id c[ISA8888_CARDS_MAX];
  int i, k = isa8888_win32_cards(c, ISA8888_CARDS_MAX);
  for (i = 0; i < k && i < ISA8888_CARDS_MAX; ++i)
    if (c[i].number != the_card.number && c[i].alias) used[n++] = c[i].alias;
#else
  (void)used;
#endif
  return n;
}

/* the alias block for this slot: 8000h if the root bus owns 8000-8FFF, else
   the first 4 KB block at or above 1000h inside one of its ranges.
   0 = none fits, -1 = the ranges are unknown (keep 8000h). */
static long bp_pick_alias(uint32_t cur) {
  uint32_t rb[BP_MAX_IO], re[BP_MAX_IO], used[ISA8888_CARDS_MAX];
  int n = bp_root_ranges(rb, re, BP_MAX_IO);
  unsigned nu = other_aliases(used);
  if (n < 0) return -1;
  /* several cards: keep the block the driver gave this one if the root bus owns it, else the next free one */
  if (nu) return n ? (long)isa8888_path_free_alias(rb, re, (unsigned)n, used, nu, cur) : 0;
  return (long)isa8888_path_pick_alias(rb, re, (unsigned)n);
}

static int bp_root_io(uint32_t lo, uint32_t hi) {
  uint32_t rb[BP_MAX_IO], re[BP_MAX_IO];
  int n, k, any = 0, inside = 0;
  if (!bp_root_di) return -1;
  n = bp_root_ranges(rb, re, BP_MAX_IO);
  if (n < 0) {
    PC_SAY("root bus %u: Windows lists no resources for it", bp_root_bus);
    return -1;
  }
  for (k = 0; k < n; ++k) {
    any = 1;
    PC_SAY("root bus %u: I/O %04X-%04X", bp_root_bus, rb[k], re[k]);
  }
  inside = isa8888_path_ranges_hold(rb, re, (unsigned)n, lo, hi);
  if (!any) { PC_FLAG("root bus %u has no I/O range at all: the CPU sends it no I/O cycles. Move the card to a slot on "
                      "another root bus (one whose bridge-path lists I/O ranges), or give this slot I/O in the BIOS", bp_root_bus);
              return 0; }
  if (!inside) {
    PC_FLAG("%04X-%04X is not inside root bus %u's I/O ranges above: the CPU routes those ports to another root bus, "
            "so the card never sees them. `it8888ctl init` moves the alias into this root's range (driver with IOCTL_IT8888_ALIAS), "
            "or move the card to a slot whose root bus has %04X-%04X", lo, hi, bp_root_bus, lo, hi);
    return 0;
  }
  PC_SAY("root bus %u's I/O ranges hold %04X-%04X: the CPU routes them to this slot", bp_root_bus, lo, hi);
  return 1;
}

/* bridges from the root bus down to the one whose secondary bus is itbus.
   1: found (*pn bridges, 0 if the IT8888 is on a root bus), 0: not found */
static int bp_find(HANDLE h, uint8_t itbus, isa8888_pci_node *nd, unsigned *pn) {
  *pn = 0;
  if (bp_find_pnp(h, itbus, nd, pn)) return 1;
  return isa8888_path_walk(bp_rd, h, 0, itbus, nd, ISA8888_PATH_MAX, pn);
}

/* the root port above the IT8888 for aspm / ddma-precheck when no rp= is given */
static int bp_root_port(HANDLE h, unsigned *rb, unsigned *rd, unsigned *rf) {
  isa8888_pci_node nd[ISA8888_PATH_MAX];
  unsigned n = 0, k;
  uint8_t itbus = 0;
  if (!bp_itbus(h, &itbus) || !bp_find(h, itbus, nd, &n)) return 0;
  for (k = 0; k < n; ++k)
    if (nd[k].pcie == 4) { *rb = nd[k].bus; *rd = nd[k].dev; *rf = nd[k].fn; return 1; }
  if (n) { *rb = nd[0].bus; *rd = nd[0].dev; *rf = nd[0].fn; return 1; }
  return 0;
}

/* does this bridge pass downstream I/O it has no window for? */

/* ASM1083 data sheet rev 2.3, 8.2.2: 40h hiding / legacy, 41h legacy mode */
static void bp_asm108x(const uint8_t *p) {
  uint8_t r40 = p[0x40], r41 = p[0x41];
  PC_SAY("ASM108x 40h=%02X: legacy (subtractive) mode=%u, zero device number on type-1 to type-0=%u, "
         "hide device 0/1/2 (AD16/17/18)=%u/%u/%u", r40, (r40 >> 6) & 1, (r40 >> 5) & 1, r40 & 1, (r40 >> 1) & 1, (r40 >> 2) & 1);
  PC_SAY("ASM108x 41h=%02X: in legacy mode: INTx messages upstream=%u, PME upstream=%u, SSID cap=%u; "
         "PCI pad pull-ups=%u, legacy policy=%u", r41, (r41 >> 5) & 1, (r41 >> 4) & 1, (r41 >> 6) & 1, (r41 >> 2) & 1, r41 & 3);
  if (r40 & 0x07) PC_FLAG("ASM108x hides PCI device(s) behind it (40h bits 2:0 = %u): the IT8888 on AD16 is device 0", r40 & 7);
  if ((r40 & 0x40) && !(r41 & 0x20))
    PC_FLAG("ASM108x is in legacy mode with INTx forwarding off (41h bit 5 = 0): PCI interrupts behind it never reach the host");
  if (!(r40 & 0x40))
    PC_SAY("ASM108x positive decode (its default): it forwards I/O only inside its I/O window, so %04X-%04X needs `bridge-open`", xl_alias, xl_alias + 0xFFF);
  PC_SAY("ASM108x note: no ASPM on its link (data sheet rev 2.0); early ASM1083 revisions are known to lose INTx "
         "deassert messages (spurious or stuck PCI interrupts), so the IT8888's interrupt count is worth watching");
}

static int bp_log_open(const char *what, char *logpath, size_t cap) {
  SYSTEMTIME st;
  GetLocalTime(&st);
  snprintf(logpath, cap, "%s-%04u%02u%02u-%02u%02u%02u.log", what, st.wYear, st.wMonth, st.wDay,
           st.wHour, st.wMinute, st.wSecond);
  ddst_log = CreateFileA(logpath, FILE_APPEND_DATA, FILE_SHARE_READ, NULL, OPEN_ALWAYS,
                         FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH, NULL);
  ddst_flush = 1;
  QueryPerformanceFrequency(&ddst_qpf);
  QueryPerformanceCounter(&ddst_t0);
  PC_SAY("%s %04u-%02u-%02u %02u:%02u:%02u", what, st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
  return ddst_log != INVALID_HANDLE_VALUE;
}
static void bp_log_close(const char *logpath) {
  PC_SAY("log %s", ddst_log != INVALID_HANDLE_VALUE ? logpath : "(none)");
  if (ddst_log != INVALID_HANDLE_VALUE) { CloseHandle(ddst_log); ddst_log = INVALID_HANDLE_VALUE; }
}

/* other bridges on the root bus whose I/O window overlaps [lo, hi] would take those cycles first */
static int bp_overlap_scan(HANDLE h, const isa8888_pci_node *top, uint32_t lo, uint32_t hi) {
  unsigned d, f;
  uint8_t rb = top ? top->bus : 0;
  int any = 0;
  for (d = 0; d < 32; ++d) {
    for (f = 0; f < 8; ++f) {
      uint32_t id, hdr, io, up;
      if (!pc_rd32(h, rb, (uint8_t)d, (uint8_t)f, 0x00, &id) || (id & 0xFFFF) == 0xFFFF) { if (f == 0) break; continue; }
      if (!pc_rd32(h, rb, (uint8_t)d, (uint8_t)f, 0x0C, &hdr)) continue;
      if (((hdr >> 16) & 0x7F) == 1 && !(top && top->dev == d && top->fn == f) &&
          pc_rd32(h, rb, (uint8_t)d, (uint8_t)f, 0x1C, &io) && pc_rd32(h, rb, (uint8_t)d, (uint8_t)f, 0x30, &up)) {
        uint32_t b = (io & 0xF0) << 8, l = ((io & 0xF000) | 0xFFF);
        if ((io & 0x0F) == 1) { b |= (up & 0xFFFF) << 16; l |= (up & 0xFFFF0000u); }
        if (b <= l && b <= hi && lo <= l) {
          ++any;
          PC_FLAG("bus-%u bridge %u:%u.%u (%04X:%04X) has I/O window %04X-%04X, which overlaps %04X-%04X: two root ports "
                  "would claim the same ports. If nothing behind it uses them (an old bridge-iowin on it, e.g. 0:28.3 from "
                  "the IT8893 slot), close it: pci-cfgwrite %u %u %u 0x1c 1 0xf0 and 0x1d 1 0x00", rb, rb, d, f, id & 0xFFFF, id >> 16,
                  b, l, lo, hi, rb, d, f);
        }
      }
      if (f == 0 && !((hdr >> 16) & 0x80)) break;
    }
  }
  if (!any) PC_SAY("bus-%u scan: no other bridge's I/O window overlaps %04X-%04X", rb, lo, hi);
  return any;
}

#ifndef ISA8888_ALIAS_VALID   /* core/include/isa8888/safety.h */
#define ISA8888_ALIAS_VALID(a) \
  ((unsigned long)(a) >= 0x1000ul && (unsigned long)(a) <= 0xF000ul && ((unsigned long)(a) & 0x0FFFul) == 0)
#endif
/* the driver's alias: 1 ok, 0 old driver (8000h), -1 error */
static int alias_get(HANDLE h, uint32_t *base) {
  IT8888_ALIAS a;
  DWORD r = 0;
  memset(&a, 0, sizeof(a));
  if (!DeviceIoControl(h, IOCTL_IT8888_ALIAS, &a, sizeof(a), &a, sizeof(a), &r, NULL)) {
    if (GetLastError() == ERROR_INVALID_FUNCTION) { *base = 0x8000; return 0; }
    return -1;
  }
  *base = a.Base;
  return 1;
}
static int alias_set(HANDLE h, uint32_t base) {
  IT8888_ALIAS a;
  DWORD r = 0;
  memset(&a, 0, sizeof(a));
  a.Base = base;
  if (!DeviceIoControl(h, IOCTL_IT8888_ALIAS, &a, sizeof(a), &a, sizeof(a), &r, NULL)) {
    fprintf(stderr, "alias: the driver refused %04X (error %lu)%s\n", base, GetLastError(),
            GetLastError() == ERROR_INVALID_FUNCTION ? ": this driver has no IOCTL_IT8888_ALIAS, rebuild it" :
            GetLastError() == ERROR_INVALID_ADDRESS ? ": another ISA8888 card has that block (`it8888ctl cards`)" : "");
    return -1;
  }
  xl_alias = a.Base;
  return a.Base == base ? 0 : -1;
}
/* pick the alias from the slot's root bus (Plug and Play, no bus cycle) and
   give it to the driver.  0 = done or nothing to do, -1 = cannot reach the card */
static int alias_auto(HANDLE h, int verbose) {
  uint8_t itbus = 0;
  unsigned n = 0;
  isa8888_pci_node nd[ISA8888_PATH_MAX];
  uint32_t cur = 0x8000;
  long pick;
  int have = alias_get(h, &cur);
  const char *env = isa8888_getenv("IT8888_ALIAS");
  if (env && *env) {
    uint32_t want = u32(env);
    if (!ISA8888_ALIAS_VALID(want)) { fprintf(stderr, "IT8888_ALIAS=%s is not a 4 KB block in 1000-F000\n", env); return -1; }
    if (want == cur) return 0;
    if (alias_set(h, want)) return -1;
    if (verbose) fprintf(stderr, "alias %04X (from IT8888_ALIAS)\n", want);
    return 0;
  }
  if (!bp_itbus(h, &itbus) || !bp_find(h, itbus, nd, &n)) return 0;   /* unknown: leave it */
  pick = bp_pick_alias(cur);
  if (pick < 0) return 0;
  if (pick == 0) {
    fprintf(stderr, "alias: root bus %u above the card owns no 4 KB I/O block (see bridge-path): no port can reach the card in this slot\n",
            bp_root_bus);
    return -1;
  }
  if ((uint32_t)pick == cur) return 0;
  if (have <= 0) {
    fprintf(stderr, "alias: this slot's root bus %u does not own %04X-%04X; it owns %04lX-%04lX. "
            "The loaded driver cannot move the alias (no IOCTL_IT8888_ALIAS): rebuild and reinstall it\n",
            bp_root_bus, cur, cur + 0xFFF, (unsigned long)pick, (unsigned long)pick + 0xFFF);
    return -1;
  }
  if (alias_set(h, (uint32_t)pick)) return -1;
  if (verbose) fprintf(stderr, "alias %04lX: this slot's root bus %u owns %04lX-%04lX, not %04X-%04X\n",
                       (unsigned long)pick, bp_root_bus, (unsigned long)pick, (unsigned long)pick + 0xFFF, cur, cur + 0xFFF);
  return 0;
}
/* it8888ctl alias [base|auto]: print the alias (hex, one line), or set it */
static int cmd_alias(HANDLE h, int ac, char **av) {
  uint32_t cur = 0x8000;
  if (ac >= 3 && (!strcmp(av[2], "help") || !strcmp(av[2], "-h"))) {
    puts("alias            print the high alias block (the 4 KB of host I/O the bridges forward to the IT8888)\n"
         "alias auto       pick it from the slot's root bus I/O ranges (as init does) and print it\n"
         "alias <base>     set it (4 KB aligned, 1000-F000); run init afterwards\n"
         "  Card port P is at P + alias; the IT8888's DDMA registers at alias + 380h-3FFh.\n"
         "  8000h by default; with several cards the driver gives each one its own block. Set IT8888_ALIAS to force it for init.");
    return 0;
  }
  if (ac >= 3 && !strcmp(av[2], "auto")) { if (alias_auto(h, 1) < 0) return 1; }
  else if (ac >= 3) {
    uint32_t want = u32(av[2]);
    if (!ISA8888_ALIAS_VALID(want)) { fprintf(stderr, "alias: %s is not a 4 KB block in 1000-F000\n", av[2]); return 2; }
    if (alias_set(h, want)) return 1;
  }
  if (alias_get(h, &cur) < 0) return 1;
  printf("0x%04X\n", cur);
  return 0;
}

static int cmd_bridge_path(HANDLE h, int ac, char **av) {
  isa8888_pci_node nd[ISA8888_PATH_MAX];
  unsigned n = 0, k;
  uint8_t itbus = 0, p[256], it[256];
  char logpath[MAX_PATH];
  int pio_ok = 1, dma_ok = 1;
  (void)ac; (void)av;
  pc_flags = 0;
  bp_log_open("bridge-path", logpath, sizeof(logpath));
  PC_SAY("read-only: PCI config reads of the root bus and of the bridges above the IT8888; no card I/O, no writes");
  if (!bp_itbus(h, &itbus)) { PC_SAY("cannot get the IT8888's bus from the driver; stopping"); bp_log_close(logpath); return 1; }
  PC_SAY("IT8888 is on bus %u", itbus);
  if (!bp_find(h, itbus, nd, &n)) {
    PC_SAY("no bridge chain from bus 0 to bus %u found (%u step(s) followed); stopping", itbus, n);
    bp_log_close(logpath);
    return 1;
  }
  if (bp_root_di) PC_SAY("root bus %u (from Plug and Play)%s", bp_root_bus,
                         bp_root_bus ? ": not bus 0, a second PCIe root (server CPU stack)" : "");
  for (k = 0; k < n; ++k) {
    const isa8888_pci_node *x = &nd[k];
    char who[16];
    pc_win w;
    uint16_t c;
    int sub, covers;
    snprintf(who, sizeof(who), "[%u]", k);
    PC_SAY("== [%u] %u:%u.%u %04X:%04X %s, prog-if %02X, buses %u-%u", k, x->bus, x->dev, x->fn, x->vendor, x->device,
           isa8888_path_name(x), x->progif, x->secondary, x->subordinate);
    if (!pc_dump(h, x->bus, x->dev, x->fn, p)) { PC_SAY("cannot read %u:%u.%u; stopping", x->bus, x->dev, x->fn); bp_log_close(logpath); return 1; }
    c = pc_cmdsts(who, p);
    pc_type1(who, p, &w);
    pc_caps(who, p);
    if (isa8888_path_is_asm108x(x->vendor, x->device)) bp_asm108x(p);
    if (x->vendor == 0x1283 && x->device == 0x8893) pc_it8893(p);
    sub = isa8888_path_subtractive(x, p[0x40]);
    covers = w.io_on && pc_in(xl_alias, w.iob, w.iol) && pc_in(xl_alias + 0xFFF, w.iob, w.iol);
    if (!(c & 1)) { PC_FLAG("%s I/O enable is off: no PIO passes it", who); pio_ok = 0; }
    if (sub) PC_SAY("%s subtractive decode: passes %04X-%04X without a window", who, xl_alias, xl_alias + 0xFFF);
    else if (covers) PC_SAY("%s I/O window covers %04X-%04X", who, xl_alias, xl_alias + 0xFFF);
    else { PC_FLAG("%s positive decode and its I/O window does not cover %04X-%04X: PIO and the DDMA registers stop here", who, xl_alias, xl_alias + 0xFFF); pio_ok = 0; }
    if (!sub && covers && (w.bc & 4)) {
      PC_FLAG("%s ISA Enable is on: 8100-83FF, 8500-87FF, ... (A[9:8] != 0) do not pass it, that is the GUS, SB and DDMA ports", who);
      pio_ok = 0;
    }
    if (!(c & 4)) { PC_FLAG("%s bus master is off: IT8888 DDMA cannot reach memory through it", who); dma_ok = 0; }
    pc_upstream_check(who, &w, c);
  }
  {
    int got = 0, t;
    for (t = 1; t <= 3 && !got; ++t) { got = pc_dump(h, itbus, bp_it_dev, bp_it_fn, it); if (!got && t < 3) Sleep(100); }
    if (got) {
      uint16_t c = rd16u(it, 4);
      PC_SAY("== IT8888 %u:%u.%u %04X:%04X rev %02X command %04X status %04X, interrupt pin %u line %u",
             itbus, bp_it_dev, bp_it_fn, rd16u(it, 0), rd16u(it, 2), it[8], c, rd16u(it, 6), it[0x3D], it[0x3C]);
      if (rd16u(it, 0) != 0x1283 || rd16u(it, 2) != 0x8888) PC_FLAG("%u:%u.%u is not the IT8888", itbus, bp_it_dev, bp_it_fn);
      if (bp_it_dev != 0) PC_SAY("IT8888 is device %u on its bus (IDSEL on AD%u), not device 0", bp_it_dev, 16 + bp_it_dev);
      if (!(c & 4)) { PC_FLAG("IT8888 bus master is off (run init)"); dma_ok = 0; }
    } else PC_SAY("IT8888 %u:%u.%u did not answer the HAL read (see the first-read note in DDMA_LOCK_INVESTIGATION.md)", itbus, bp_it_dev, bp_it_fn);
  }
  PC_SAY("== summary");
  PC_SAY("path: %s%u:%u.%u", n ? "" : "(none) ", n ? nd[0].bus : 0, n ? nd[0].dev : 0, n ? nd[0].fn : 0);
  for (k = 1; k < n; ++k) PC_SAY("      -> %u:%u.%u %s", nd[k].bus, nd[k].dev, nd[k].fn, isa8888_path_name(&nd[k]));
  PC_SAY("      -> IT8888 %u:%u.%u", itbus, bp_it_dev, bp_it_fn);
  PC_SAY("PIO to %04X-%04X: %s", xl_alias, xl_alias + 0xFFF, pio_ok ? "every bridge passes it" : "BLOCKED: run `it8888ctl bridge-open` (once per boot, before any card access)");
  PC_SAY("DDMA upstream: %s", dma_ok ? "bus master on along the path" : "BLOCKED: see the FLAG lines");
  {
    uint32_t al = 0x8000;
    (void)alias_get(h, &al);
    PC_SAY("alias block (driver): %04X-%04X", al, al + 0xFFF);
    if (bp_root_io(al, al + 0xFFF) == 0) pio_ok = 0;
    bp_overlap_scan(h, n ? &nd[0] : NULL, al, al + 0xFFF);
  }
  pc_vga_scan(h);
  PC_SAY("bridge-path done: %d FLAG line(s)", pc_flags);
  bp_log_close(logpath);
  return 0;
}

static int bp_cfgw(HANDLE h, const isa8888_pci_node *x, uint8_t off, uint8_t width, uint32_t v) {
  IT8888_PCI_CFG_RW rw;
  DWORD r = 0;
  memset(&rw, 0, sizeof(rw));
  rw.Bus = x->bus; rw.Device = x->dev; rw.Function = x->fn; rw.Offset = off; rw.Width = width; rw.Value = v; rw.Write = 1;
  return ioctl(h, IOCTL_IT8888_PCI_CFGRW, &rw, sizeof(rw), &rw, sizeof(rw), &r) ? 1 : 0;
}

/* bridge-reset (2026-12-17): secondary bus reset of the bridge directly above
   the IT8888 (bridge control bit 6 on, 100 ms, off, 1 s).  Behind an ASM1083
   this clears the state in which a config cycle after card I/O freezes the
   PC (tested: alive answered in 0.021 ms afterwards).  It resets the IT8888
   to its power-on values and pulses the ISA reset line, so the card restarts
   too.  The two writes go to the bridge itself, never to the IT8888's bus.
   Then the driver's config lock is opened again. */
static int cmd_bridge_reset(HANDLE h, int ac, char **av) {
  isa8888_pci_node nd[ISA8888_PATH_MAX];
  unsigned n = 0;
  uint8_t itbus = 0, p[256];
  uint16_t bc;
  int go = 0, i;
  IT8888_SAFETY sf;
  DWORD r = 0;
  char logpath[MAX_PATH];
  for (i = 2; i < ac; ++i) if (!strcmp(av[i], "yes")) go = 1;
  if (!bp_itbus(h, &itbus)) return 1;
  if (!bp_find(h, itbus, nd, &n) || n == 0) {
    fprintf(stderr, "bridge-reset: no bridge found above the IT8888 (bus %u)\n", itbus);
    return 1;
  }
  if (nd[n - 1].bus == 0 || nd[n - 1].pcie == 4 || (bp_root_di && nd[n - 1].bus == bp_root_bus)) {
    fprintf(stderr, "bridge-reset: the bridge above the IT8888 is on the root bus (%u:%u.%u): not resetting a root port or chipset bridge\n",
            nd[n - 1].bus, nd[n - 1].dev, nd[n - 1].fn);
    return 1;
  }
  if (!go) {
    printf("bridge-reset: would reset the bus behind %u:%u.%u (%04X:%04X %s).\n"
           "  This resets the IT8888 to power-on values and restarts the ISA card. Nothing was done.\n"
           "  Stop DOSBox-X and anything else using the card, then run: it8888ctl bridge-reset yes\n",
           nd[n - 1].bus, nd[n - 1].dev, nd[n - 1].fn, nd[n - 1].vendor, nd[n - 1].device, isa8888_path_name(&nd[n - 1]));
    return 2;
  }
  bp_log_open("bridge-reset", logpath, sizeof(logpath));
  if (!pc_dump(h, nd[n - 1].bus, nd[n - 1].dev, nd[n - 1].fn, p)) { PC_SAY("cannot read the bridge"); bp_log_close(logpath); return 1; }
  bc = (uint16_t)(p[0x3E] | (p[0x3F] << 8));
  bc &= 0xFBFFu;   /* bit 10 is write-1-to-clear */
  PC_SAY("%u:%u.%u %04X:%04X %s: bridge control %04X; secondary bus reset on", nd[n - 1].bus, nd[n - 1].dev, nd[n - 1].fn,
         nd[n - 1].vendor, nd[n - 1].device, isa8888_path_name(&nd[n - 1]), bc);
  if (!bp_cfgw(h, &nd[n - 1], 0x3E, 2, (uint32_t)(bc | 0x0040u))) { bp_log_close(logpath); return 1; }
  Sleep(100);
  if (!bp_cfgw(h, &nd[n - 1], 0x3E, 2, (uint32_t)(bc & ~0x0040u))) {
    PC_SAY("could NOT turn the reset off again: the bus stays in reset. Run: it8888ctl pci-cfgwrite %u %u %u 0x3e 2 0x%04x",
           nd[n - 1].bus, nd[n - 1].dev, nd[n - 1].fn, bc & ~0x0040u);
    bp_log_close(logpath);
    return 1;
  }
  PC_SAY("secondary bus reset off; waiting 1 s");
  Sleep(1000);
  if (drv_safety(h, &sf) == 0 && (sf.Reserved[0] & IT8888_CFGLOCK_PRESENT)) {
    unsigned mode = (sf.Reserved[0] >> 8) & 0xFF;
    memset(&sf, 0, sizeof(sf));
    sf.Version = IT8888_SAFETY_VERSION; sf.Flags = IT8888_SAFETY_SET_CFGLOCK; sf.Reserved[0] = IT8888_CFGLOCK_MODE_OFF;
    if (DeviceIoControl(h, IOCTL_IT8888_SET_SAFETY, &sf, sizeof(sf), &sf, sizeof(sf), &r, NULL)) {
      memset(&sf, 0, sizeof(sf));
      sf.Version = IT8888_SAFETY_VERSION; sf.Flags = IT8888_SAFETY_SET_CFGLOCK;
      sf.Reserved[0] = (mode == IT8888_CFGLOCK_MODE_OFF) ? IT8888_CFGLOCK_MODE_AUTO : mode;
      (void)DeviceIoControl(h, IOCTL_IT8888_SET_SAFETY, &sf, sizeof(sf), &sf, sizeof(sf), &r, NULL);
      PC_SAY("the driver's config lock is open again (it closes at the next card access)");
    } else {
      PC_SAY("could not open the driver's config lock (error %lu)", GetLastError());
    }
  }
  PC_SAY("done. The IT8888 is at power-on values: run init, bridge-open and the window writes again before using the card");
  bp_log_close(logpath);
  return 0;
}

/* recover (2026-12-24): back to a clean card without a power-off.  The driver
   does it (IOCTL_IT8888_RECOVER, core hw/recover.c).  For a card that lost its
   setup in sleep, or a healthy one.  Not after an access that timed out: that
   froze the PC on 2026-12-24 (docs/isa8888/asm1083.md), so it refuses then,
   unless forced.  Last line for the scripts: "RECOVER: ...". */
static int cmd_recover(HANDLE h, int ac, char **av) {
  IT8888_RECOVER v;
  DWORD r = 0;
  int go = ac >= 3 && !strcmp(av[2], "yes");
  int force = go && ac == 4 && !strcmp(av[3], "force");
  IT8888_SAFETY s;
  if (ac > 2 && (!go || (ac > 3 && !force))) { puts("recover [yes [force]]   reset the slot, the bridge, the IT8888 and the ISA cards; without yes: only say whether it is possible\n"
                            "  Exit 0 = the card answers (run setup again) or possible, 2 = not possible, nothing sent, 3 = power off at the wall for 30 s\n"
                            "  Refused after an access that timed out: the reset then froze the PC. force: try it all the same"); return 2; }
  if (!force && drv_safety(h, &s) == 0 && (s.SlowCount || (s.Flags & IT8888_SAFETY_F_LATCHED))) {
    puts("RECOVER: REFUSED a card access timed out, and a reset after that can freeze the PC. Nothing was sent. Save your work, shut down, "
         "power off at the wall for 30 s");
    return 3;
  }
  memset(&v, 0, sizeof(v));
  v.Version = IT8888_RECOVER_VERSION;
  v.Flags = go ? IT8888_RECOVER_GO : 0;
  if (go) { puts("recover: resetting the slot, the bridge and the ISA bus (3 to 20 seconds)"); fflush(stdout); }
  if (!DeviceIoControl(h, IOCTL_IT8888_RECOVER, &v, sizeof(v), &v, sizeof(v), &r, NULL)) {
    DWORD e = GetLastError();
    if (e == ERROR_INVALID_FUNCTION) puts("RECOVER: UNSUPPORTED this driver is older than 0.6: build and install the current one");
    else printf("RECOVER: REFUSED error %lu%s%s\n", e, drv_err_hint(e) ? ": " : "", drv_err_hint(e) ? drv_err_hint(e) : "");
    return 2;
  }
  if (v.Result == IT8888_RECOVER_UNSUPPORTED) {
    puts("RECOVER: UNSUPPORTED the bridge is not right below a PCIe root port, or it was not healthy when the driver started. Nothing was sent");
    return 2;
  }
  if (!go) {
    puts("recover: this resets the IT8888 and every ISA card on it. Close DOSBox-X first, then: it8888ctl recover yes");
    puts("RECOVER: POSSIBLE nothing was sent");
    return 0;
  }
  printf("recover: %u tr%s, %u ms, last step: %s; bridge %08X, IT8888 %08X\n", (unsigned)v.Rounds, v.Rounds == 1 ? "y" : "ies",
         (unsigned)v.TimeMs, isa8888_recover_step_name((int)v.Step), (unsigned)v.BridgeId, (unsigned)v.CardId);
  if (v.Result == IT8888_RECOVER_OK) {
    puts("RECOVER: OK the IT8888 answers and is at power-on values. Run setup before using a card");
    return 0;
  }
  if (v.Result == IT8888_RECOVER_NOT_RESET) {
    puts(v.Step == ISA8888_REC_HOT_RESET
         ? "RECOVER: FAILED the PCIe link reset had no effect: the bridge kept its registers. Nothing was changed"
         : "RECOVER: FAILED the bus reset had no effect: the IT8888 kept its registers. The driver now refuses all card access. Save your work, shut down, "
           "power off at the wall for 30 s");
    return 3;
  }
  printf("RECOVER: FAILED the %s does not answer after three resets. The driver now refuses all card access. Save your work, shut down, "
         "power off at the wall for 30 s\n", v.Result == IT8888_RECOVER_NO_BRIDGE ? "bridge" : "IT8888");
  return 3;
}

static int cmd_bridge_open(HANDLE h, int ac, char **av) {
  isa8888_pci_node nd[ISA8888_PATH_MAX];
  unsigned n = 0, k, writes = 0;
  uint8_t itbus = 0, p[256];
  uint32_t base = 0x8000, limit = 0x8FFF;
  int dry = 0, force = 0, i, rc = 0, pos = 0;
  (void)alias_get(h, &base);   /* the driver's alias block (8000h unless init moved it) */
  limit = base + 0xFFF;
  char logpath[MAX_PATH];
  for (i = 2; i < ac; ++i) {
    if (!strcmp(av[i], "dry")) dry = 1;
    else if (!strcmp(av[i], "force")) force = 1;
    else if (!strcmp(av[i], "help") || !strcmp(av[i], "-h")) {
      puts("bridge-open [base limit] [dry]   (default: the driver's alias block, `it8888ctl alias`; 0x8000 0x8fff unless init moved it)\n"
           "  Finds the bridges between the root bus and the IT8888 (bridge-path) and, on each one, as needed:\n"
           "  opens the I/O window to cover base-limit (positive-decode bridges only: a subtractive one such as\n"
           "  the IT8893 in legacy mode is left alone), turns on I/O and bus master, turns off ISA Enable.\n"
           "  A bridge that is already right gets no write.  dry: print what it would write, write nothing.\n"
           "  It refuses when another root-bus bridge already has an I/O window over base-limit, or when base-limit\n"
           "  is outside the root bus's I/O ranges (multi-root servers) (force: go on anyway).\n"
           "  Replaces `bridge-iowin 0 28 3 ...` + `bridge-iowin 3 0 0 ...` on any machine.");
      return 0;
    } else if (pos == 0) { base = u32(av[i]); ++pos; }
    else if (pos == 1) { limit = u32(av[i]); ++pos; }
  }
  if (pos == 1 || (base & 0xFFF) || (limit & 0xFFF) != 0xFFF || base > limit || limit > 0xFFFF) {
    fprintf(stderr, "bridge-open: base must be 4 KB aligned, limit must end in FFF, both below 10000h\n");
    return 2;
  }
  pc_flags = 0;
  bp_log_open(dry ? "bridge-open-dry" : "bridge-open", logpath, sizeof(logpath));
  if (!bp_itbus(h, &itbus) || !bp_find(h, itbus, nd, &n)) {
    PC_SAY("cannot find the bridges above the IT8888; nothing written");
    bp_log_close(logpath);
    return 1;
  }
  PC_SAY("IT8888 at %u:%u.%u, %u bridge(s) above it; window %04X-%04X%s", itbus, bp_it_dev, bp_it_fn, n, base, limit, dry ? " (dry run)" : "");
  if (n == 0) { PC_SAY("no bridge above the IT8888: nothing to open"); bp_log_close(logpath); return 0; }
  if (bp_root_io(base, limit) == 0 && !force && !dry) {
    PC_SAY("refusing: %04X-%04X does not reach root bus %u (see the FLAG). Give force to open the windows anyway", base, limit, bp_root_bus);
    bp_log_close(logpath);
    return 1;
  }
  if (bp_overlap_scan(h, &nd[0], base, limit) && !force && !dry) {
    PC_SAY("refusing: another root port already decodes %04X-%04X (see the FLAG). Close that window, or give force", base, limit);
    bp_log_close(logpath);
    return 1;
  }
  for (k = 0; k < n && rc == 0; ++k) {
    const isa8888_pci_node *x = &nd[k];
    isa8888_bridge_plan pl;
    uint16_t c;
    if (!pc_dump(h, x->bus, x->dev, x->fn, p)) { PC_SAY("cannot read %u:%u.%u; stopping", x->bus, x->dev, x->fn); rc = 1; break; }
    /* what this bridge needs: core hw/pci_path.c (it8dos gussetup uses the same plan) */
    isa8888_path_bridge_plan(x, rd32u(p, 0x04), rd32u(p, 0x1C), rd32u(p, 0x30), rd32u(p, 0x3C), p[0x40], base, limit, &pl);
    PC_SAY("[%u] %u:%u.%u %04X:%04X %s: command %04X, I/O window %s %04X-%04X, bridge control %04X%s", k, x->bus, x->dev, x->fn,
           x->vendor, x->device, isa8888_path_name(x), pl.old_command, pl.window_open ? "open" : "closed", pl.win_base, pl.win_limit,
           pl.old_bridge_control, pl.subtractive ? ", subtractive" : "");
    c = pl.old_command;
    if (pl.flags & ISA8888_PLAN_OPEN_WINDOW) {
      if (pl.window_open)
        PC_SAY("[%u] replacing the open window %04X-%04X (to undo: pci-cfgwrite %u %u %u 0x1c 1 0x%02x, 0x1d 1 0x%02x, "
               "0x30 2 0x%04x, 0x32 2 0x%04x)", k, pl.win_base, pl.win_limit, x->bus, x->dev, x->fn, p[0x1C], p[0x1D], rd16u(p, 0x30), rd16u(p, 0x32));
      PC_SAY("[%u] %s I/O window %04X-%04X (and I/O enable)", k, dry ? "would open" : "opening", base, limit);
      if (!dry) {
        IT8888_BRIDGE_IOWIN win;
        DWORD r = 0;
        memset(&win, 0, sizeof(win));
        win.Bus = x->bus; win.Device = x->dev; win.Function = x->fn; win.Base = base; win.Limit = limit;
        if (!ioctl(h, IOCTL_IT8888_BRIDGE_IOWIN, &win, sizeof(win), &win, sizeof(win), &r)) { rc = 1; break; }
        ++writes;
        c = win.NewCommand;
      } else c |= 1;
    }
    if ((c & 5) != 5) {
      PC_SAY("[%u] %s command %04X -> %04X (I/O%s, bus master%s)", k, dry ? "would write" : "writing", c, c | 5,
             (c & 1) ? " already on" : " on", (c & 4) ? " already on" : " on");
      if (!dry) { if (!bp_cfgw(h, x, 0x04, 2, (uint32_t)(c | 5))) { rc = 1; break; } ++writes; }
    }
    if (pl.flags & ISA8888_PLAN_BRIDGE_CONTROL) {
      PC_SAY("[%u] %s bridge control %04X -> %04X (ISA Enable off: it blocks A[9:8] != 0, the card ports)", k,
             dry ? "would write" : "writing", pl.old_bridge_control, pl.bridge_control);
      if (!dry) { if (!bp_cfgw(h, x, 0x3E, 2, pl.bridge_control)) { rc = 1; break; } ++writes; }
    }
    if (isa8888_path_is_asm108x(x->vendor, x->device) && (p[0x40] & 0x40) && !(p[0x41] & 0x20))
      PC_FLAG("[%u] ASM108x legacy mode with INTx forwarding off (41h bit 5): not changed here", k);
  }
  if (rc == 0 && !dry) {
    /* read back */
    for (k = 0; k < n; ++k) {
      const isa8888_pci_node *x = &nd[k];
      if (!pc_dump(h, x->bus, x->dev, x->fn, p)) continue;
      PC_SAY("[%u] now: command %04X, 1C=%02X 1D=%02X 30=%04X 32=%04X, bridge control %04X", k, rd16u(p, 4), p[0x1C], p[0x1D],
             rd16u(p, 0x30), rd16u(p, 0x32), rd16u(p, 0x3E));
    }
  }
  PC_SAY("bridge-open %s: %u config write(s)%s", rc ? "FAILED" : "done", writes,
         (rc == 0 && writes == 0 && !dry) ? " (the path was already open)" : "");
  bp_log_close(logpath);
  return rc;
}

/* ---- ISA memory: mem-open, mem-scan, mem-read, mem-test (2026-12-23) ----
   For cards with memory or a BIOS (VGA, PicoMEM).  mem-open puts the first MB
   of the ISA bus at a free 1 MB PCI block on a 16 MB boundary: opens it on
   each positive-decode bridge (20h), sets the IT8888's window 70h and tells
   the driver.  It is part of the card setup, once per boot: after init and
   bridge-open and before any card access, like the I/O windows.  The other
   three work through the driver (core cards/isa8888_mem.c). */
#define MO_MAX_USED 512
typedef struct mo_ranges { uint32_t b[MO_MAX_USED], e[MO_MAX_USED]; unsigned n; int full; } mo_ranges;
static void mo_put(mo_ranges *r, uint64_t b, uint64_t e) {
  if (b > 0xFFFFFFFFull || e < b) return;
  if (e > 0xFFFFFFFFull) e = 0xFFFFFFFFull;
  if (r->n >= MO_MAX_USED) { r->full = 1; return; }
  r->b[r->n] = (uint32_t)b; r->e[r->n] = (uint32_t)e; ++r->n;
}
/* the memory ranges Windows gave one device; 0 = it has none or they are unknown */
static int mo_dev_mem(DEVINST di, mo_ranges *r) {
  LOG_CONF lc = 0;
  RES_DES rd = 0, nx = 0;
  RESOURCEID rid;
  unsigned had = r->n;
  if (CM_Get_First_Log_Conf(&lc, di, ALLOC_LOG_CONF) != CR_SUCCESS &&
      CM_Get_First_Log_Conf(&lc, di, BOOT_LOG_CONF) != CR_SUCCESS) return 0;
  if (CM_Get_Next_Res_Des(&rd, lc, ResType_Mem, &rid, 0) == CR_SUCCESS) {
    for (;;) {
      union { MEM_RESOURCE m; uint8_t b[512]; } u;
      ULONG sz = 0;
      if (CM_Get_Res_Des_Data_Size(&sz, rd, 0) == CR_SUCCESS && sz >= sizeof(MEM_DES) && sz <= sizeof(u) &&
          CM_Get_Res_Des_Data(rd, &u, sz, 0) == CR_SUCCESS)
        mo_put(r, u.m.MEM_Header.MD_Alloc_Base, u.m.MEM_Header.MD_Alloc_End);
      if (CM_Get_Next_Res_Des(&nx, rd, ResType_Mem, &rid, 0) != CR_SUCCESS) { CM_Free_Res_Des_Handle(rd); break; }
      CM_Free_Res_Des_Handle(rd);
      rd = nx;
    }
  }
  CM_Free_Log_Conf_Handle(lc);
  return r->n != had;
}
/* every present device's memory, except the root buses' (they list what they
   pass down).  The bridges above this IT8888 count as used too: a window of
   theirs that is already open is taken over only when it is the whole block.
   skip_board: leave out what the BIOS reserves for the motherboard itself. */
static int mo_used(mo_ranges *r, int skip_board) {
  ULONG len = 0;
  WCHAR *ids, *p;
  if (CM_Get_Device_ID_List_SizeW(&len, NULL, CM_GETIDLIST_FILTER_PRESENT) != CR_SUCCESS || !len) return 0;
  len += 4096;
  ids = (WCHAR *)calloc(len, sizeof(WCHAR));
  if (!ids) return 0;
  if (CM_Get_Device_ID_ListW(NULL, ids, len, CM_GETIDLIST_FILTER_PRESENT) != CR_SUCCESS) { free(ids); return 0; }
  for (p = ids; *p; p += wcslen(p) + 1) {
    DEVINST di;
    if (!_wcsnicmp(p, L"ACPI\\PNP0A03", 12) || !_wcsnicmp(p, L"ACPI\\PNP0A08", 12)) continue;
    if (skip_board && (!_wcsnicmp(p, L"ACPI\\PNP0C01", 12) || !_wcsnicmp(p, L"ACPI\\PNP0C02", 12))) continue;
    if (CM_Locate_DevNodeW(&di, p, CM_LOCATE_DEVNODE_NORMAL) == CR_SUCCESS) (void)mo_dev_mem(di, r);
  }
  free(ids);
  return r->n != 0;
}
static int mo_map(HANDLE h, uint32_t host, uint32_t flags, IT8888_MEM_MAP *m) {
  DWORD r = 0;
  memset(m, 0, sizeof(*m));
  m->Version = IT8888_MEM_VERSION; m->HostBase = host; m->Flags = flags;
  return DeviceIoControl(h, IOCTL_IT8888_MEM_MAP, m, sizeof(*m), m, sizeof(*m), &r, NULL) ? 0 : (int)GetLastError();
}
static int mo_map_low(HANDLE h, uint32_t first, uint32_t last, IT8888_MEM_MAP *m) {
  DWORD r = 0;
  memset(m, 0, sizeof(*m));
  m->Version = IT8888_MEM_VERSION; m->Flags = IT8888_MEM_LOW; m->First = first; m->Last = last;
  return DeviceIoControl(h, IOCTL_IT8888_MEM_MAP, m, sizeof(*m), m, sizeof(*m), &r, NULL) ? 0 : (int)GetLastError();
}
#define MO_OPEN(m) ((m)->HostBase || ((m)->Flags & IT8888_MEM_LOW))
static int cmd_mem_open(HANDLE h, int ac, char **av) {
  isa8888_pci_node nd[ISA8888_PATH_MAX];
  static mo_ranges root, used;
  IT8888_MEM_MAP m;
  uint8_t itbus = 0, p[256];
  uint32_t host = 0, want = 0, end, word, v, first = 0, last = 0;
  unsigned n = 0, k, writes = 0;
  int dry = 0, low = 0, i, rc = 1, e;
  char logpath[MAX_PATH];
  for (i = 2; i < ac; ++i) {
    if (!strcmp(av[i], "dry")) dry = 1;
    else if (!strcmp(av[i], "low")) low = 1;
    else if (!strncmp(av[i], "base=", 5)) want = u32(av[i] + 5);
    else {
      puts("mem-open [base=0xD0000000 | low] [dry]\n"
           "  For cards with memory or a BIOS (VGA, PicoMEM): makes ISA A0000h-FFFFFh reachable.\n"
           "  Finds a free 1 MB PCI block on a 16 MB boundary, opens it on the bridges above the IT8888 and in the\n"
           "  IT8888's memory window 70h, and tells the driver.  Once per boot, after init and bridge-open and before\n"
           "  any card access.  base=: use this block.  dry: say what it would do, write nothing.\n"
           "  low: for 8-bit cards. Opens the part of C0000h-DFFFFh that this PC passes to its slots, at its own address\n"
           "  below 1 MB, in place of the block. Memory outside that part is not reachable in that boot.");
      return 2;
    }
  }
  if (want && low) { fprintf(stderr, "mem-open: low has no base=\n"); return 2; }
  if (want && !isa8888_cfg_mem_host_valid(want)) { fprintf(stderr, "mem-open: base must be a multiple of 0x01000000\n"); return 2; }
  if ((e = mo_map(h, 0, 0, &m)) != 0) {
    fprintf(stderr, e == ERROR_INVALID_FUNCTION ? "mem-open: this driver has no ISA memory yet: build and install the current one\n"
                                                : "mem-open: the driver refused (error %d)\n", e);
    return 1;
  }
  if (low) {
    ULONG ft = 0;
    DWORD r = 0;
    if (!DeviceIoControl(h, IOCTL_IT8888_GET_FEATURES, NULL, 0, &ft, sizeof(ft), &r, NULL) || !(ft & IT8888_FEATURE_MEM_LOW)) {
      fprintf(stderr, "mem-open: this driver cannot do `low` yet: build and install the current one\n");
      return 1;
    }
  }
  if (MO_OPEN(&m) && !dry && low != !!(m.Flags & IT8888_MEM_LOW)) {
    fprintf(stderr, "mem-open: ISA memory is open already in this boot, %s. Power off at the wall for 30 s to change it\n",
            low ? "at a high address" : "below 1 MB (low)");
    return 1;
  }
  if (MO_OPEN(&m) && !dry) {
    printf("mem-open: already open: ISA %05X-%05X at PCI %08X-%08X\n", (unsigned)m.First, (unsigned)m.Last,
           (unsigned)(m.HostBase + m.First), (unsigned)(m.HostBase + m.Last));
    return 0;
  }
  pc_flags = 0;
  bp_log_open(dry ? "mem-open-dry" : "mem-open", logpath, sizeof(logpath));
  if (!bp_itbus(h, &itbus) || !bp_find(h, itbus, nd, &n) || !n) {
    PC_SAY("cannot find the bridges above the IT8888; nothing written");
    goto out;
  }
  /* where: free in every list Windows has */
  memset(&root, 0, sizeof(root)); memset(&used, 0, sizeof(used));
  if (!bp_root_di || !mo_dev_mem(bp_root_di, &root)) { PC_SAY("Windows lists no memory ranges for root bus %u; nothing written", bp_root_bus); goto out; }
  if (!mo_used(&used, low) || used.full) { PC_SAY("cannot read which PCI memory is in use%s; nothing written", used.full ? " (too many ranges)" : ""); goto out; }
  for (k = 0; k < root.n; ++k) PC_SAY("root bus %u: memory %08X-%08X", bp_root_bus, root.b[k], root.e[k]);
  if (low) {
    if (!isa8888_path_low_mem(root.b, root.e, root.n, used.b, used.e, used.n, &first, &last)) {
      PC_SAY("Windows lists no free part of C0000-DFFFF that this PC passes to its slots; nothing written");
      goto out;
    }
    word = isa8888_cfg_mem_low_decode(first, last, ISA8888_POS_MEM_SPEED_SLOW);
    host = 0;   /* bridges pass 1 MB steps: 00000000-000FFFFF. The PC keeps what is RAM to itself */
    end = ISA8888_MEM_BLOCK - 1u;
    PC_SAY("IT8888 at %u:%u.%u; %05X-%05X goes to the slots and is free (%u ranges in use checked)%s", itbus, bp_it_dev, bp_it_fn,
           first, last, used.n, dry ? " (dry run)" : "");
    goto look;
  }
  host = isa8888_path_free_mem(root.b, root.e, root.n, used.b, used.e, used.n, want);
  if (!host || (want && host != want)) {
    if (want) PC_SAY("%08X-%08X is not free or not inside the root bus's ranges%s; nothing written", want, want + 0xFFFFF, host ? "" : ", and no other block is");
    else PC_SAY("no free 1 MB block on a 16 MB boundary below %08lX; nothing written", (unsigned long)ISA8888_MEM_HOST_END);
    goto out;
  }
  end = host + ISA8888_MEM_BLOCK - 1u;
  word = isa8888_cfg_mem_decode(host, 20, ISA8888_POS_MEM_SPEED_SLOW);
  PC_SAY("IT8888 at %u:%u.%u; block %08X-%08X is free (%u ranges in use checked)%s", itbus, bp_it_dev, bp_it_fn, host, end, used.n, dry ? " (dry run)" : "");
look:
  /* look at every bridge before the first write */
  for (k = 0; k < n; ++k) {
    uint32_t b, l;
    int sub;
    if (!pc_dump(h, nd[k].bus, nd[k].dev, nd[k].fn, p)) { PC_SAY("cannot read %u:%u.%u; nothing written", nd[k].bus, nd[k].dev, nd[k].fn); goto out; }
    sub = isa8888_path_subtractive(&nd[k], p[0x40]);
    i = isa8888_path_mem_window(rd32u(p, 0x20), &b, &l);
    PC_SAY("[%u] %u:%u.%u %04X:%04X %s: command %04X, memory window %s %08X-%08X%s", k, nd[k].bus, nd[k].dev, nd[k].fn, nd[k].vendor,
           nd[k].device, isa8888_path_name(&nd[k]), rd16u(p, 4), i ? "open" : "closed", b, l, sub ? ", subtractive" : "");
    if (i && b != 0 && !sub)
      PC_SAY("[%u] Windows or the BIOS opened that window; only this ISA8888 is behind it, so it is replaced (to undo: pci-cfgwrite %u %u %u 0x20 4 0x%08X)",
             k, nd[k].bus, nd[k].dev, nd[k].fn, rd32u(p, 0x20));
  }
  for (k = 0; k < n; ++k) {
    uint16_t c;
    if (!pc_dump(h, nd[k].bus, nd[k].dev, nd[k].fn, p)) { PC_SAY("cannot read %u:%u.%u; stopping", nd[k].bus, nd[k].dev, nd[k].fn); goto out; }
    c = rd16u(p, 4);
    if (!isa8888_path_subtractive(&nd[k], p[0x40]) && !isa8888_path_passes_mem(rd32u(p, 4) | 2u, rd32u(p, 0x20), host, end)) {
      v = isa8888_cfg_bridge_memwin(host, end);
      PC_SAY("[%u] %s memory window %08X-%08X (20h = %08X)", k, dry ? "would open" : "opening", host, end, v);
      if (!dry) { if (!bp_cfgw(h, &nd[k], ISA8888_BRIDGE_MEM, 4, v)) goto out; ++writes; }
    }
    if (!(c & 2)) {
      PC_SAY("[%u] %s command %04X -> %04X (memory on)", k, dry ? "would write" : "writing", c, c | 2);
      if (!dry) { if (!bp_cfgw(h, &nd[k], 0x04, 2, (uint32_t)(c | 2))) goto out; ++writes; }
    }
  }
  {
    uint32_t b = 0, l = 0;
    (void)isa8888_cfg_mem_window(word, &b, &l);
    PC_SAY("IT8888 window 70h: %s %08X (%u KB at %08X, slow)", dry ? "would write" : "writing", word, (unsigned)((l - b + 1u) / 1024u), b);
  }
  if (dry) { rc = 0; goto out; }
  {
    IT8888_CFG_ACCESS a;
    DWORD r = 0;
    memset(&a, 0, sizeof(a));
    a.Offset = ISA8888_CFG_POS_MEM0; a.Width = 4; a.Value = word;
    if (!ioctl(h, IOCTL_IT8888_CFG_WRITE, &a, sizeof(a), NULL, 0, &r)) goto out;
    a.Value = 0;
    if (!ioctl(h, IOCTL_IT8888_CFG_READ, &a, sizeof(a), &a, sizeof(a), &r)) goto out;
    if (a.Value != word) { PC_SAY("70h reads back %08X, not %08X: the window is not set", (unsigned)a.Value, word); goto out; }
    a.Offset = 0x04; a.Width = 2; a.Value = 0;
    if (!ioctl(h, IOCTL_IT8888_CFG_READ, &a, sizeof(a), &a, sizeof(a), &r)) goto out;
    if (a.Value == 0xFFFF || !(a.Value & 2)) { PC_SAY("the IT8888's command register is %04X: memory is off. Run init first", (unsigned)a.Value); goto out; }
  }
  if ((e = low ? mo_map_low(h, first, last, &m) : mo_map(h, host, 0, &m)) != 0) {
    PC_SAY("the driver refused the block (error %d%s)", e, e == ERROR_INVALID_ADDRESS ? ": no bridge above the IT8888 has it in its open window, or another ISA8888 has its memory below 1 MB" :
           e == ERROR_BUSY ? ": its DMA buffer is below 1 MB" : "");
    goto out;
  }
  PC_SAY("mem-open done: ISA %05X-%05X at PCI %08X-%08X, %u bridge write(s)", (unsigned)m.First, (unsigned)m.Last,
         (unsigned)(host + m.First), (unsigned)(host + m.Last), writes);
  rc = 0;
out:
  if (rc) PC_SAY("mem-open FAILED");
  bp_log_close(logpath);
  return rc;
}
/* ---- setup (2026-12-24): the whole card setup of a boot in one command ----
   Order, windows and checks: core hw/setup.c; card detection: core
   cards/isa8888_find.c.  Here only what each step does on Windows.  Everything
   goes through this one handle: the driver has one owner at a time.  Lines for
   the scripts: "SETUP: <DONE|ALREADY|REFUSED|FAILED> ..." and "FITTED: ...". */
typedef struct su_ctx { HANDLE h; uint32_t slow0; int have_safety, low; } su_ctx;
static uint32_t su_mem_first, su_mem_last;   /* what of ISA memory is open */
static int cmd_alive(HANDLE h);
static int su_rd(void *c, uint8_t off, uint32_t *v) {
  IT8888_CFG_ACCESS a;
  DWORD r = 0;
  memset(&a, 0, sizeof(a)); a.Offset = off; a.Width = 4;
  if (!ioctl(((su_ctx *)c)->h, IOCTL_IT8888_CFG_READ, &a, sizeof(a), &a, sizeof(a), &r)) return 1;
  *v = a.Value;
  return 0;
}
static int su_wr(void *c, uint8_t off, uint32_t v) {
  IT8888_CFG_ACCESS a;
  DWORD r = 0;
  memset(&a, 0, sizeof(a)); a.Offset = off; a.Width = 4; a.Value = v;
  return ioctl(((su_ctx *)c)->h, IOCTL_IT8888_CFG_WRITE, &a, sizeof(a), NULL, 0, &r) ? 0 : 1;
}
static int su_init(void *c) { return cmd_init(((su_ctx *)c)->h); }
static int su_stopped(void *c) {
  su_ctx *x = (su_ctx *)c;
  IT8888_SAFETY s;
  if (!x->have_safety) return 0;
  return drv_safety(x->h, &s) != 0 || s.SlowCount != x->slow0 || (s.Flags & IT8888_SAFETY_F_LATCHED);
}
static int su_dma(void *c) {
  static char *a[] = {"it8888ctl", "dma-alloc-low", "65536"};
  IT8888_DMA_INFO d;
  DWORD r = 0;
  memset(&d, 0, sizeof(d));
  if (DeviceIoControl(((su_ctx *)c)->h, IOCTL_IT8888_DMA_INFO, NULL, 0, &d, sizeof(d), &r, NULL) && d.Size >= 65536 &&
      d.LogicalAddress && d.LogicalAddress < 0x01000000ULL) return 0;
  return cmd_dma_alloc_low(((su_ctx *)c)->h, 3, a);
}
#ifdef IT8888CTL_FAKE
static int su_bridges(void *c) { (void)c; return 0; }   /* the simulated card has no bridges */
#else
static int su_bridges(void *c) {
  static char *a[] = {"it8888ctl", "bridge-open"};
  return cmd_bridge_open(((su_ctx *)c)->h, 2, a);
}
static int su_memory(void *c) {
  static char *a[] = {"it8888ctl", "mem-open", "low"};
  return cmd_mem_open(((su_ctx *)c)->h, ((su_ctx *)c)->low ? 3 : 2, a);
}
#endif
static int su_aspm(void *c) {
  static char *a[] = {"it8888ctl", "aspm", "off"};
  return cmd_aspm(((su_ctx *)c)->h, 3, a);
}
static void su_say(void *c, int step, int res) {
  (void)c;
  if (res < 0) printf("-- %s\n", isa8888_setup_step_name(step));
  else if (res) printf("-- %s: %s\n", isa8888_setup_step_name(step), res == 2 ? "left out" : "FAILED");
  fflush(stdout);
}
/* the service contract for the card detection */
static int su_mem_read(void *c, uint32_t addr, unsigned width, uint8_t *data, uint32_t n) {
  if (addr < su_mem_first || addr > su_mem_last || n - 1u > su_mem_last - addr) { memset(data, 0xFF, n); return 0; }   /* not open: as an empty bus */
  while (n) {
    IT8888_MEM_ACCESS a;
    DWORD r = 0;
    memset(&a, 0, sizeof(a));
    a.Address = addr; a.Count = n < IT8888_MEM_MAX ? n : IT8888_MEM_MAX; a.Width = (uint8_t)width;
    if (!ioctl((HANDLE)c, IOCTL_IT8888_MEM_READ, &a, sizeof(a), data, a.Count, &r)) return -1;
    addr += a.Count; data += a.Count; n -= a.Count;
  }
  return 0;
}
static uint64_t su_now_us(void *c) {
  LARGE_INTEGER t, f;
  (void)c;
  QueryPerformanceCounter(&t); QueryPerformanceFrequency(&f);
  return (uint64_t)((double)t.QuadPart * 1e6 / (double)f.QuadPart);
}
/* Plug and Play cards: "PNP: ..." lines.  The registers are what the card holds: a part that
   looks at all 16 address bits has the host port (8220h for 220h). */
static void su_print_pnp(const isa8888_pnp *p) {
  static const char *const why[] = {"off", "set now", "on", "LEFT OFF: no free port, IRQ or DMA channel that it can use",
                                    "not switched on here: it wants card memory", "LEFT OFF: it did not take the values"};
  char id[8], c2[8];
  int i, k;
  if (!p->n_cards) { puts("PNP: no Plug and Play card"); return; }
  for (i = 0; i < p->n_cards; ++i) {
    isa8888_pnp_id(p->card[i].id, id);
    printf("PNP: card %s \"%s\"%s\n", id, p->card[i].name, p->card[i].sum_ok ? "" : " (its description has an error)");
    for (k = 0; k < p->n_parts; ++k) {
      const isa8888_pnp_part *t = &p->part[k];
      int j;
      if (t->card != i) continue;
      isa8888_pnp_id(t->id, id);
      isa8888_pnp_id(t->compat, c2);
      printf("PNP:   %s%s%s: %s", id, t->compat ? " = " : "", t->compat ? c2 : "", why[t->state % 6u]);
      for (j = 0; j < t->n_io; ++j) { if (t->io[j]) printf("%s %Xh", j ? "," : ", ports", t->io[j]); else printf(", MIDI off (another card has 330h)"); }
      if (t->irq) printf(", IRQ %u", t->irq);
      if (t->dma) printf(", DMA %u", t->dma);
      for (j = 0; j < t->n_io; ++j) printf("%s%04X", j ? " " : " [registers ", t->base[j]);
      puts(t->n_io ? "]" : "");
    }
  }
  if (p->more) puts("PNP: more cards or parts than this tool has room for: those are off");
  for (k = 0; k < p->n_parts; ++k)
    if (p->part[k].state == ISA8888_PNP_REFUSED)
      puts("PNP: a card did not keep what was written: please keep these lines, they are what is needed to look into it");
}
static void su_add(char *list, size_t room, const char *what) {
  const size_t n = strlen(list);
  snprintf(list + n, room - n, " %s", what);
}
static void su_print_cards(const isa8888_found *f) {
  static const char *const vk[] = {"", "VGA", "CGA, Tandy or EGA type", "MDA or Hercules type"};
  char list[80] = "";
  int i;
  if (f->fdc) { printf("floppy controller: answers at 3F0h (status %02X)\n", f->fdc_msr); su_add(list, sizeof(list), "fdc"); }
  if (f->pgus) {
    unsigned now = isa8888_pgus_mode_now(f->pgus_fw, f->pgus_mode);
    printf("PicoGUS: %s, protocol %u, %s mode\n", f->pgus_fw, f->pgus_protocol, isa8888_pgus_mode_name(now));
    if (now != f->pgus_mode) printf("PicoGUS: %s mode is saved in it, from the next power-off on\n", isa8888_pgus_mode_name(f->pgus_mode));
  }
  if (f->gus) { printf("Gravis Ultrasound: answers at 240h (status %02X)\n", f->gus_status); su_add(list, sizeof(list), "gus"); }
  if (f->sb) {
    printf("Sound Blaster: answers at 220h, DSP %u.%02u", f->sb_major, f->sb_minor);
    if (f->sb_irq) printf(", IRQ %u", f->sb_irq);
    if (f->sb_dma) printf(", DMA %u", f->sb_dma);
    puts(f->sb_cfg == ISA8888_SB_CFG_SET ? " (set now, it has no jumpers for them)" : f->sb_pnp ? " (Plug and Play)" : "");
    if (f->sb_cfg == ISA8888_SB_CFG_FIXED)
      puts("Sound Blaster: its IRQ or DMA channel is not right for the bridge, and it did not take new ones (a Plug and Play card?)");
    if (f->gus && f->sb_dma == 3 && f->sb_irq != 5)
      puts("NOTE: a Gravis Ultrasound and a Sound Blaster: the GUS has IRQ 5 and DMA 1, the Sound Blaster has the ones above");
    else if (f->gus) puts("NOTE: a Gravis Ultrasound and a Sound Blaster answer, and both may have IRQ 5 or DMA 1: take one out before you play sound");
    su_add(list, sizeof(list), "sb");
  }
  if (f->ne2k) { printf("NE2000: answers at 300h (command register %02X)\n", f->ne2k_cr); su_add(list, sizeof(list), "ne2k"); }
  if (f->picomem) { puts("PicoMEM: answers at 2A0h"); su_add(list, sizeof(list), "picomem"); }
  if (f->pgfx) { printf("PicoGFX: answers at 2A0h (version %u)\n", f->pgfx_ver); su_add(list, sizeof(list), "picogfx"); }
  if (f->video) {
    printf("video card: %s%s%s\n", vk[f->video & 3], f->video_woken ? ", switched on now" : "",
           f->video_bios ? ", BIOS at C0000" : ", no BIOS at C0000");
    su_add(list, sizeof(list), "video");
  }
  for (i = 0; i < f->n_areas; ++i) {
    if (f->area[i].kind == ISA8888_MEM_EMPTY) continue;
    printf("memory %05X-%05X: ", (unsigned)f->area[i].first, (unsigned)f->area[i].last);
    if (f->area[i].kind == ISA8888_MEM_ROM)
      printf("card BIOS, %u bytes, checksum %s\n", (unsigned)f->area[i].rom_bytes, f->area[i].rom_sum_ok ? "OK" : "WRONG");
    else puts("something answers");
  }
  printf("FITTED:%s\n", list[0] ? list : " none");
}
/* The DMA channels, from the cards that answer: only theirs after a fresh setup.
   Later in the same boot missing ones are added and none is taken away, so
   `channels` by hand still counts (a card this does not know).  Never saved.
   Driver state only, no bus cycle.  Line for the user: "CHANNELS: ...". */
static void chan_list(unsigned mask, char *out, size_t n);
static void su_channels(HANDLE h, const isa8888_found *f, int fresh) {
  IT8888_STATE st;
  IT8888_CHANNELS c;
  DWORD r = 0;
  char list[24], was[24];
  unsigned need;
  if (drv_state(h, &st) != 0) { puts("CHANNELS: not known (this driver is too old to say)"); return; }
  chan_list(st.ChannelAllowMask, was, sizeof(was));
  need = isa8888_found_channels(f, st.ChannelAllowMask);
  if (!need) { printf("CHANNELS: %s, left as they were: no card that uses DMA answers\n", was); return; }
  memset(&c, 0, sizeof(c));
  c.Mask = fresh ? need : (st.ChannelAllowMask | need);
  if (c.Mask == st.ChannelAllowMask) { printf("CHANNELS: %s, as before\n", was); return; }
  chan_list(c.Mask, list, sizeof(list));
  if (!DeviceIoControl(h, IOCTL_IT8888_SET_CHANNELS, &c, sizeof(c), &c, sizeof(c), &r, NULL)) {
    printf("CHANNELS: %s, NOT changed to %s (error %lu)\n", was, list, GetLastError());
    return;
  }
  printf("CHANNELS: %s, for the cards that answer (was %s)\n", list, was);
}
static int cmd_setup(HANDLE h, int ac, char **av) {
  static isa8888_found f;
  static isa8888_pnp pnp;
  isa8888_setup_window w[ISA8888_SETUP_WINDOWS];
  isa8888_setup_ops o;
  isa8888_setup_report rep;
  isa8888_backend be;
  IT8888_SAFETY s;
  IT8888_MEM_MAP m;
  su_ctx x;
  uint32_t alias = 0x8000, ortec = 0;
  int i, rc, plan = 0, usage = 0, vga = 0, scsi = 0, disks = 0, low = 0;
  for (i = 2; i < ac; ++i) {
    if (!strcmp(av[i], "plan")) plan = 1;
    else if (!strcmp(av[i], "low")) low = 1;
    else if (!strcmp(av[i], "disks")) disks = 1;
    else if (!strcmp(av[i], "pgus")) continue;   /* needed until 2026-12-26: its control port is always open now */
    else if (!strcmp(av[i], "vga")) vga = 1;
    else if (!strcmp(av[i], "scsi")) scsi = 1;
    else if (!strncmp(av[i], "ortec=", 6) && (ortec = isa8888_ortec_mem(av[i] + 6)) != 0) continue;
    else usage = 1;
  }
  if (usage) {
    puts("setup [plan] [pgus] [vga] [scsi|disks] [low] [ortec=c000|d000]   the whole card setup of a boot: init, bridges, ISA memory, port windows, DMA buffer; then which cards answer, and their DMA channels\n"
         "  Once per boot, before any card access.  Run again in the same boot it writes nothing and lists the cards again.\n"
         "  plan: print the windows, touch nothing.\n"
         "  pgus: accepted, no effect: the PicoGUS control port (1D0h, at 85D0h) is always opened, except with scsi.\n"
         "  vga: opens port 102h, which some VGA cards need to switch on, in place of the one for Plug and Play cards (A79h).\n"
         "  scsi: opens port 779h, which wakes a UMAX UDS-IS11 SCSI card (`scsi-test`), in place of the PicoGUS control port and IDE,\n        and 280h for it alone: no PicoMEM, PicoGFX or VGA in that boot.\n"
         "  disks: opens port 779h in place of 280h-2FFh and 46E8h: SCSI, IDE and the PicoGUS in one boot, no PicoMEM or PicoGFX, no COM2.\n"
         "  low: ISA memory at its own address below 1 MB, for 8-bit cards with memory (`mem-open low`). Only the part this PC passes to its slots.\n"
         "  ortec=c000 or ortec=d000: an Ortec card is fitted, with its 64 KB of memory there (its jumper). It cannot be found by itself.\n"
         "  Keeps its ports 292h-2A2h from Plug and Play cards, and stops if a PicoGFX or a PicoMEM has some of them. Nothing is written to it.\n"
         "  Exit 0 = ready, 2 = refused (nothing written; with ortec= also when another card is in its way), 3 = failed (power off at the wall for 30 s)");
    return 2;
  }
  setvbuf(stdout, NULL, _IONBF, 0);
  (void)alias_get(h, &alias);
  if (plan) {
    isa8888_setup_windows((uint16_t)alias, (vga ? ISA8888_SETUP_ALT_VGA : 0) | (scsi ? ISA8888_SETUP_ALT_SCSI : 0), w);
    for (i = 0; i < ISA8888_SETUP_WINDOWS; ++i)
      printf("window %02X: %04X-%04X\n", w[i].reg, w[i].base, w[i].base + (1u << w[i].size_log2) - 1u);
    puts("SETUP: PLAN");
    return 0;
  }
  memset(&x, 0, sizeof(x));
  x.h = h; x.low = low;
  x.have_safety = drv_safety(h, &s) == 0;
  if (x.have_safety) {
    x.slow0 = s.SlowCount;
    if (s.SlowCount && (s.Reserved[0] & IT8888_CFGLOCK_ASM108X)) {
      printf("SETUP: REFUSED slow (the driver has seen %u slow card access(es) since it started; behind the ASM1083 the next one can "
             "freeze the PC). Nothing was sent. Power off at the wall for 30 s\n", (unsigned)s.SlowCount);
      return 3;
    }
    /* the first slow access stops everything after it */
    if ((s.Reserved[0] & IT8888_CFGLOCK_ASM108X) && s.SlowMode != IT8888_SLOW_LATCH) {
      DWORD r = 0;
      memset(&s, 0, sizeof(s));
      s.Version = IT8888_SAFETY_VERSION; s.Flags = IT8888_SAFETY_SET_SLOW_MODE; s.SlowMode = IT8888_SLOW_LATCH;
      if (!ioctl(h, IOCTL_IT8888_SET_SAFETY, &s, sizeof(s), &s, sizeof(s), &r)) return 1;
    }
  }
  if ((rc = cmd_alive(h)) != 0) {
    puts(rc == 5 ? "SETUP: REFUSED locked (the driver's config lock is closed). Nothing was written" :
         rc == 4 ? "SETUP: REFUSED busy" : "SETUP: REFUSED silent (the IT8888 does not answer). Power off at the wall for 30 s");
    return rc == 3 ? 3 : 2;
  }
  if (alias_auto(h, 1) < 0) { puts("SETUP: REFUSED slot (no free port block here). Nothing was written"); return 2; }
  (void)alias_get(h, &alias);
  memset(&o, 0, sizeof(o));
  o.ctx = &x; o.cfg_read = su_rd; o.cfg_write = su_wr; o.init = su_init; o.bridges = su_bridges;
#ifndef IT8888CTL_FAKE
  if (mo_map(h, 0, 0, &m) == 0) o.memory = su_memory;   /* a driver before 0.5 has none */
#endif
  o.aspm = su_aspm; o.dma = su_dma; o.stopped = su_stopped; o.say = su_say; o.vga = vga; o.scsi = scsi; o.disks = disks;
  rc = isa8888_setup_run(&o, (uint16_t)alias, &rep);
  if (rc == ISA8888_SETUP_REFUSED) {
    if (rep.state == ISA8888_SETUP_PARTIAL) {
      puts("SETUP: REFUSED partial (this boot's setup was done by an older script or by hand, and some windows are missing). "
           "Nothing was written. Power off at the wall for 30 s to change it");
      return 2;
    }
    puts("SETUP: REFUSED silent (the IT8888 does not answer). Power off at the wall for 30 s");
    return 3;
  }
  if (rc == ISA8888_SETUP_ALREADY && disks && (rep.open & (ISA8888_OPEN_SCSI | ISA8888_OPEN_PGUS)) != (ISA8888_OPEN_SCSI | ISA8888_OPEN_PGUS)) {
    puts("SETUP: REFUSED ports (this boot is set up already, in another way than `disks`, and no window may change now). Nothing was written.\n"
         "  Power off at the wall for 30 s, then `it8888ctl setup disks` first");
    return 2;
  }
  if (rc == ISA8888_SETUP_ALREADY && scsi && !(rep.open & ISA8888_OPEN_SCSI)) {
    puts("SETUP: REFUSED ports (this boot is set up already, without port 779h, and no window may change now). Nothing was written.\n"
         "  Power off at the wall for 30 s, then `it8888ctl setup scsi` first");
    return 2;
  }
  if (rc == ISA8888_SETUP_ALREADY && low && (mo_map(h, 0, 0, &m) != 0 || !(m.Flags & IT8888_MEM_LOW))) {
    puts("SETUP: REFUSED memory (this boot is set up already, without `low`, and no window may change now). Nothing was written.\n"
         "  Power off at the wall for 30 s, then `it8888ctl setup low` first");
    return 2;
  }
  if (rc == ISA8888_SETUP_FAILED) {
    if (rep.bad_reg)
      printf("-- window %02X: wrote %08X (slow behind an ASM1083), read back %08X\n", rep.bad_reg, (unsigned)rep.wrote, (unsigned)rep.read);
    printf("SETUP: FAILED at %s. Nothing more was sent. Power off at the wall for 30 s\n", isa8888_setup_step_name(rep.step));
    return 3;
  }
  memset(&be, 0, sizeof(be));
  be.ctx = h; be.port_read = gb_rd; be.port_write = gb_wr; be.now_us = su_now_us;
  if (mo_map(h, 0, 0, &m) == 0 && MO_OPEN(&m)) {
    be.mem_read = su_mem_read;
    su_mem_first = m.First; su_mem_last = m.Last;
    if (m.Flags & IT8888_MEM_LOW)
      printf("MEMORY: low, %05X-%05X only (at its own address, for 8-bit cards)\n", (unsigned)m.First, (unsigned)m.Last);
    else
      puts("MEMORY: high (A0000-FFFFF, for 16-bit cards: an 8-bit card's memory reads FF, it needs `setup low`)");
    if (rc == ISA8888_SETUP_ALREADY && (m.Flags & IT8888_MEM_LOW) && !low)
      puts("NOTE: this boot was set up with `low` and stays so. For plain `setup`, power off at the wall for 30 s first");
  }
  puts("-- cards");
  if (isa8888_find_cards(&be, (uint16_t)alias, rep.open, &f) != 0 || su_stopped(&x)) {
    puts("SETUP: FAILED at cards (an access was refused or slow). Nothing more was sent. Power off at the wall for 30 s");
    return 3;
  }
  if (ortec && (i = isa8888_ortec_declare(&f, ortec)) != ISA8888_ORTEC_OK) {
    su_print_cards(&f);
    if (i == ISA8888_ORTEC_PORTS_TAKEN)
      printf("SETUP: REFUSED ortec (a %s answers at 2A0h, and the Ortec card has ports 2A0h-2A2h too). ", f.pgfx ? "PicoGFX" : "PicoMEM");
    else
      printf("SETUP: REFUSED ortec (another card's BIOS is inside the Ortec card's memory, %05X-%05X). ", (unsigned)ortec, (unsigned)(ortec + ISA8888_ORTEC_MEM_BYTES - 1u));
    puts("Nothing more was sent to the cards. Power off at the wall for 30 s, then take one of the two out, or move one");
    return 2;
  }
  if (((rep.open & ISA8888_OPEN_PNP) && isa8888_pnp_setup(&be, (uint16_t)alias, &f, &pnp) != 0) ||
      isa8888_sb16_config(&be, (uint16_t)alias, &f) != 0 ||
      su_stopped(&x)) {
    puts("SETUP: FAILED at cards (an access was refused or slow). Nothing more was sent. Power off at the wall for 30 s");
    return 3;
  }
  printf("SETUP KIND: %s\n", rep.open & ISA8888_OPEN_SCSI ? rep.open & ISA8888_OPEN_PGUS ? "disks" : "scsi" : rep.open & ISA8888_OPEN_VGA ? "vga" : "normal");
  if (rep.open & ISA8888_OPEN_PGUS) printf("PICOGUS PORT: %04X\n", isa8888_setup_port((uint16_t)alias, 0x1D0));
  else if (rep.open & ISA8888_OPEN_SCSI) printf("PICOGUS PORT: closed, in favour of the SCSI card's wake-up port 779h (%04X)\n", isa8888_setup_scsi_port((uint16_t)alias));
  else puts("PICOGUS PORT: closed (this boot was set up by an older it8888ctl)");
  if (rep.open & ISA8888_OPEN_PNP) su_print_pnp(&pnp);
  else printf("PNP: not looked for (this boot was set up %s)\n", rep.open & ISA8888_OPEN_VGA ? "for a VGA card, or by an older it8888ctl" : "by an older it8888ctl");
  su_print_cards(&f);
  if (f.ortec) {
    printf("Ortec card: as you said, not looked for: ports 292h-2A2h (%04X-%04X), memory %05X-%05X%s\n",
           isa8888_setup_port((uint16_t)alias, ISA8888_ORTEC_PORT), isa8888_setup_port((uint16_t)alias, ISA8888_ORTEC_PORT_LAST),
           (unsigned)f.ortec, (unsigned)(f.ortec + ISA8888_ORTEC_MEM_BYTES - 1u), be.mem_read ? "" : ", but ISA memory is not open");
    if ((rep.open & ISA8888_OPEN_PNP) && isa8888_ortec_pnp_clash(&pnp) >= 0)
      puts("NOTE: a Plug and Play card was switched on near its ports earlier in this boot. Power off at the wall for 30 s, then this setup first");
  }
  if (f.video_bios && !f.video && !(rep.open & ISA8888_OPEN_VGA))
    puts("NOTE: a video BIOS answers, but no video card: it may need port 102h. Power off at the wall for 30 s, then `it8888ctl setup vga` first");
  su_channels(h, &f, rc != ISA8888_SETUP_ALREADY);
  printf("SETUP: %s memory=%s dma=%s\n", rc == ISA8888_SETUP_ALREADY ? "ALREADY" : "DONE", be.mem_read ? "open" : "no", rep.dma ? "ok" : "no");
  return 0;
}
/* ---- modem-test (2026-12-26): a serial port or modem on the ISA bus ----
   Polled, no interrupt (OUT2 stays off, so the card does not drive its IRQ line).  Every card
   write is followed by a read of the card.  It never dials. */
typedef struct md_ctx { HANDLE h; uint16_t base; int bad; } md_ctx;
static uint8_t md_r(md_ctx *m, int reg) {
  uint8_t v = 0xFF;
  if (!m->bad && port_in8(m->h, (uint16_t)(m->base + reg), &v) != 0) m->bad = 1;
  return m->bad ? 0xFF : v;
}
static void md_w(md_ctx *m, int reg, uint8_t v) {
  if (!m->bad && port_out8(m->h, (uint16_t)(m->base + reg), v) != 0) m->bad = 1;
  (void)md_r(m, 7);   /* the scratch register: a read there changes nothing */
}
static int md_wait(md_ctx *m, uint8_t mask, unsigned ms) {
  uint64_t end = su_now_us(NULL) + ms * 1000ull;
  do {
    uint8_t v = md_r(m, 5);
    if (m->bad || v == 0xFF) return 0;
    if (v & mask) return 1;
  } while (su_now_us(NULL) < end);
  return 0;
}
static int md_there(md_ctx *m) {
  uint8_t a, b;
  if (md_r(m, 5) == 0xFF && md_r(m, 2) == 0xFF) return 0;
  md_w(m, 7, 0x5A); a = md_r(m, 7);
  md_w(m, 7, 0xA5); b = md_r(m, 7);
  return !m->bad && a == 0x5A && b == 0xA5;
}
static int md_stopped(void) {
  puts("RESULT: STOPPED: a card access was refused or slow. Power off at the wall for 30 s before anything else");
  return 3;
}
/* send a command, print what comes back; 1 = the answer has OK in it */
static int md_ask(md_ctx *m, const char *cmd, unsigned ms) {
  char s[2000];
  size_t n = 0, i, k;
  const char *p, *up;
  while ((md_r(m, 5) & 1u) && !m->bad && n++ < 256) (void)md_r(m, 0);
  n = 0;
  for (p = cmd; ; ++p) {
    if (!md_wait(m, 0x20, 200)) { printf("  %s: the card does not take a byte\n", cmd); return 0; }
    md_w(m, 0, (uint8_t)(*p ? *p : '\r'));
    if (!*p) break;
  }
  while (n < sizeof(s) - 1 && md_wait(m, 0x01, ms)) {
    char c = (char)(md_r(m, 0) & 0x7F);
    if (c == 0x10) { if (md_wait(m, 0x01, 200)) (void)md_r(m, 0); continue; }   /* an event in voice mode */
    s[n++] = c;
    s[n] = 0;
    if (strstr(s, "\nOK\r\n") || strstr(s, "\nERROR\r\n") || strstr(s, "\nVCON\r\n")) break;
    if ((up = strstr(s, "\nCONNECT")) != NULL && strstr(up, "\r\n")) break;   /* maybe with a speed; samples come next */
  }
  s[n] = 0;
  printf("  %s ->", cmd);
  for (i = k = 0; i < n; ++i) {
    if (s[i] >= 32 && s[i] < 127) { if (k) putchar(' '); k = 0; if (!i) putchar(' '); putchar(s[i]); }
    else k = 1;
  }
  puts(n ? "" : " no answer");
  return strstr(s, "\nOK\r\n") || strstr(s, "\nVCON\r\n") || strstr(s, "\nCONNECT");
}
/* The serial port at `port`, or the first that answers (0): 0 = found, else the exit code. */
static int md_find(HANDLE h, uint32_t port, md_ctx *m) {
  static const uint16_t com[3] = {0x3F8, 0x2F8, 0x3E8};
  isa8888_setup_ops o;
  su_ctx x;
  uint32_t alias = 0x8000;
  int i, open = 0, ok;
  (void)alias_get(h, &alias);
  memset(&x, 0, sizeof(x)); x.h = h;
  memset(&o, 0, sizeof(o)); o.ctx = &x; o.cfg_read = su_rd;
  if (isa8888_setup_state(&o, (uint16_t)alias, &open) != ISA8888_SETUP_READY) { puts("RESULT: NOT STARTED: run `it8888ctl setup` first"); return 2; }
  memset(m, 0, sizeof(*m));
  m->h = h;
  for (i = 0; i < (port ? 1 : 3); ++i) {
    uint16_t p = port ? (uint16_t)port : com[i];
    if ((open & ISA8888_OPEN_NO_280) && p >= 0x280 && p < 0x300) { printf("serial port at %Xh: not looked for, 280h-2FFh are closed in this boot\n", p); continue; }
    m->base = isa8888_setup_port((uint16_t)alias, p);
    ok = md_there(m);
    printf("serial port at %Xh (%04X): %s\n", p, m->base, ok ? "answers" : "nothing");
    if (m->bad) return md_stopped();
    if (ok) return 0;
  }
  puts("RESULT: FAIL: no serial port answers");
  return 1;
}
static int cmd_modem_test(HANDLE h, int ac, char **av) {
  md_ctx m;
  uint32_t port = 0;
  int i, loop = 1, ok;
  if (ac > 3 || (ac == 3 && ((port = u32(av[2])) < 0x200 || port > 0x3F8 || (port & 7)))) {
    puts("modem-test [port]   a serial port or modem on the ISA bus: its registers, its loopback, then AT, ATI and ATI3 to the modem.\n"
         "  port: 0x3F8 (COM1), 0x2F8 (COM2) or 0x3E8 (COM3); without it the first that answers.  Needs `setup` in this boot.  Never dials.\n"
         "  Exit 0 = the modem answered, 1 = it did not, 2 = not started, 3 = a card access failed (power off at the wall for 30 s)");
    return 2;
  }
  if ((i = md_find(h, port, &m)) != 0) return i;
  /* 9600 bit/s, 8 bits, no interrupts, no FIFO */
  md_w(&m, 3, 0x83); md_w(&m, 0, 12); md_w(&m, 1, 0); md_w(&m, 3, 0x03); md_w(&m, 1, 0); md_w(&m, 2, 0);
  printf("registers: IER %02X IIR %02X LCR %02X MCR %02X LSR %02X MSR %02X\n", md_r(&m, 1), md_r(&m, 2), md_r(&m, 3), md_r(&m, 4), md_r(&m, 5), md_r(&m, 6));
  md_w(&m, 4, 0x10);
  (void)md_r(&m, 0);
  for (i = 0; i < 4 && loop; ++i) {
    static const uint8_t t[4] = {0x55, 0xAA, 0x00, 0xFF};
    if (!md_wait(&m, 0x20, 50)) { loop = 0; break; }
    md_w(&m, 0, t[i]);
    loop = md_wait(&m, 0x01, 50) && md_r(&m, 0) == t[i];
  }
  printf("loopback inside the chip: %s\n", loop ? "OK" : "no (some modems have none)");
  md_w(&m, 4, 0x03);   /* DTR and RTS */
  Sleep(300);
  puts("modem:");
  ok = md_ask(&m, "AT", 1500);
  if (!ok && !m.bad) ok = md_ask(&m, "AT", 1500);   /* the first one may find it starting up */
  if (ok) { (void)md_ask(&m, "ATI", 1500); (void)md_ask(&m, "ATI3", 1500); }
  md_w(&m, 4, 0);
  if (m.bad) return md_stopped();
  puts(ok ? "RESULT: PASS: the modem answers" : loop ? "RESULT: FAIL: the serial port works, but no modem answers behind it" : "RESULT: FAIL: no answer");
  return ok ? 0 : 1;
}

/* ---- scsi-test (2026-12-26): a SCSI card with an NCR 5380 inside, and what is on its cable ----
   core isa8888_scsi.c: port I/O by hand, no interrupt, no DMA.  It only reads
   from drives, unless `write=<ID>` names one whose test blocks are all zero. */
static int sc_stop(void) {
  puts("RESULT: STOPPED: a card access was refused or slow. Power off at the wall for 30 s before anything else");
  return 3;
}
static void sc_names(uint32_t mask) {
  int i;
  for (i = 0; i < ISA8888_SCSI_LINES; ++i)
    if (mask & (1ul << i)) printf(" %s (pin %d)", isa8888_scsi_line_name(i), isa8888_scsi_line_pin(i));
}
static void sc_text(const uint8_t *p, int n) {
  int i;
  while (n > 0 && (p[n - 1] == ' ' || !p[n - 1])) --n;
  for (i = 0; i < n; ++i) putchar(p[i] >= 32 && p[i] < 127 ? p[i] : '.');
}
static void sc_far(const isa8888_scsi *s) {
  if (s->bsy_for_us) printf("  BSY came %lu us after its ID and went off again %lu us later\n", (unsigned long)s->bsy_after_us, (unsigned long)s->bsy_for_us);
  printf("  it came to: %u message byte%s out, %u command bytes, %lu data bytes, %u status, %u message bytes in\n", s->n_message_out,
         s->n_message_out == 1 ? "" : "s", s->n_command, (unsigned long)s->n_data, s->n_status, s->n_message_in);
}
static uint32_t sc_be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static int ide_rd16(void *c, uint16_t port, uint16_t *v) {
  IT8888_PORT_ACCESS a;
  DWORD r;
  memset(&a, 0, sizeof(a));
  a.Port = port; a.Width = 2;
  if (!ioctl((HANDLE)c, IOCTL_IT8888_PORT_READ, &a, sizeof(a), &a, sizeof(a), &r)) return 1;
  *v = (uint16_t)a.Value;
  return 0;
}
static int ide_wr16(void *c, uint16_t port, uint16_t v) {
  IT8888_PORT_ACCESS a;
  DWORD r;
  memset(&a, 0, sizeof(a));
  a.Port = port; a.Width = 2; a.Value = v;
  return ioctl((HANDLE)c, IOCTL_IT8888_PORT_WRITE, &a, sizeof(a), NULL, 0, &r) ? 0 : 1;
}
static uint16_t sc_wake_at, sc_379_at, sc_isa, sc_host;   /* for the key, 0 = its port is closed */
/* a bus reset is the drive's answer to the next command: take it here.  0 = the drive is ready,
   1 = it is not, -1 = stopped */
static int sc_after_reset(isa8888_scsi *s, int id) {
  static const uint8_t tur[6] = {0}, sense[6] = {3, 0, 0, 0, 18, 0};
  uint8_t st = 0xFF, a[18];
  uint32_t got;
  int k, rc = 1;
  for (k = 0; k < 12; ++k) {
    if ((rc = isa8888_scsi_cmd(s, id, tur, 6, a, 0, &got, &st)) < 0) return -1;
    if (!rc && !st) return 0;
    if (!rc && st == 2 && isa8888_scsi_cmd(s, id, sense, 6, a, 18, &got, &st) < 0) return -1;
    if (k > 1) Sleep(250);
  }
  return 1;
}
/* After a fault in the fast mode: is the chip still there?  A DTC436 that hangs is off the bus until
   it gets its key again.  0 = chip and drive are ready, 1 = not, -1 = stopped */
static int sc_recover(isa8888_scsi *s, int id) {
  const isa8888_scsi old = *s;
  const isa8888_backend *be = s->be;
  int rc = isa8888_scsi_open(s, be, sc_host), woken = 0;
  if (rc == 1 && sc_wake_at) {
    woken = 1;
    if (isa8888_scsi_wake(be, sc_wake_at, sc_379_at, sc_isa, sc_host) < 0) return -1;
    rc = isa8888_scsi_open(s, be, sc_host);
  }
  if (rc < 0) return -1;
  s->parity_bad = old.parity_bad; s->blips = old.blips; s->no_identify = old.no_identify; s->how = old.how; s->no_end = old.no_end;
  if (rc) { puts("    the chip does not answer any more, not after its key either"); return 1; }
  if (isa8888_scsi_reset(s) != 0) return -1;
  rc = sc_after_reset(s, id);
  if (rc < 0) return -1;
  printf("    after that: the chip %s, the drive %s\n", woken ? "was off the bus and is back after its key" : "still answers", rc ? "is NOT ready" : "is ready");
  return rc;
}
/* what the chip said, for a fast transfer that did not end */
static void sc_story(const isa8888_scsi *s) {
  int i;
  printf("    bus before: %02X/%02X; %lu bytes moved; the chip's status:", s->before[0], s->before[1], (unsigned long)s->through);
  for (i = 0; i < s->n_seen; ++i) printf(" %02X x%lu (%lu us)", s->seen[i].v, (unsigned long)s->seen[i].times, (unsigned long)s->seen[i].at_us);
  printf("; bus after: %02X/%d", s->at_fault[0], s->at_fault[1]);
  printf("; then %02X %02X %02X %02X\n", s->after[0], s->after[1], s->after[2], s->after[3]);
}
static const char *sc_fast_name(int fast) {
  return fast == 3 ? "reading and writing" : fast == ISA8888_SCSI_FAST_READ ? "reading" : fast ? "writing" : "none";
}
/* `n` commands for one block each, over the 128 blocks from `lba` that hold `w`: DOS sends many
   small ones, and what goes wrong at the end of a command does not show in a few big ones.
   With `out` it writes them, changing `w`.  0 = all right, 1 = not, -1 = stopped */
static int sc_small_test(isa8888_scsi *s, int id, uint32_t lba, uint8_t *w, int n, int fast, int out) {
  static const uint8_t sense[6] = {3, 0, 0, 0, 18, 0};
  uint8_t c[10] = {0}, st, a[512];
  uint32_t got, i, wrong = 0, faults = 0, refused = 0;   /* refused: the drive said why, and is asked again */
  uint64_t t = su_now_us(NULL);
  int k, rc, said = 0;
  s->unsure = 0;
  for (k = 0; k < n && faults < 20; ++k) {
    const uint32_t at = (uint32_t)(k * 37) & 127u;
    uint8_t *d = w + at * 512u;
    if (out) for (i = 0; i < 512; ++i) d[i] = (uint8_t)(d[i] * 5 + k * 2 + 1);
    c[0] = out ? 0x2A : 0x28;
    c[2] = (uint8_t)((lba + at) >> 24); c[3] = (uint8_t)((lba + at) >> 16); c[4] = (uint8_t)((lba + at) >> 8); c[5] = (uint8_t)(lba + at);
    c[8] = 1;
    st = 0xFF; got = 0;
    s->fast = fast;
    rc = out ? isa8888_scsi_write(s, id, c, 10, d, 512, &got, &st) : isa8888_scsi_cmd(s, id, c, 10, a, 512, &got, &st);
    s->fast = 0;
    if (rc < 0) return -1;
    if (!rc && !st && got == 512) { if (!out) for (i = 0; i < 512; ++i) wrong += a[i] != d[i]; continue; }
    ++faults;
    if (!rc) ++refused;
    if (said++ < 5) printf("    number %d, block %lu: %s after %lu bytes, status %02X, bus %02X/%d\n", k + 1, (unsigned long)(lba + at),
                           rc && s->why ? s->why : rc ? "the drive does not answer" : "refused", (unsigned long)got, st, s->at_fault[0], s->at_fault[1]);
    if (!rc && st == 2) {
      if ((rc = isa8888_scsi_cmd(s, id, sense, 6, a, 18, &got, &st)) < 0) return -1;
      if (!rc && !st && got >= 14 && said < 6) printf("    the drive says: sense %X/%02X/%02X\n", a[2] & 15, a[12], a[13]);
    }
    if (rc) { const unsigned long u = s->unsure; if ((rc = sc_recover(s, id)) != 0) return rc; s->unsure = u; }
    if (out) for (i = 0; i < 512; ++i) d[i] = (uint8_t)((d[i] - k * 2 - 1) * 205);
    --k;                                          /* the same block again, so that `w` is what is there */
  }
  t = su_now_us(NULL) - t;
  printf("  %d small %s, %s: %lu faults, ", k, out ? "writes" : "reads", fast ? "fast" : "by hand", (unsigned long)faults);
  if (!out) printf("%lu wrong bytes, ", (unsigned long)wrong);
  printf("%lu.%lu ms each", (unsigned long)(k ? t / 1000u / (unsigned)k : 0), (unsigned long)(k ? t / 100u / (unsigned)k % 10u : 0));
  if (s->unsure) printf("; %lu looks fell into a change of the bus (%02X, then %02X)", s->unsure, s->looks[0], s->looks[1]);
  putchar('\n');
  if (refused) printf("    %lu times the drive refused and took it when asked again: its own memory (an SD card?), not the bus\n", (unsigned long)refused);
  return faults - refused || wrong || refused > 4;
}
/* one drive: 0 = read well, 1 = not, -1 = stopped.  *fast: 0 = the fast mode was
   tried and does not work, ISA8888_SCSI_FAST_READ = it does */
static int sc_drive_test(isa8888_scsi *s, int id, const uint8_t *inq, int *fast) {
  static uint8_t a[65536], b[65536];
  static const char *const kind[8] = {"disk", "tape", "printer", "processor", "WORM", "CD-ROM", "scanner", "optical disk"};
  static const uint8_t tur[6] = {0}, sense[6] = {3, 0, 0, 0, 18, 0}, cap[10] = {0x25};
  uint8_t rd[10] = {0x28}, st = 0xFF;
  uint32_t got, last, size, n, i, diff = 0;
  uint64_t t;
  int k, rc = 0;
  printf("ID %d: ", id);
  sc_text(inq + 8, 8); putchar(' '); sc_text(inq + 16, 16); putchar(' '); sc_text(inq + 32, 4);
  printf(" (%s%s)\n", (inq[0] & 0x1F) < 8 ? kind[inq[0] & 7] : "other", inq[1] & 0x80 ? ", removable" : "");
  if ((inq[0] & 0x1F) != 0 && (inq[0] & 0x1F) != 5 && (inq[0] & 0x1F) != 7) { puts("  not a disk: nothing read from it"); return 0; }
  /* the first command after a bus reset is answered with "I was reset" */
  for (k = 0; k < 10; ++k) {
    if ((rc = isa8888_scsi_cmd(s, id, tur, 6, a, 0, &got, &st)) != 0 || st == 0) break;
    if ((rc = isa8888_scsi_cmd(s, id, sense, 6, a, 18, &got, &st)) != 0) break;
    if (k) printf("  not ready: sense %X/%02X/%02X\n", a[2] & 15, a[12], a[13]);
    if (k && (a[2] & 15) != 6 && a[12] != 4) return 1;      /* only "reset" and "getting ready" pass */
    Sleep(k ? 500 : 0);
    st = 0xFF;
  }
  if (rc < 0) return -1;
  if (rc || st) { printf("  not ready: %s\n", rc ? (s->why ? s->why : "it left") : "it stays busy"); return 1; }
  rc = isa8888_scsi_cmd(s, id, cap, 10, a, 8, &got, &st);
  if (rc < 0) return -1;
  if (rc || st || got < 8) { printf("  its size: %s\n", rc && s->why ? s->why : "no answer"); return 1; }
  last = sc_be32(a);
  size = sc_be32(a + 4);
  printf("  %lu blocks of %lu bytes = %lu MB\n", (unsigned long)last + 1ul, (unsigned long)size, (unsigned long)(((uint64_t)last + 1u) * size / 1000000u));
  if (size < 256 || size > 4096) { puts("  a block size this test does not know"); return 1; }
  n = (s->no_identify ? 32768u : 65536u) / size;    /* 128 blocks need DB7, which may be the fault */
  if (n > last + 1u && last != 0xFFFFFFFFu) n = last + 1u;
  rd[7] = (uint8_t)(n >> 8); rd[8] = (uint8_t)n;
  for (k = 0; k < 2; ++k) {
    t = su_now_us(NULL);
    rc = isa8888_scsi_cmd(s, id, rd, 10, k ? b : a, n * size, &got, &st);
    t = su_now_us(NULL) - t;
    if (rc < 0) return -1;
    if (rc || st || got != n * size) {
      printf("  reading: %s after %lu bytes, status %02X\n", rc && s->why ? s->why : "stopped", (unsigned long)got, st);
      return 1;
    }
    printf("  read %lu bytes in %lu ms, %lu KB/s\n", (unsigned long)got, (unsigned long)(t / 1000u), (unsigned long)(t ? (uint64_t)got * 1000u / t : 0));
  }
  for (i = 0; i < n * size; ++i) diff += a[i] != b[i];
  for (i = 0; i < n * size && !a[i]; ++i) { }
  printf("  both readings %s; ", diff ? "DIFFER" : "are the same");
  if (diff) printf("%lu bytes differ\n", (unsigned long)diff);
  else puts(i == n * size ? "all zero (an empty disk)" : a[510] == 0x55 && a[511] == 0xAA ? "it starts with a PC boot sector" :
            a[0] == 'E' && a[1] == 'R' ? "it starts with a Macintosh partition map" : "no known start");
  if (diff || n * size < 512) return diff != 0;
  /* once more through the chip's own buffer; if that does not work, the drive is as good as before */
  {
    static const struct { int how; const char *name; } way[4] = {
      {0, "16 bits at a time"}, {ISA8888_SCSI_RESET_FIRST, "16 bits, from its reset"},
      {ISA8888_SCSI_BYTES, "a byte at a time"}, {ISA8888_SCSI_BYTES | ISA8888_SCSI_RESET_FIRST, "a byte, from its reset"} };
    int w;
    uint32_t m;
    *fast = 0;
    for (w = 0; w < 4 && !*fast; ++w)
      for (m = w ? n : 1u; ; m = n) {               /* one block first, then all of them */
        memset(b, 0xA5, sizeof(b));
        rd[7] = (uint8_t)(m >> 8); rd[8] = (uint8_t)m;
        s->how = way[w].how;
        s->fast = m * size >= 512 ? ISA8888_SCSI_FAST_READ : 0;
        t = su_now_us(NULL);
        rc = isa8888_scsi_cmd(s, id, rd, 10, b, m * size, &got, &st);
        t = su_now_us(NULL) - t;
        s->fast = 0;
        if (rc < 0) return -1;
        for (i = 0, diff = 0; i < m * size; ++i) diff += a[i] != b[i];
        printf("  fast reading, %s, %lu block%s: ", way[w].name, (unsigned long)m, m == 1 ? "" : "s");
        if (rc || st || got != m * size) {
          printf("%s, status %02X\n", rc && s->why ? s->why : "stopped", st);
          sc_story(s);
          if ((rc = sc_recover(s, id)) != 0) return rc;
          break;
        }
        printf("%lu KB/s, %s\n", (unsigned long)(t ? (uint64_t)got * 1000u / t : 0), diff ? "but NOT the same bytes" : "the same bytes");
        if (diff) {
          for (i = 0; i < m * size && a[i] == b[i]; ++i) { }
          printf("    %lu bytes differ, the first at %lu: %02X, by hand %02X\n", (unsigned long)diff, (unsigned long)i, b[i], a[i]);
          break;
        }
        if (m == n) { *fast = ISA8888_SCSI_FAST_READ; break; }
      }
    if (!*fast) s->how = 0;
  }
  return size == 512 && n == 128 ? sc_small_test(s, id, 0, a, 500, *fast, 0) : 0;
}
/* 64 KB there or back: 0 = done, 1 = not (said why), -1 = stopped */
static int sc_block64(isa8888_scsi *s, int id, uint32_t lba, uint8_t *in, const uint8_t *out, const char *what) {
  static const uint8_t sense[6] = {3, 0, 0, 0, 18, 0};
  uint8_t c[10] = {0}, st = 0xFF, a[18];
  uint32_t got = 0;
  uint64_t t = su_now_us(NULL);
  int rc;
  c[0] = out ? 0x2A : 0x28;
  c[2] = (uint8_t)(lba >> 24); c[3] = (uint8_t)(lba >> 16); c[4] = (uint8_t)(lba >> 8); c[5] = (uint8_t)lba;
  c[8] = 128;
  rc = out ? isa8888_scsi_write(s, id, c, 10, out, 65536, &got, &st) : isa8888_scsi_cmd(s, id, c, 10, in, 65536, &got, &st);
  t = su_now_us(NULL) - t;
  if (rc < 0) return -1;
  if (rc || st || got != 65536) {
    printf("  %s at block %lu: %s after %lu bytes, status %02X\n", what, (unsigned long)lba, rc && s->why ? s->why : rc ? "the drive does not answer" : "refused", (unsigned long)got, st);
    if (!rc && st == 2) {
      if ((rc = isa8888_scsi_cmd(s, id, sense, 6, a, 18, &got, &st)) < 0) return -1;
      if (!rc && !st && got >= 14) printf("  the drive says: sense %X/%02X/%02X%s\n", a[2] & 15, a[12], a[13], (a[2] & 15) == 7 ? " (write-protected)" : "");
    }
    if (rc == 2) {
      if (s->fast) sc_story(s);
      if (sc_recover(s, id) < 0) return -1;
    }
    return 1;
  }
  printf("  %s 64 KB at block %lu: %lu KB/s\n", what, (unsigned long)lba, (unsigned long)(t ? 65536000ull / t : 0));
  return 0;
}
/* The same two places through the chip's own buffer, both ways, while the pattern `w` is there.
   *fast = what works.  0, or -1 = stopped */
static int sc_fast_test(isa8888_scsi *s, int id, const uint32_t at[2], uint8_t w[2][65536], uint8_t *r, int *fast) {
  uint32_t i, wrong, total = 0, first = 0;
  int k, rc, round, ok = 1;
  for (round = 0; round < 5 && ok; ++round)       /* the first reads what is there, the others write first */
    for (k = 0; k < 2 && ok; ++k) {
      if (round) {
        for (i = 0; i < 65536; ++i) w[k][i] = (uint8_t)(w[k][i] * 5 + round * 2 + 1);
        s->fast = ISA8888_SCSI_FAST_WRITE;
        rc = sc_block64(s, id, at[k], NULL, w[k], "fast writing");
        s->fast = 0;
        if (rc < 0) return -1;
        if (rc) { ok = 0; break; }
      }
      s->fast = *fast & ISA8888_SCSI_FAST_READ;
      rc = sc_block64(s, id, at[k], r, NULL, s->fast ? "fast reading" : "reading back");
      s->fast = 0;
      if (rc < 0) return -1;
      if (rc && !round) { *fast = 0; continue; }
      if (rc) { ok = 0; break; }
      for (i = 0, wrong = 0; i < 65536; ++i)
        if (r[i] != w[k][i]) { if (!wrong++) first = i; }
      if (wrong) printf("  NOT the same: %lu of 65536 bytes, the first at %lu: wrote %02X, read %02X\n", (unsigned long)wrong, (unsigned long)first, w[k][first], r[first]);
      if (!round) { if (wrong) *fast = 0; }
      else { total += wrong; if (wrong) ok = 0; }
    }
  if (ok && !total) { *fast |= ISA8888_SCSI_FAST_WRITE; puts("  fast writing: 512 KB, all the same as written"); }
  return 0;
}
/* Writes 64 KB in two places of a blank disk, reads both back, and puts the zeros back.
   0 = all right, 1 = a fault, 2 = not started: nothing written, -1 = stopped */
static int sc_write_test(isa8888_scsi *s, int id, int *fast) {
  static uint8_t w[2][65536], r[65536];
  static const uint8_t cap[10] = {0x25};
  uint8_t st = 0xFF;
  uint32_t at[2], got, last, i, wrong, first = 0;
  int k, rc, pass, bad = 0;
  if ((rc = isa8888_scsi_cmd(s, id, cap, 10, r, 8, &got, &st)) < 0) return -1;
  last = sc_be32(r);
  if (rc || st || got < 8) { printf("  no write test: the drive does not say its size (%s, status %02X)\n", rc && s->why ? s->why : rc ? "no answer" : "refused", st); return 2; }
  if (sc_be32(r + 4) != 512 || last < 4096 || last == 0xFFFFFFFFu) { puts("  no write test: it needs 512-byte blocks and 2 MB or more"); return 2; }
  at[0] = 2048; at[1] = last - 127u;
  printf("write test on ID %d, blocks %lu-%lu and %lu-%lu:\n", id, (unsigned long)at[0], (unsigned long)at[0] + 127, (unsigned long)at[1], (unsigned long)last);
  for (k = 0; k < 3; ++k) {                       /* block 0 too: a disk in use has something there */
    if ((rc = sc_block64(s, id, k < 2 ? at[k] : 0, r, NULL, "looking at")) != 0) return rc < 0 ? -1 : 2;
    for (i = 0; i < 65536 && !r[i]; ++i) { }
    if (i < 65536) { printf("  not blank: byte %lu there is %02X. Nothing was written\n", (unsigned long)i, r[i]); return 2; }
  }
  for (k = 0; k < 2; ++k)
    for (i = 0; i < 65536; ++i) {
      uint32_t lba = at[k] + i / 512;             /* every block different, so one in the wrong place shows */
      w[k][i] = (uint8_t)(i * 7 + (i >> 8) + lba * 13 + (lba >> 8) * 5 + 1);
    }
  for (pass = 0; pass < 2; ++pass) {              /* the pattern, then the zeros again */
    if (pass) {
      if (!bad && sc_fast_test(s, id, at, w, r, fast) < 0) return -1;
      if (!bad) {                                 /* as DOS writes: a sector here, a sector there */
        if ((rc = sc_small_test(s, id, at[0], w[0], 1000, *fast & ISA8888_SCSI_FAST_WRITE, 1)) < 0) return -1;
        bad |= rc;
        if ((rc = sc_small_test(s, id, at[0], w[0], 1000, *fast & ISA8888_SCSI_FAST_READ, 0)) < 0) return -1;
        bad |= rc;
      }
      memset(w, 0, sizeof(w));
    }
    for (k = 0; k < 2; ++k)
      if ((rc = sc_block64(s, id, at[k], NULL, w[k], pass ? "zeros again," : "writing")) != 0) { if (rc < 0) return -1; bad = 1; }
    for (k = 0; k < 2; ++k) {
      if ((rc = sc_block64(s, id, at[k], r, NULL, "reading back")) != 0) { if (rc < 0) return -1; bad = 1; continue; }
      for (i = 0, wrong = 0; i < 65536; ++i)
        if (r[i] != w[k][i]) { if (!wrong++) first = i; }
      if (wrong) {
        printf("  WRONG: %lu of 65536 bytes, the first at %lu: wrote %02X, read %02X\n", (unsigned long)wrong, (unsigned long)first, w[k][first], r[first]);
        bad = 1;
      } else puts(pass ? "  zero again" : "  the same as written");
    }
  }
  return bad;
}
/* The card's 32 ports.  Returns 1 if something answers in the first 16, 2 in the last 16, or both; -1 = stopped. */
static int sc_look(HANDLE h, uint16_t hp, uint8_t v[32]) {
  int k, busy = 0;
  for (k = 0; k < 32; ++k) {
    if (gb_rd(h, (uint16_t)(hp + k), &v[k]) != 0) return -1;
    if (v[k] != 0xFF) busy |= k < 16 ? 1 : 2;
  }
  return busy;
}
static void sc_bytes(const uint8_t *v) {
  int k;
  for (k = 0; k < 16; ++k) printf(" %02X", v[k]);
}
/* Port 779h is open: the chip goes off, then on again at `port`, or without one at the first of `at`
   that no other card has (`own`: this boot opened 280h for it).  0 = it answers there (sc_host, sc_isa), 1 = it does not, 2 = no free port, -1 = stopped. */
static int sc_place(HANDLE h, const isa8888_backend *be, uint16_t alias, uint16_t port, int own, isa8888_scsi *s) {
  static const uint16_t at[4] = {0x280, 0x340, 0x220, 0x320};
  const uint16_t wake = isa8888_setup_scsi_port(alias), p379 = isa8888_setup_port(alias, 0x379), h340 = isa8888_setup_scsi_base(alias, 0x340);
  uint8_t v[32], was[32], now[32], gus = 0xFF;
  uint16_t p = 0, hp = 0;
  int i, k = 0, rc;
  if (isa8888_scsi_off(be, wake, p379, h340) != 0) return -1;
  for (i = own || port ? 0 : 1; i < (port ? 1 : 4); ++i) {
    p = port ? port : at[i]; hp = isa8888_setup_scsi_base(alias, p);
    if ((k = sc_look(h, hp, v)) < 0) return -1;
    if (p == 0x340 && gb_rd(h, isa8888_setup_port(alias, 0x246), &gus) != 0) return -1;
    if (p == 0x340 && gus != 0xFF) { printf("340h is taken by a GUS: one answers at 240h (246h reads %02X)\n", gus); p = 0; continue; }
    if (!(k & 1)) break;
    printf("%Xh is taken by another card:", p); sc_bytes(v); puts("");
    p = 0;
  }
  if (!p) return 2;
  if (k & 2) { printf("note: something answers at %Xh:", p + 16); sc_bytes(v + 16); puts(p == 0x320 ? "  (a MIDI port? Do not use it in this boot)" : ""); }
  if (sc_look(h, h340, was) < 0) return -1;
  if (isa8888_scsi_wake(be, wake, p379, p, hp) != 0) return -1;
  printf("wake-up sent through 779h (%04X), for port %Xh\n", wake, p);
  if (sc_look(h, hp, v) < 0) return -1;
  printf("card at %Xh (%04X):", p, hp); sc_bytes(v);
  if ((rc = isa8888_scsi_open(s, be, hp)) < 0) { puts(""); return -1; }
  printf(": %s\n", rc ? "no 5380" : s->plain400 ? "a 5380 at +8 (53C400)" : "a 5380 at +0 (53C400A, DTCT-436)");
  if (!rc) {
    printf("     and %Xh:", p + 16); sc_bytes(v + 16); puts("");
    sc_host = hp; sc_isa = p; sc_wake_at = wake; sc_379_at = p379;
    return 0;
  }
  if (p != 0x340) {
    if (sc_look(h, h340, now) < 0) return -1;
    if (memcmp(was, now, 16)) { printf("340h changed with the wake-up:"); sc_bytes(now); puts("\n  The card goes to 340h whatever it is told: its jumpers decide"); }
  }
  return isa8888_scsi_off(be, wake, p379, h340) != 0 ? -1 : 1;
}
static int cmd_scsi_test(HANDLE h, int ac, char **av) {
  static const uint16_t at[2] = {0x340, 0x320};
  static const uint8_t inq[6] = {0x12, 0, 0, 0, 36, 0};
  isa8888_setup_ops o;
  su_ctx x;
  isa8888_backend be;
  isa8888_scsi s;
  isa8888_scsi_lines_report r;
  uint32_t port = 0, alias = 0x8000, got, wrong, on[ISA8888_SCSI_LINES], ln;
  long looks, bad;
  int noisy = 0;
  uint8_t d[36], st, v;
  int i, k, rc = 1, open = 0, found = 0, poor = 0, mute = 0, wid = -1, wrote = -2, usage = 0, fast = -1, f;
  for (i = 2; i < ac; ++i) {
    if (!strncmp(av[i], "write=", 6) && av[i][6] >= '0' && av[i][6] <= '6' && !av[i][7]) wid = av[i][6] - '0';
    else if (port || (port = u32(av[i])) < 0x200 || port > 0x3E0 || (port & 15)) usage = 1;
  }
  if (usage) {
    puts("scsi-test [port] [write=<ID>]   a SCSI card with an NCR 5380 inside (UMAX UDS-IS11, chip DTCT-436): the chip, each line of its\n"
         "  SCSI bus, then every drive on the cable: its name, its size, and 64 KB read twice, then once more in the\n"
         "  chip's fast mode (through its 128-byte buffer).  Works without a drive too.\n"
         "  A UDS-IS11 sleeps after power-on and is woken through port 779h: needs `setup scsi` in this boot.\n"
         "  port: where it is told to answer: 0x280 (no other card's), 0x340 (a GUS's), 0x220 (a Sound Blaster's) or 0x320 (over the MIDI port 330h).\n"
         "  Without it: the first of these that no other card has.\n"
         "  No interrupt, no DMA, and nothing is written to a drive without write=.\n"
         "  write=1: then also writes to the drive with ID 1, only if it is blank there: 64 KB at block 2048 and in its last\n"
         "  128 blocks, reads them back, the same in the fast mode, and writes the zeros again.  Not for a disk with anything on it that you need.\n"
         "  Exit 0 = the card works, and so does each drive found, 1 = a fault, 2 = not started, 3 = a card access failed\n"
         "  (power off at the wall for 30 s)");
    return 2;
  }
  setvbuf(stdout, NULL, _IONBF, 0);
  if (port && port != 0x280 && port != 0x340 && port != 0x320 && port != 0x220) { printf("RESULT: NOT STARTED: not at %lXh; use 0x280, 0x340, 0x220 or 0x320\n", (unsigned long)port); return 2; }
  (void)alias_get(h, &alias);
  memset(&x, 0, sizeof(x)); x.h = h;
  memset(&o, 0, sizeof(o)); o.ctx = &x; o.cfg_read = su_rd;
  if (isa8888_setup_state(&o, (uint16_t)alias, &open) != ISA8888_SETUP_READY) { puts("RESULT: NOT STARTED: run `it8888ctl setup` first"); return 2; }
  if (port == 0x220 && !(open & ISA8888_OPEN_SCSI)) {       /* looking for the chip writes to the port */
    puts("RESULT: NOT STARTED: 0x220 needs `it8888ctl setup scsi` as the first setup after the power was off for 30 s");
    return 2;
  }
  if (port == 0x280 && !(open & ISA8888_OPEN_SCSI_280)) {
    puts("RESULT: NOT STARTED: port 280h is closed in this boot. It needs `it8888ctl setup scsi`, of a tool from 2026-12-30 or later,\n"
         "  as the first setup after the power was off for 30 s");
    return 2;
  }
  memset(&be, 0, sizeof(be));
  be.ctx = h; be.port_read = gb_rd; be.port_write = gb_wr; be.now_us = su_now_us; be.port_read16 = ide_rd16; be.port_write16 = ide_wr16;
  if (open & ISA8888_OPEN_SCSI) {
    if ((rc = sc_place(h, &be, (uint16_t)alias, (uint16_t)port, (open & ISA8888_OPEN_SCSI_280) != 0, &s)) < 0) return sc_stop();
    if (rc == 2) {
      puts(port ? "RESULT: NOT STARTED: another card has that port. Leave the port out to have a free one looked for" :
                  "RESULT: NOT STARTED: no port is free for the SCSI card. Take one of the others out");
      return 2;
    }
  } else for (i = 0; i < (port ? 1 : 2) && rc == 1; ++i) {
    uint16_t p = port ? (uint16_t)port : at[i], hp = isa8888_setup_port((uint16_t)alias, p);
    printf("card at %Xh (%04X):", p, hp);
    for (k = 0; k < 16; ++k) {
      if (gb_rd(h, (uint16_t)(hp + k), &v) != 0) { puts(""); return sc_stop(); }
      printf(" %02X", v);
    }
    rc = isa8888_scsi_open(&s, &be, hp);
    if (rc < 0) { puts(""); return sc_stop(); }
    if (!rc) { sc_host = hp; sc_isa = p; sc_wake_at = 0; sc_379_at = isa8888_setup_port((uint16_t)alias, 0x379); }
    printf(": %s\n", rc ? "no 5380" : s.plain400 ? "a 5380 at +8 (53C400)" : "a 5380 at +0 (53C400A, DTCT-436)");
  }
  if (rc && !(open & ISA8888_OPEN_SCSI)) {
    puts("RESULT: FAIL: no SCSI chip answers. It may be asleep, and port 779h, which wakes it, is closed in this boot.\n"
         "  Power off at the wall for 30 s, then `it8888ctl setup scsi` in place of `setup`, and this test again");
    return 1;
  }
  if (rc) {
    puts("RESULT: FAIL: no SCSI chip answers after its wake-up. Send this output");
    return 1;
  }
  rc = isa8888_scsi_lines(&s, &r);
  if (rc < 0) return sc_stop();
  if (!rc) puts("bus lines: all 17 go on and off, none is joined to another");
  else {
    if (r.idle) { printf("bus lines held on by something:"); sc_names(r.idle); puts(""); }
    if (r.dead) { printf("bus lines that do not go on:"); sc_names(r.dead); puts(""); }
    for (i = 0; i < ISA8888_SCSI_LINES; ++i)
      if (r.with[i]) { printf("bus line %s (pin %d) takes along:", isa8888_scsi_line_name(i), isa8888_scsi_line_pin(i)); sc_names(r.with[i]); puts(""); }
    puts("RESULT: FAIL: the chip answers, but its SCSI bus is not in order. Take the ribbon off and run this again: if it fails the same way,\n"
         "  look at those pins of the header (a solder bridge to the next pin or to ground); if it passes, it is the cable or the drive");
    return 1;
  }
  if (isa8888_scsi_reset(&s) != 0) return sc_stop();
  if ((looks = isa8888_scsi_quiet(&s, 1000, on)) < 0) return sc_stop();
  printf("a quiet second: %ld looks", looks);
  for (i = 0; i < ISA8888_SCSI_LINES; ++i)
    if (on[i]) { printf("%s %s (pin %d) on %lu times", noisy ? "," : ";", isa8888_scsi_line_name(i), isa8888_scsi_line_pin(i), (unsigned long)on[i]); noisy = 1; }
  puts(noisy ? "" : ", every line stayed off");
  if ((bad = isa8888_scsi_patterns(&s, 4000, &ln)) < 0) return sc_stop();
  if (bad) { noisy = 1; printf("4000 bytes on the data lines: %ld came back wrong, on", bad); sc_names(ln); puts(""); }
  else puts("4000 bytes on the data lines: all came back right");
  for (i = 0; i < 7; ++i) {
    rc = isa8888_scsi_cmd(&s, i, inq, 6, d, 36, &got, &st);
    if (rc < 0) return sc_stop();
    if (rc == 1) continue;
    ++found;
    if (rc || st || got < 36) {
      printf("ID %d: something is there, but %s\n", i, rc && s.why ? s.why : "it does not say what it is");
      sc_far(&s);
      if (!rc || s.no_identify) { ++poor; continue; }
      puts("  again, without the identify message:");
      s.no_identify = 1;
      rc = isa8888_scsi_cmd(&s, i, inq, 6, d, 36, &got, &st);
      if (rc < 0) return sc_stop();
      if (rc || st || got < 36) {
        printf("  %s\n", rc == 1 ? "it does not answer at all then" : rc && s.why ? s.why : "it does not say what it is");
        sc_far(&s);
        s.no_identify = 0;
        ++poor;
        continue;
      }
      puts("  that works");
      mute = 1;
    }
    if ((d[0] & 0xE0) == 0x60) { printf("ID %d: a controller with no disk\n", i); continue; }
    f = -1;
    if ((rc = sc_drive_test(&s, i, d, &f)) < 0) return sc_stop();
    if (!rc && i == wid) {
      if ((d[0] & 0x1F) != 0) { puts("  no write test: not a hard disk"); wrote = 2; }
      else if ((wrote = sc_write_test(&s, i, &f)) < 0) { puts("The write test did not finish: its pattern may still be on the disk"); return sc_stop(); }
      if (wrote == 1) rc = 1;
    }
    if (!rc && f >= 0) fast = fast < 0 ? f : fast & f;
    poor += rc;
  }
  if (s.blips) printf("BSY came on for a moment %lu times while nobody answered: spikes, not a drive\n", s.blips);
  wrong = (uint32_t)s.parity_bad;
  if (wrong) printf("%lu bytes had the wrong parity%s\n", (unsigned long)wrong, poor ? "" : " (some drives send none)");
  if (mute) puts("That message is the byte 80h: DB7 (pin 16) alone, with the parity line (pin 18) off. A drive that sees 00h there lets go of the bus.\n"
                 "  So look at pin 16 first: its joint on the header, and the ribbon");
  if (fast > 0) printf("The fast mode goes %s%s%s%s\n", s.how & ISA8888_SCSI_BYTES ? "a byte at a time" : "16 bits at a time",
                       s.how & ISA8888_SCSI_RESET_FIRST ? ", from its reset each time" : "",
                       s.no_end & 1 ? "; this chip does not say \"last byte sent\"" : "", s.no_end & 2 ? "; this chip does not say \"end of DMA\"" : "");
  if (fast >= 0) printf("FAST MODE: %s%s\n", sc_fast_name(fast), wid >= 0 ? "" : fast ? " (writing is tried with write=<ID>)" : "");
  if (mute && !poor) { puts("RESULT: FAIL: the drive can be read, but it does not get the identify message"); return 1; }
  if (!found && (noisy || s.blips)) {
    puts("RESULT: FAIL: no drive answers, and the bus is not quiet. That is the cable, its ground wires, or a drive without power or termination");
    return 1;
  }
  if (!found && wid >= 0) { puts("RESULT: FAIL: the card works, but no drive answers (IDs 0 to 6): nothing was written"); return 1; }
  if (!found) puts("RESULT: PASS: the card works. No drive answers (IDs 0 to 6). If one is connected: its power, its jumpers, the disk image on its card, the ribbon's direction");
  else if (poor) printf("RESULT: FAIL: %d of %d drives had a problem\n", poor, found);
  else if (wid >= 0 && wrote) { printf("RESULT: FAIL: reading works, but nothing was written to ID %d (%s)\n", wid, wrote == 2 ? "see above" : "no such drive"); return 1; }
  else printf("RESULT: PASS: the card works, and %d drive%s%s\n", found, found == 1 ? " too" : "s too", wid >= 0 ? "; writing works" : "");
  return poor ? 1 : 0;
}

/* ---- ide-test (2026-12-26): the IDE port of a sound card, and what is on it ----
   core isa8888_ide.c: port I/O by hand, no interrupt, no DMA; it only reads.  The data port
   takes 16-bit accesses only (driver: IOCTL_IT8888_PORT_READ/WRITE with Width 2). */
static void ide_said(const isa8888_ide *s, const char *what) {
  printf("  %s: %s (status %02X, error %02X)\n", what, s->why ? s->why : "no answer", s->status, s->error);
}
/* 0 = read well, 1 = not, -1 = stopped */
static int ide_same(const uint8_t *a, const uint8_t *b, uint32_t n) {
  uint32_t i, diff = 0;
  for (i = 0; i < n; ++i) diff += a[i] != b[i];
  for (i = 0; i < n && !a[i]; ++i) { }
  if (diff) printf("  both readings DIFFER in %lu bytes\n", (unsigned long)diff);
  else printf("  both readings are the same; %s\n", i == n ? "all zero" : a[510] == 0x55 && a[511] == 0xAA ? "it starts with a PC boot sector" :
              n >= 32768 && !memcmp(a + 1, "CD001", 5) ? "a CD with files (ISO 9660)" : "no known start");
  return diff != 0;
}
static int ide_drive_test(isa8888_ide *s, int unit, const isa8888_ide_drive *d) {
  static uint8_t a[65536], b[65536];
  static const uint8_t tur[12] = {0}, sense[12] = {3, 0, 0, 0, 18}, cap[12] = {0x25};
  uint8_t rd[12] = {0x28};
  uint32_t got = 0, n = 65536;
  uint64_t t;
  int k, rc = 0;
  if (!d->packet) {
    printf("  %lu sectors = %lu MB, by %s\n", (unsigned long)d->sectors, (unsigned long)((uint64_t)d->sectors * 512u / 1000000u), d->lba ? "sector number (LBA)" : "cylinder, head and sector");
    if (d->sectors < 128) { puts("  no size this test can use"); return 1; }
  } else {
    if (d->kind != 5) { puts("  not a CD drive: nothing read from it"); return 0; }
    for (k = 0; k < 40; ++k) {                       /* "I was reset", then a disc that starts to turn */
      if ((rc = isa8888_ide_packet(s, unit, tur, NULL, 0, &got)) <= 0) break;
      if ((rc = isa8888_ide_packet(s, unit, sense, a, 18, &got)) < 0) return -1;
      if (rc || got < 14) { ide_said(s, "asking for its state"); return 1; }
      if (a[12] == 0x3A) { puts("  no disc in it: put a data CD in to read from it"); return 0; }
      if ((a[2] & 15) != 6 && a[12] != 4) { printf("  not ready: sense %X/%02X/%02X\n", a[2] & 15, a[12], a[13]); return 1; }
      Sleep(500);
      rc = 1;
    }
    if (rc < 0) return -1;
    if (rc) { puts("  not ready after 20 s"); return 1; }
    if ((rc = isa8888_ide_packet(s, unit, cap, a, 8, &got)) < 0) return -1;
    if (rc || got < 8) { ide_said(s, "its size"); return 1; }
    printf("  %lu blocks of %lu bytes = %lu MB\n", (unsigned long)sc_be32(a) + 1ul, (unsigned long)sc_be32(a + 4), (unsigned long)(((uint64_t)sc_be32(a) + 1u) * sc_be32(a + 4) / 1000000u));
    if (sc_be32(a + 4) != 2048 || sc_be32(a) < 32) { puts("  not a data CD: nothing read from it"); return 0; }
    rd[5] = 16; rd[8] = 16;                          /* 32 KB from block 16, where an ISO 9660 disc says what it is */
    n = 32768;
  }
  for (k = 0; k < 2; ++k) {
    t = su_now_us(NULL);
    if (d->packet) { rc = isa8888_ide_packet(s, unit, rd, k ? b : a, n, &got); if (!rc && got != n) { s->why = "it stopped early"; rc = 1; } }
    else rc = isa8888_ide_read(s, unit, d, 0, 128, k ? b : a);
    t = su_now_us(NULL) - t;
    if (rc < 0) return -1;
    if (rc) { ide_said(s, "reading"); return 1; }
    printf("  read %lu bytes in %lu ms, %lu KB/s\n", (unsigned long)n, (unsigned long)(t / 1000u), (unsigned long)(t ? (uint64_t)n * 1000u / t : 0));
  }
  return ide_same(a, b, n);
}
/* both drives of an open IDE port.  0 = done, 8 = only 8 data lines, -1 = stopped */
static int ide_units(isa8888_ide *s, int *found, int *poor) {
  isa8888_ide_drive d;
  int i, rc;
  for (i = 0; i < 2; ++i) {
    if ((rc = isa8888_ide_identify(s, i, &d)) < 0) return -1;
    if (rc == ISA8888_IDE_NONE) continue;
    ++*found;
    printf("%s: ", i ? "slave" : "master");
    if (rc == ISA8888_IDE_8BIT) { puts("a drive answers, but only 8 of the 16 data lines arrive (the high byte is the same every time)."); return 8; }
    if (rc) { puts("a drive answers, but does not say what it is"); ide_said(s, "asking it"); ++*poor; continue; }
    printf("%s, firmware %s (%s)\n", d.model[0] ? d.model : "no name", d.firmware, !d.packet ? "hard disk" : d.kind == 5 ? "CD drive" : "ATAPI, not a CD drive");
    if ((rc = ide_drive_test(s, i, &d)) < 0) return -1;
    *poor += rc;
  }
  return 0;
}
static int cmd_ide_test(HANDLE h, int ac, char **av) {
  static isa8888_found f;
  static isa8888_pnp pnp;
  static const uint16_t at[2][2] = {{0x1E8, 0x3EE}, {0x1F0, 0x3F6}};
  isa8888_setup_ops o;
  su_ctx x;
  isa8888_backend be;
  isa8888_ide s;
  uint32_t alias = 0x8000, port = 0;
  uint16_t cmd = 0, ctl = 0;
  int i, rc = ISA8888_IDE_NONE, open = 0, found = 0, poor = 0;
  if (ac > 3 || (ac == 3 && (port = u32(av[2])) != 0x1E8 && port != 0x1F0)) {
    puts("ide-test [0x1E8|0x1F0]   the IDE port of a sound card: switches it on if the card is Plug and Play (at 1E8h, without\n"
         "  an interrupt), then names each drive on it and reads its start twice: a hard disk, or a CD drive with a data CD.\n"
         "  The card must be in a 16-bit slot, or behind a connector with all 16 data lines.  Needs `setup` in this boot, not `setup scsi`.\n"
         "  Nothing is written to a drive.  A card with jumpers: give its port, or both are tried.\n"
         "  Exit 0 = every drive found reads well, 1 = a fault or no drive, 2 = not started, 3 = a card access failed\n"
         "  (power off at the wall for 30 s)");
    return 2;
  }
  setvbuf(stdout, NULL, _IONBF, 0);
  (void)alias_get(h, &alias);
  memset(&x, 0, sizeof(x)); x.h = h;
  memset(&o, 0, sizeof(o)); o.ctx = &x; o.cfg_read = su_rd;
  if (isa8888_setup_state(&o, (uint16_t)alias, &open) != ISA8888_SETUP_READY) { puts("RESULT: NOT STARTED: run `it8888ctl setup` first"); return 2; }
  if (!(open & ISA8888_OPEN_IDE)) {
    printf("RESULT: NOT STARTED: the IDE ports are closed in this boot (it was set up %s).\n"
           "  Power off at the wall for 30 s, then `it8888ctl setup` and this test again\n", open & ISA8888_OPEN_SCSI ? "with `setup scsi`" : "by an older it8888ctl");
    return 2;
  }
  memset(&be, 0, sizeof(be));
  be.ctx = h; be.port_read = gb_rd; be.port_write = gb_wr; be.now_us = su_now_us; be.port_read16 = ide_rd16; be.port_write16 = ide_wr16;
  if (open & ISA8888_OPEN_PNP) {
    if (isa8888_find_cards(&be, (uint16_t)alias, open, &f) != 0 || isa8888_pnp_setup(&be, (uint16_t)alias, &f, &pnp) != 0) return sc_stop();
    for (i = 0; i < pnp.n_parts && !cmd; ++i) {
      isa8888_pnp_part *t = &pnp.part[i];
      uint16_t want[2];
      char id[8];
      if (t->id != 0x41D00600ul && t->compat != 0x41D00600ul) continue;     /* PNP0600: IDE */
      isa8888_pnp_id(t->id, id);
      want[0] = isa8888_setup_port((uint16_t)alias, at[0][0]);
      want[1] = isa8888_setup_port((uint16_t)alias, at[0][1]);
      if (isa8888_pnp_switch_on(&be, (uint16_t)alias, &pnp, t, want, 2) != 0) return sc_stop();
      printf("IDE part %s of \"%s\": %s, ports %Xh and %Xh [registers %04X %04X; wanted %04X %04X]\n", id, pnp.card[t->card].name,
             t->state == ISA8888_PNP_SET ? "switched on now" : t->state == ISA8888_PNP_ON ? "on already" : t->state == ISA8888_PNP_NO_FIT ? "left off" : "it did NOT take the values",
             t->io[0], t->io[1], t->base[0], t->base[1], want[0], want[1]);
      if (t->state == ISA8888_PNP_NO_FIT) {
        puts("RESULT: NOT STARTED: another card answers at 1E8h or 3EEh, so this IDE port stays off. Nothing was written there");
        return 2;
      }
      if (t->state != ISA8888_PNP_SET && t->state != ISA8888_PNP_ON) {
        puts("RESULT: FAIL: the card keeps its IDE port off. Please send this output");
        return 1;
      }
      cmd = isa8888_setup_port((uint16_t)alias, t->io[0]);
      ctl = isa8888_setup_port((uint16_t)alias, t->io[1]);
    }
  }
  if (cmd) {
    if ((rc = isa8888_ide_open(&s, &be, cmd, ctl)) < 0) return sc_stop();
    printf("IDE at %04X: %s\n", cmd, rc ? "no drive answers" : "a drive answers");
  } else {
    puts("no Plug and Play card with an IDE port");
    for (i = 0; i < 2 && rc; ++i) {
      if (port && port != at[i][0]) continue;
      cmd = isa8888_setup_port((uint16_t)alias, at[i][0]);
      ctl = isa8888_setup_port((uint16_t)alias, at[i][1]);
      if ((rc = isa8888_ide_open(&s, &be, cmd, ctl)) < 0) return sc_stop();
      printf("IDE at %Xh (%04X): %s\n", at[i][0], cmd, rc ? "nothing answers" : "a drive answers");
    }
  }
  if (rc) {
    puts("RESULT: FAIL: no drive found. If one is connected: its power, the ribbon's direction, its master or slave jumper");
    return 1;
  }
  if ((rc = ide_units(&s, &found, &poor)) < 0) return sc_stop();
  if (rc) { puts("RESULT: FAIL: the card is in an 8-bit slot, or its connector has only the 8-bit part. IDE needs all 16 data lines"); return 1; }
  if (!found) { puts("RESULT: FAIL: something answers, but no drive says what it is"); return 1; }
  if (poor) printf("RESULT: FAIL: %d of %d drives had a problem\n", poor, found);
  else printf("RESULT: PASS: 16-bit port access works, and %d drive%s\n", found, found == 1 ? " too" : "s too");
  return poor ? 1 : 0;
}

/* ---- io-test (2026-12-27): what is on a multi-I/O card ----
   core isa8888_multi.c and isa8888_ide.c, at the standard ports; it does not ask which chip it is. */
static int cmd_io_test(HANDLE h, int ac, char **av) {
  static isa8888_found f;
  static const uint16_t com[4] = {0x3F8, 0x2F8, 0x3E8, 0x2E8}, lpt[3] = {0x378, 0x278, 0x3BC};
  isa8888_setup_ops o;
  su_ctx x;
  isa8888_backend be;
  isa8888_ide ide;
  isa8888_uart u;
  isa8888_lpt l;
  isa8888_game g;
  uint32_t alias = 0x8000;
  int i, rc, open = 0, n = 0, poor = 0, drives = 0, eight = 0;
  (void)av;
  if (ac > 2) {
    puts("io-test   a multi-I/O card, whatever its chip: serial ports (3F8h, 2F8h, 3E8h, 2E8h), parallel ports (378h, 278h, 3BCh),\n"
         "  game port (201h), IDE (1F0h, reads the drives on it) and whether a floppy controller answers (3F0h).\n"
         "  The serial test goes round inside the chip and the printer gets no strobe: devices may stay connected.\n"
         "  Needs `setup` in this boot.  Sound cards and modems have some of these ports too, and show up here.\n"
         "  Exit 0 = every part found works, 1 = a fault or nothing found, 2 = not started, 3 = a card access failed\n"
         "  (power off at the wall for 30 s)");
    return 2;
  }
  setvbuf(stdout, NULL, _IONBF, 0);
  (void)alias_get(h, &alias);
  memset(&x, 0, sizeof(x)); x.h = h;
  memset(&o, 0, sizeof(o)); o.ctx = &x; o.cfg_read = su_rd;
  if (isa8888_setup_state(&o, (uint16_t)alias, &open) != ISA8888_SETUP_READY) { puts("RESULT: NOT STARTED: run `it8888ctl setup` first"); return 2; }
  memset(&be, 0, sizeof(be));
  be.ctx = h; be.port_read = gb_rd; be.port_write = gb_wr; be.now_us = su_now_us; be.port_read16 = ide_rd16; be.port_write16 = ide_wr16;
  if (isa8888_find_cards(&be, (uint16_t)alias, open, &f) != 0) return sc_stop();
  for (i = 0; i < 4; ++i) {
    int bad;
    if ((open & ISA8888_OPEN_NO_280) && (com[i] & 0x380) == 0x280) { printf("serial port at %Xh: not looked for, 280h-2FFh are closed in this boot\n", com[i]); continue; }
    if (com[i] == 0x2E8 && f.video) { puts("serial port at 2E8h: not looked for next to a video card, which may use it"); continue; }
    if ((rc = isa8888_uart_test(&be, isa8888_setup_port((uint16_t)alias, com[i]), &u)) < 0) return sc_stop();
    if (rc) { printf("serial port at %Xh: none\n", com[i]); continue; }
    ++n;
    bad = u.lines_bad || u.wrong || u.byte_us < 940 || u.byte_us > 1250;
    printf("serial port at %Xh: %s, %u of %u bytes came back round the loop, modem lines %s, a byte at 9600 bit/s takes %lu us%s: %s\n", com[i],
           isa8888_uart_name(u.kind), u.sent - u.wrong, u.sent, u.lines_bad ? "WRONG" : "right", (unsigned long)u.byte_us,
           u.byte_us && (u.byte_us < 940 || u.byte_us > 1250) ? " (1042 is right)" : "", bad ? "FAULT" : "good");
    poor += bad;
  }
  for (i = 0; i < 3; ++i) {
    if (lpt[i] == 0x3BC && f.video) { puts("parallel port at 3BCh: not looked for next to a video card, which may use it"); continue; }
    if ((rc = isa8888_lpt_test(&be, isa8888_setup_port((uint16_t)alias, lpt[i]), &l)) < 0) return sc_stop();
    if (rc) { printf("parallel port at %Xh: none\n", lpt[i]); continue; }
    ++n;
    printf("parallel port at %Xh: %u of 256 data values came back, %s, status %02X: %s\n", lpt[i], 256u - l.wrong, l.bidir ? "works both ways" : "output only", l.status, l.wrong ? "FAULT" : "good");
    poor += l.wrong != 0;
  }
  if ((rc = isa8888_game_test(&be, isa8888_setup_port((uint16_t)alias, 0x201), &g)) < 0) return sc_stop();
  if (rc) printf("game port at 201h: no joystick answers (%02X, then %02X). Without a joystick the port cannot be told from none\n", g.before, g.after);
  else {
    ++n;
    printf("game port at 201h: a joystick answers, axes");
    for (i = 0; i < 4; ++i) if (g.us[i]) printf(" %d: %lu us", i + 1, (unsigned long)g.us[i]);
    printf(", buttons down:%s%s%s%s%s: good\n", g.before & 0x10 ? "" : " 1", g.before & 0x20 ? "" : " 2", g.before & 0x40 ? "" : " 3", g.before & 0x80 ? "" : " 4",
           (g.before & 0xF0) == 0xF0 ? " none" : "");
  }
  if (!(open & ISA8888_OPEN_IDE)) puts("IDE at 1F0h: not looked for, its ports are closed in this boot (`setup scsi`, or an older it8888ctl)");
  else {
    if ((rc = isa8888_ide_open(&ide, &be, isa8888_setup_port((uint16_t)alias, 0x1F0), isa8888_setup_port((uint16_t)alias, 0x3F6))) < 0) return sc_stop();
    printf("IDE at 1F0h: %s\n", rc ? "no drive answers. Without a drive the port cannot be told from none" : "a drive answers");
    if (!rc) {
      if ((rc = ide_units(&ide, &drives, &poor)) < 0) return sc_stop();
      eight = rc == 8;
      ++n;
      if (eight) puts("  IDE needs a 16-bit slot; the other ports do not");
    }
  }
  if (f.fdc) { ++n; printf("floppy controller at 3F0h: answers (status %02X). To test it with a drive: regress.ps1 -Card fdc\n", f.fdc_msr); }
  else puts("floppy controller at 3F0h: none");
  if (!n) { puts("RESULT: FAIL: nothing found. Are the card's parts enabled by its jumpers, at the usual addresses?"); return 1; }
  if (poor) printf("RESULT: FAIL: %d part%s of %d found had a fault\n", poor, poor == 1 ? "" : "s", n);
  else if (eight) puts("RESULT: PASS, but the IDE drive could not be read: only 8 data lines arrive");
  else printf("RESULT: PASS: %d part%s found, all good\n", n, n == 1 ? "" : "s");
  return poor ? 1 : 0;
}

/* ---- pgus-test, pgus-set (2026-12-27): the PicoGUS besides GUS and Sound Blaster ----
   core isa8888_pgus.c: port I/O by hand, no interrupt, no DMA. */
static const struct { const char *name, *what; unsigned bit; const char *modes; } PGT[] = {
  {"midi", "MIDI (MPU-401)", ISA8888_PGUS_MPU, "every mode"},
  {"tandy", "Tandy sound", ISA8888_PGUS_TANDY, "psg"},
  {"cms", "CMS / Game Blaster", ISA8888_PGUS_CMS, "psg"},
  {"adlib", "AdLib", ISA8888_PGUS_OPL, "adlib or sb"},
  {"cd", "CD-ROM drive", ISA8888_PGUS_CD, "usb or sb"},
  {"joy", "joystick", ISA8888_PGUS_JOY, "every mode"},
  {"mouse", "serial mouse", ISA8888_PGUS_MOUSE, "usb, psg or adlib"}};
#define PGT_N (int)(sizeof(PGT) / sizeof(PGT[0]))
typedef struct pgt { isa8888_backend be; uint16_t alias, ctrl; isa8888_found f; unsigned mode; } pgt;   /* ctrl 0 = the control port is closed: only MIDI */
#define PGT_FAULT 1
#define PGT_ABSENT 2
static uint16_t pgt_port(const pgt *t, uint16_t p) { return isa8888_setup_port(t->alias, p); }
/* 0 = a PicoGUS is there; else the exit code.  midi: only MIDI is wanted, which
   works with the control port closed, too (`setup scsi`). */
static int pgt_begin(HANDLE h, pgt *t, su_ctx *x, int midi) {
  isa8888_setup_ops o;
  uint32_t alias = 0x8000;
  int open = 0;
  setvbuf(stdout, NULL, _IONBF, 0);
  (void)alias_get(h, &alias);
  memset(t, 0, sizeof(*t));
  memset(x, 0, sizeof(*x)); x->h = h;
  memset(&o, 0, sizeof(o)); o.ctx = x; o.cfg_read = su_rd;
  if (isa8888_setup_state(&o, (uint16_t)alias, &open) != ISA8888_SETUP_READY) { puts("RESULT: NOT STARTED: run `it8888ctl setup` first"); return 2; }
  t->alias = (uint16_t)alias;
  t->be.ctx = h; t->be.port_read = gb_rd; t->be.port_write = gb_wr; t->be.now_us = su_now_us;
  if (!(open & ISA8888_OPEN_PGUS)) {
    uint8_t v;
    int k;
    if (!midi) { puts("RESULT: NOT STARTED: the PicoGUS control port is closed in this boot (`setup scsi`, or an older it8888ctl). Only `pgus-test midi` works"); return 2; }
    /* MIDI has two ports.  More than that is the SCSI card at 320h, and a reset must not go to its registers */
    for (k = 2; k < 16; ++k) {
      if (gb_rd(h, pgt_port(t, (uint16_t)(0x330 + k)), &v) != 0) return sc_stop();
      if (v == 0xFF) continue;
      printf("RESULT: NOT STARTED: %Xh answers, too (%02X), so this is not only MIDI: the SCSI card at 320h? Move it: `scsi-test 0x280`\n", 0x330 + k, v);
      return 2;
    }
    t->mode = ISA8888_PGUS_MODE_GUS;
    puts("PicoGUS: its control port is closed in this boot, so its mode is not known");
    return 0;
  }
  t->ctrl = isa8888_setup_port(t->alias, 0x1D0);
  if (isa8888_find_cards(&t->be, t->alias, open, &t->f) != 0) return sc_stop();
  if (!t->f.pgus) { puts("RESULT: FAIL: no PicoGUS answers"); return 1; }
  t->mode = isa8888_pgus_mode_now(t->f.pgus_fw, t->f.pgus_mode);
  printf("PicoGUS: %s, %s mode\n", t->f.pgus_fw, isa8888_pgus_mode_name(t->mode));
  return 0;
}
static int pgt_midi(pgt *t) {
  static const uint8_t note[5] = {60, 64, 67, 72, 60}, prog[2] = {0xC0, 0};
  isa8888_mpu m;
  uint16_t p = 0x330;
  uint8_t b[3];
  int rc, i;
  if (t->ctrl && isa8888_pgus_get(&t->be, t->ctrl, ISA8888_PGUS_SET_MPUPORT, &p) != 0) return -1;
  if (!p) { puts("  switched off in the card (`pgus-set midi=330` switches it on)"); return PGT_ABSENT; }
  if (!t->ctrl) {
    if (t->be.port_read(t->be.ctx, pgt_port(t, 0x331), &b[0]) != 0) return -1;
    if (b[0] == 0xFF) { puts("  nothing answers at 330h"); return PGT_ABSENT; }
  }
  if ((rc = isa8888_mpu_open(&t->be, pgt_port(t, p), &m)) < 0) return -1;
  if (rc) { printf("  port %Xh: no answer to a reset: FAULT\n", p); return PGT_FAULT; }
  printf("  port %Xh: answers", p);
  if (m.smart) printf(", version %X.%X, tempo %u, intelligent mode there", m.version >> 4, m.version & 15, m.tempo);
  puts(", UART mode on");
  puts("  playing C E G C on MIDI channel 1 (to hear it, a synthesizer on its MIDI jack)");
  rc = isa8888_mpu_send(&t->be, pgt_port(t, p), prog, 2);
  for (i = 0; i < 4 && !rc; ++i) {
    b[0] = 0x90; b[1] = note[i]; b[2] = 100;
    rc = isa8888_mpu_send(&t->be, pgt_port(t, p), b, 3);
    Sleep(400);
    b[2] = 0;
    if (!rc) rc = isa8888_mpu_send(&t->be, pgt_port(t, p), b, 3);
  }
  if (rc < 0 || isa8888_mpu_close(&t->be, pgt_port(t, p)) < 0) return -1;
  if (rc) { puts("  it stopped taking notes: FAULT"); return PGT_FAULT; }
  puts("  every byte taken: good");
  return 0;
}
static int pgt_tones(pgt *t, int which) {
  static const unsigned hz[4] = {262, 330, 392, 523};
  static const uint8_t set[3] = {ISA8888_PGUS_SET_TANDYPORT, ISA8888_PGUS_SET_CMSPORT, ISA8888_PGUS_SET_OPLPORT};
  static const char *const say[3] = {"", " (left, right, left, right)", ""};
  uint16_t p, host;
  int i, rc = 0;
  if (isa8888_pgus_get(&t->be, t->ctrl, set[which], &p) != 0) return -1;
  if (!p) { puts("  switched off in the card"); return PGT_ABSENT; }
  host = pgt_port(t, p);
  if (which == 1) rc = isa8888_cms_find(&t->be, host);
  if (which == 2) rc = isa8888_opl_find(&t->be, host);
  if (rc < 0) return -1;
  if (rc) { printf("  port %Xh: %s: FAULT\n", p, which == 1 ? "its detection register does not keep a value" : "its timers do not run"); return PGT_FAULT; }
  printf("  port %Xh%s: playing C E G C%s\n", p, which ? ": answers" : " (this chip cannot be read)", say[which]);
  for (i = 0; i < 4 && !rc; ++i) {
    if (which == 0) rc = isa8888_tandy_tone(&t->be, host, t->ctrl, i % 3, hz[i]);
    if (which == 1) rc = isa8888_cms_tone(&t->be, host, (i & 1) + (i & 2) * 3, hz[i]);
    if (which == 2) rc = isa8888_opl_tone(&t->be, host, hz[i]);
    Sleep(400);
    if (rc) break;
    if (which == 0) rc = isa8888_tandy_tone(&t->be, host, t->ctrl, i % 3, 0);
    if (which == 1) rc = isa8888_cms_tone(&t->be, host, (i & 1) + (i & 2) * 3, 0);
    if (which == 2) rc = isa8888_opl_tone(&t->be, host, 0);
  }
  return rc ? -1 : 0;
}
static int pgt_joy(pgt *t, int secs) {
  isa8888_game g;
  uint32_t lo[4], hi[4];
  uint8_t was, down = 0;
  uint64_t end;
  int i, rc, n = 0, part = 0;
  if (isa8888_pgus_get8(&t->be, t->ctrl, ISA8888_PGUS_SET_JOY, &was) != 0) return -1;
  if (was != 1 && isa8888_pgus_set8(&t->be, t->ctrl, ISA8888_PGUS_SET_JOY, 1) != 0) return -1;
  Sleep(50);
  if ((rc = isa8888_game_test(&t->be, pgt_port(t, 0x201), &g)) < 0) return -1;
  if (rc) puts("  no gamepad reports. The PicoGUS takes Xbox-type and DualShock 4 gamepads in its USB socket");
  else {
    for (i = 0; i < 4; ++i) lo[i] = hi[i] = g.us[i];
    printf("  a gamepad answers. Move both sticks all the way round and press A, B, X and Y: %d seconds\n", secs);
    end = su_now_us(NULL) + (uint64_t)secs * 1000000u;
    while (su_now_us(NULL) < end) {
      if (isa8888_game_test(&t->be, pgt_port(t, 0x201), &g) < 0) return -1;
      for (i = 0; i < 4; ++i) { if (g.us[i] && g.us[i] < lo[i]) lo[i] = g.us[i]; if (g.us[i] > hi[i]) hi[i] = g.us[i]; }
      down |= (uint8_t)(~g.before >> 4 & 15);
      Sleep(20);
    }
    for (i = 0; i < 4; ++i) { printf("  axis %d: %lu to %lu us%s\n", i + 1, (unsigned long)lo[i], (unsigned long)hi[i], hi[i] > lo[i] + 400 ? "" : " (did not move)"); n += hi[i] > lo[i] + 400; }
    printf("  buttons seen:%s%s%s%s%s\n", down & 1 ? " 1" : "", down & 2 ? " 2" : "", down & 4 ? " 3" : "", down & 8 ? " 4" : "", down ? "" : " none");
    if (n == 4 && down == 15) puts("  4 of 4 axes moved, 4 of 4 buttons: good");
    else { printf("  %d of 4 axes moved, %d of 4 buttons: it answers, but that is not all of it. Run it again and move everything\n", n, (down & 1) + (down >> 1 & 1) + (down >> 2 & 1) + (down >> 3)); part = 1; }
  }
  if (was != 1 && isa8888_pgus_set8(&t->be, t->ctrl, ISA8888_PGUS_SET_JOY, 0) != 0) return -1;
  return rc || part ? PGT_ABSENT : 0;
}
static int pgt_mouse(pgt *t, int secs) {
  static const uint16_t com[2] = {0x3F8, 0x2F8};
  isa8888_mouse m;
  isa8888_uart u;
  uint16_t was, p = 0;
  uint64_t end;
  int i, rc;
  if (isa8888_pgus_get(&t->be, t->ctrl, ISA8888_PGUS_SET_MOUSEPORT, &was) != 0) return -1;
  if (was) p = was;
  for (i = 0; i < 2 && !p; ++i) {          /* a COM port that no other card has */
    if ((rc = isa8888_uart_test(&t->be, pgt_port(t, com[i]), &u)) < 0) return -1;
    if (rc) p = com[i];
  }
  if (!p) { puts("  other cards have COM1 and COM2: not tested"); return PGT_ABSENT; }
  if (!was && isa8888_pgus_set(&t->be, t->ctrl, ISA8888_PGUS_SET_MOUSEPORT, p) != 0) return -1;
  if ((rc = isa8888_mouse_open(&t->be, pgt_port(t, p), &m)) < 0) return -1;
  if (rc) printf("  port %Xh: it does not say that it is a mouse: FAULT\n", p);
  else {
    printf("  port %Xh: says \"%s\", a serial mouse. Move the USB mouse and click: %d seconds\n", p, m.id, secs);
    end = su_now_us(NULL) + (uint64_t)secs * 1000000u;
    while (su_now_us(NULL) < end)
      if (isa8888_mouse_poll(&t->be, pgt_port(t, p), &m) < 0) return -1;
    if (m.packets) printf("  %u messages, moved %ld across and %ld down, buttons:%s%s%s: good\n", m.packets, m.x, m.y, m.buttons & 2 ? " left" : "", m.buttons & 1 ? " right" : "", m.buttons ? "" : " none");
    else puts("  no movement came: no USB mouse in its socket?");
  }
  if (isa8888_mouse_close(&t->be, pgt_port(t, p)) < 0) return -1;
  if (!was && isa8888_pgus_set(&t->be, t->ctrl, ISA8888_PGUS_SET_MOUSEPORT, 0) != 0) return -1;
  return rc ? PGT_FAULT : m.packets ? 0 : PGT_ABSENT;
}
/* a text setting of the card */
static int pgt_text(pgt *t, uint8_t cmd, char *s, int size) {
  uint8_t v = 0;
  int n = 0;
  if (isa8888_pgus_select(&t->be, t->ctrl, cmd) != 0) return -1;
  while (n < size - 1) {
    if (t->be.port_read(t->be.ctx, (uint16_t)(t->ctrl + 2u), &v) != 0) return -1;
    if (!v || v == 0xFF) break;
    s[n++] = (char)(v >= 32 && v < 127 ? v : '?');
  }
  s[n] = 0;
  return 0;
}
static int pgt_cd(pgt *t) {
  static uint8_t a[64 * 2048], b[64 * 2048];
  char ver[13], name[128];
  uint16_t p, host;
  uint8_t st = 0, first, last;
  uint32_t total = 0, n, i, bad = 0;
  uint64_t t0;
  int rc, k;
  if (isa8888_pgus_get(&t->be, t->ctrl, ISA8888_PGUS_SET_CDPORT, &p) != 0) return -1;
  if (!p) { puts("  switched off in the card (`pgus-set cd=250` switches it on)"); return PGT_ABSENT; }
  host = pgt_port(t, p);
  if ((rc = isa8888_mke_open(&t->be, host, ver)) < 0) return -1;
  if (rc) { printf("  port %Xh: no drive answers: FAULT\n", p); return PGT_FAULT; }
  printf("  port %Xh: a Panasonic drive answers, %s\n", p, ver);
  for (k = 0; k < 20; ++k) {               /* the USB stick needs a few seconds after a start */
    if ((rc = isa8888_mke_status(&t->be, host, &st)) < 0) return -1;
    if (rc || (st & ISA8888_MKE_DISC)) break;
    Sleep(250);
  }
  if (rc) { puts("  it stopped answering: FAULT"); return PGT_FAULT; }
  if (!(st & ISA8888_MKE_DISC)) { puts("  no disc image. Put an .iso file on a FAT32 USB stick, in its top folder, and the stick into the PicoGUS's USB socket"); return PGT_ABSENT; }
  if (pgt_text(t, 0x65, name, sizeof(name)) != 0) return -1;
  if ((rc = isa8888_mke_info(&t->be, host, &first, &last, &total)) < 0) return -1;
  if (rc) { puts("  it does not say what is on the disc: FAULT"); return PGT_FAULT; }
  printf("  disc image \"%s\": tracks %u to %u, %lu sectors = %lu MB\n", name, first, last, (unsigned long)total, (unsigned long)(total / 512u));
  n = total > 16u + 64u ? 64u : total > 17u ? total - 17u : 1u;
  for (k = 0; k < 2; ++k) {
    t0 = su_now_us(NULL);
    if ((rc = isa8888_mke_read(&t->be, host, 16, n, k ? b : a)) < 0) return -1;
    if (rc) { puts("  a read did not finish: FAULT"); return PGT_FAULT; }
    t0 = su_now_us(NULL) - t0;
    printf("  read %lu bytes in %lu ms, %lu KB/s\n", (unsigned long)(n * 2048u), (unsigned long)(t0 / 1000u), (unsigned long)((uint64_t)n * 2048u * 1000000u / 1024u / (t0 ? t0 : 1u)));
  }
  for (i = 0; i < n * 2048u; ++i) bad += a[i] != b[i];
  if (bad) { printf("  the two readings differ in %lu bytes: FAULT\n", (unsigned long)bad); return PGT_FAULT; }
  if (!memcmp(a + 1, "CD001", 5)) { printf("  both readings are the same; a data CD, its name: "); sc_text(a + 40, 32); puts(""); }
  else puts("  both readings are the same; not a data CD");
  return 0;
}
static int cmd_pgus_test(HANDLE h, int ac, char **av) {
  static pgt t;
  su_ctx x;
  unsigned ask = 0, has, seen = 0;
  int i, k, rc, secs = 10, good = 0, poor = 0, none = 0;
  for (i = 2; i < ac; ++i) {
    for (k = 0; k < PGT_N; ++k) if (!strcmp(av[i], PGT[k].name)) { ask |= PGT[k].bit; break; }
    if (k < PGT_N) continue;
    if (!strncmp(av[i], "seconds=", 8) && (secs = atoi(av[i] + 8)) > 0 && secs <= 300) continue;
    puts("pgus-test [midi] [tandy] [cms] [adlib] [cd] [joy] [mouse] [seconds=N]\n"
         "  what a PicoGUS has besides GUS and Sound Blaster.  With no name: all that its mode has.  The modes, switched with\n"
         "  software\\testbed\\picogus_mode.ps1 while the PC runs:\n"
         "    midi  MIDI, joystick                          psg  Tandy, CMS, MIDI, joystick, mouse\n"
         "    adlib AdLib, MIDI, joystick, mouse            usb  CD-ROM, MIDI, joystick, mouse\n"
         "    sb    also AdLib, CD-ROM, MIDI, joystick      gus  also MIDI, joystick\n"
         "  Joystick, mouse and the CD's memory stick go into the PicoGUS's own USB socket.  seconds= is the time to move them (10).\n"
         "  Needs `setup` in this boot (`setup scsi` is enough for midi alone).  A setting it changes gets its old value back.\n"
         "  Exit 0 = all found parts work, 1 = a fault, or a named part is not there, 2 = not started, 3 = a card access failed\n"
         "  (power off at the wall for 30 s)");
    return 2;
  }
  if ((rc = pgt_begin(h, &t, &x, ask == ISA8888_PGUS_MPU)) != 0) return rc;
  has = isa8888_pgus_has(t.mode);
  for (k = 0; k < PGT_N; ++k) {
    if (ask ? !(ask & PGT[k].bit) : !(has & PGT[k].bit)) continue;
    printf("%s:\n", PGT[k].what);
    if (!(has & PGT[k].bit)) { printf("  not in this mode; it is in: %s\n", PGT[k].modes); ++none; continue; }
    if (t.f.sb && t.mode != ISA8888_PGUS_MODE_SB && (PGT[k].bit & (ISA8888_PGUS_CMS | ISA8888_PGUS_OPL))) {
      puts("  not tested: the Sound Blaster next to it has the same ports"); ++none; continue;
    }
    switch (PGT[k].bit) {
    case ISA8888_PGUS_MPU:
      if (t.f.sb && t.mode != ISA8888_PGUS_MODE_SB) puts("  note: there is a Sound Blaster, too. If its MIDI is on, it is at the same port and may answer");
      rc = pgt_midi(&t); break;
    case ISA8888_PGUS_TANDY: rc = pgt_tones(&t, 0); break;
    case ISA8888_PGUS_CMS: rc = pgt_tones(&t, 1); break;
    case ISA8888_PGUS_OPL: rc = pgt_tones(&t, 2); break;
    case ISA8888_PGUS_CD: rc = pgt_cd(&t); break;
    case ISA8888_PGUS_JOY: rc = pgt_joy(&t, secs); break;
    default: rc = pgt_mouse(&t, secs); break;
    }
    if (rc < 0 || su_stopped(&x)) return sc_stop();
    if (rc == PGT_FAULT) ++poor; else if (rc == PGT_ABSENT) ++none; else { ++good; seen |= PGT[k].bit; }
  }
  if (poor) printf("RESULT: FAIL: %d fault%s, %d good, %d not tested\n", poor, poor == 1 ? "" : "s", good, none);
  else if ((ask && none) || !good) printf("RESULT: NOT COMPLETE: %d good, %d not tested (see above)\n", good, none);
  else printf("RESULT: PASS: %d good%s%s\n", good, none ? ", the rest not tested (see above)" : "",
              seen & (ISA8888_PGUS_TANDY | ISA8888_PGUS_CMS | ISA8888_PGUS_OPL) ? ". Only you can tell whether the notes sounded right" : "");
  return poor || (ask && none) || !good ? 1 : 0;
}
static int cmd_pgus_set(HANDLE h, int ac, char **av) {
  static const struct { const char *name; uint8_t cmd; int bits; } s[] = {
    {"joy", ISA8888_PGUS_SET_JOY, 8}, {"midi", ISA8888_PGUS_SET_MPUPORT, 16}, {"mouse", ISA8888_PGUS_SET_MOUSEPORT, 16}, {"cd", ISA8888_PGUS_SET_CDPORT, 16},
    {"cms", ISA8888_PGUS_SET_CMSPORT, 16}, {"tandy", ISA8888_PGUS_SET_TANDYPORT, 16}, {"adlib", ISA8888_PGUS_SET_OPLPORT, 16}, {"image", 0x64, 8}};
  static pgt t;
  su_ctx x;
  int i, k, rc, save = 0, wrong = 0, n = (int)(sizeof(s) / sizeof(s[0]));
  unsigned long v[8];
  int have[8] = {0};
  for (i = 2; i < ac; ++i) {
    char *e = strchr(av[i], '=');
    if (!strcmp(av[i], "save")) { save = 1; continue; }
    for (k = 0; k < n && e; ++k) if ((size_t)(e - av[i]) == strlen(s[k].name) && !strncmp(av[i], s[k].name, (size_t)(e - av[i]))) break;
    if (e && k < n) {
      v[k] = strtoul(e + 1, &e, s[k].bits == 16 ? 16 : 10);
      if (!*e && v[k] <= (s[k].bits == 16 ? 0x3FFul : k ? 100ul : 1ul)) { have[k] = 1; continue; }
    }
    wrong = 1;
  }
  if (wrong) {
    puts("pgus-set [joy=0|1] [midi=330] [mouse=3F8] [cd=250] [cms=220] [tandy=2C0] [adlib=388] [image=N] [save]\n"
         "  settings of a PicoGUS; with none it shows them.  Ports are ISA ports in hex, 0 = off.  image=N loads the Nth disc image of\n"
         "  its USB stick, by name, 0 = none.  They hold until the card starts again, or for good with `save`.");
    return 2;
  }
  if ((rc = pgt_begin(h, &t, &x, 0)) != 0) return rc;
  for (k = 0; k < n; ++k)
    if (have[k] && (s[k].bits == 16 ? isa8888_pgus_set(&t.be, t.ctrl, s[k].cmd, (uint16_t)v[k]) : isa8888_pgus_set8(&t.be, t.ctrl, s[k].cmd, (uint8_t)v[k])) != 0) return sc_stop();
  if (have[7]) Sleep(1500);
  for (k = 0; k < n; ++k) {
    uint16_t w = 0; uint8_t c = 0;
    if (k == 7 && !(isa8888_pgus_has(t.mode) & ISA8888_PGUS_CD)) { if (have[k]) { puts("image: this mode has no CD-ROM drive"); wrong = 1; } continue; }
    if ((s[k].bits == 16 ? isa8888_pgus_get(&t.be, t.ctrl, s[k].cmd, &w) : isa8888_pgus_get8(&t.be, t.ctrl, s[k].cmd, &c)) != 0) return sc_stop();
    if (s[k].bits == 16) printf(w ? "%s: %Xh" : "%s: off", s[k].name, w); else { printf("%s: %u", s[k].name, c); w = c; }
    if (have[k] && w != v[k]) { printf(", NOT the wanted %lX", v[k]); wrong = 1; }
    puts("");
  }
  if (save && !wrong) {
    if (isa8888_pgus_select(&t.be, t.ctrl, 0xE1) != 0 || t.be.port_write(t.be.ctx, (uint16_t)(t.ctrl + 2u), 0xFF) != 0) return sc_stop();
    Sleep(2000);                             /* it writes its flash */
    { uint8_t c; if (t.be.port_read(t.be.ctx, t.ctrl, &c) != 0) return sc_stop(); }
    puts("saved in the card");
  }
  puts(wrong ? "RESULT: FAIL: a setting was not taken" : "RESULT: OK");
  return wrong;
}

/* ---- modem-sound (2026-12-26): the speaker and microphone jacks of a voice modem ----
   Voice mode (IS-101) as in the CL-MD56XX Programmer's Guide v0.7, chapter 6: the samples go
   through the serial port, between CONNECT and <DLE><ETX>; no DMA.  It uses +VLS=0, 4 (speaker)
   and 6 (microphone) only: the modem stays off the phone line.  It plays
   LIN1 (8 bits) and records LIN2 (16 bits, signed, low byte first): see md_play and below. */
#define MD_RATE 8000
#define MD_DLE  0x10
#define MD_ETX  0x03
#define MD_START 200       /* samples that a recording starts with before it means anything */
typedef struct md_events { unsigned under, over; } md_events;
/* read the modem's result after a stream; 1 = it is back in command mode */
static int md_back(md_ctx *m, unsigned ms) {
  char s[200];
  size_t n = 0;
  while (n < sizeof(s) - 1 && md_wait(m, 0x01, ms)) {
    s[n++] = (char)(md_r(m, 0) & 0x7F);
    s[n] = 0;
    if (s[n - 1] == '\n' && (strstr(s, "OK\r\n") || strstr(s, "VCON\r\n"))) return 1;
  }
  return 0;
}
/* play n samples: 8 bits, unsigned.  The CL-MD56xx takes the 8-bit format like that, whatever the
   guide says (signed ones sound badly distorted), and it plays the 16-bit format as 8-bit too:
   32000 bytes took 4.1 s in place of 2 (2026-12-26).  Up to 16 bytes at a time while the modem has CTS on and its transmit FIFO is empty. */
static int md_play(md_ctx *m, const int8_t *pcm, uint32_t n, md_events *ev) {
  const int burst = (md_r(m, 2) & 0xC0) == 0xC0 ? 16 : 1;
  uint64_t end;
  uint32_t i = 0;
  int k, dle = 0;
  if (!md_ask(m, "AT+VTX", 2000)) return 0;
  end = su_now_us(NULL) + (uint64_t)n * 1000000u / MD_RATE + 5000000u;
  while (i < n && !m->bad) {
    uint8_t v = md_r(m, 5);
    if (su_now_us(NULL) > end) { puts("  the modem stopped taking sound"); break; }
    if (v & 0x01) {
      uint8_t c = md_r(m, 0);
      if (dle) { if (c == 'u') ++ev->under; dle = 0; }
      else dle = c == MD_DLE;
    }
    if (!(v & 0x20) || !(md_r(m, 6) & 0x10)) continue;
    for (k = 0; k < burst && i < n; ++k) {
      uint8_t b = (uint8_t)pcm[i];
      if (b == MD_DLE) {                    /* sent twice; needs room for two */
        if (burst > 1 && k + 2 > burst) break;
        md_w(m, 0, MD_DLE);
        if (burst == 1 && !md_wait(m, 0x20, 200)) return 0;
        ++k;
      }
      md_w(m, 0, b);
      ++i;
    }
  }
  if (!md_wait(m, 0x20, 500)) return 0;
  md_w(m, 0, MD_DLE);
  if (!md_wait(m, 0x20, 500)) return 0;
  md_w(m, 0, MD_ETX);
  return md_back(m, 3000) && i == n;
}
/* record up to n bytes; the number that came, or -1 */
static long md_record(md_ctx *m, int8_t *pcm, uint32_t n, md_events *ev) {
  uint64_t end;
  uint32_t i = 0;
  int dle = 0, stop = 0;
  if (!md_ask(m, "AT+VRX", 2000)) return -1;
  end = su_now_us(NULL) + (uint64_t)n * 1000000u / MD_RATE + 3000000u;   /* 8-bit time; twice what 16 bits need */
  for (;;) {
    uint8_t v = md_r(m, 5), c;
    if (m->bad || su_now_us(NULL) > end) { if (!m->bad) puts("  the modem sent too little sound"); return -1; }
    if (i >= n && !stop && (v & 0x20)) {
      md_w(m, 0, MD_DLE);
      if (!md_wait(m, 0x20, 200)) return -1;
      md_w(m, 0, 0x1B);                     /* <DLE><ESC>: end */
      stop = 1;
      end = su_now_us(NULL) + 3000000u;
    }
    if (!(v & 0x01)) continue;
    c = md_r(m, 0);
    if (!dle) {
      if (c == MD_DLE) { dle = 1; continue; }
      if (i < n) pcm[i++] = (int8_t)c;
      continue;
    }
    dle = 0;
    if (c == MD_ETX) break;
    if (c == 'o') ++ev->over;
    if (c == MD_DLE && i < n) pcm[i++] = MD_DLE;
    if (c == 0x1A) { if (i < n) pcm[i++] = MD_DLE; if (i < n) pcm[i++] = MD_DLE; }
  }
  return md_back(m, 2000) ? (long)i : -1;
}
static int md_s16(const int8_t *p, uint32_t i) { return (int16_t)((uint8_t)p[2 * i] | (unsigned)(uint8_t)p[2 * i + 1] << 8); }
static void md_put16(int8_t *p, uint32_t i, int v) { p[2 * i] = (int8_t)(uint8_t)(v & 255); p[2 * i + 1] = (int8_t)(uint8_t)((unsigned)v >> 8 & 255); }
/* No loop over the four bytes: Visual Studio 2022 17.13 made SSE code of it that shifts one of
   the values with psrld in place of vpsrlvd, and the length came out as 0 (2026-12-26). */
static void md_put32(uint8_t *p, uint32_t v) {
  p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}
/* n 16-bit samples */
static int md_wav(const char *name, const int8_t *pcm, uint32_t n) {
  uint8_t w[44] = {'R','I','F','F',0,0,0,0,'W','A','V','E','f','m','t',' ',16,0,0,0,1,0,1,0,0,0,0,0,0,0,0,0,2,0,16,0,'d','a','t','a'};
  FILE *f = isa8888_fopen(name, "wb");
  const uint32_t len = n * 2;
  int ok;
  if (!f) return 0;
  md_put32(w + 4, len + 36);
  md_put32(w + 24, MD_RATE);
  md_put32(w + 28, MD_RATE * 2);
  md_put32(w + 40, len);
  ok = fwrite(w, 1, 44, f) == 44 && fwrite(pcm, 1, len, f) == len;
  return fclose(f) == 0 && ok;
}
static int cmd_modem_sound(HANDLE h, int ac, char **av) {
  static const char *const lin1[2] = {"AT+VSM=128,8000,0,0", "AT+VSM=0,8000,0,0"};
  static const char *const lin2[2] = {"AT+VSM=129,8000,0,0", "AT+VSM=1,8000,0,0"};
  static const int note[4] = {262, 330, 392, 523};
  static const uint8_t halt[6] = {MD_DLE, 0x1B, MD_DLE, 0x18, MD_DLE, MD_ETX};
  md_ctx m;
  md_events ev;
  uint32_t port = 0, sec = 5, n, i;
  long got = 0;
  int k, ok, beep = 0, played = 0, pcm_ok = 0, bad = ac > 4, prio;
  int8_t *pcm, *out;
  uint64_t t = 0;
  for (k = 2; k < ac && !bad; ++k) {
    uint32_t v = u32(av[k]);
    if (v >= 1 && v <= 30) sec = v;
    else if (v >= 0x200 && v <= 0x3F8 && !(v & 7)) port = v;
    else bad = 1;
  }
  if (bad) {
    puts("modem-sound [port] [seconds]   a voice modem's speaker and microphone jacks: a beep, four notes, then a recording\n"
         "  from the microphone (5 seconds, at most 30), saved as modem-mic.wav and played back.  Needs `setup` in this boot.\n"
         "  It never goes on the phone line.  Start with the speaker's volume low.\n"
         "  Exit 0 = all steps ran, 1 = one did not, 2 = not started, 3 = a card access failed (power off at the wall for 30 s)");
    return 2;
  }
  if ((k = md_find(h, port, &m)) != 0) return k;
  n = MD_RATE * (sec > 2 ? sec : 2);        /* the notes need 2 seconds */
  if ((pcm = (int8_t *)calloc(n, 3)) == NULL) { puts("RESULT: NOT STARTED: no memory"); return 2; }
  out = pcm + 2 * n;                        /* 16-bit samples from the microphone, then 8-bit ones for the speaker */
  memset(&ev, 0, sizeof(ev));
  /* 115200 bit/s, 8 bits, no interrupts, FIFOs on if it has them, DTR and RTS */
  md_w(&m, 3, 0x83); md_w(&m, 0, 1); md_w(&m, 1, 0); md_w(&m, 3, 0x03); md_w(&m, 1, 0); md_w(&m, 2, 0x07); md_w(&m, 4, 0x03);
  Sleep(300);
  puts("modem:");
  ok = md_ask(&m, "AT", 1500) || md_ask(&m, "AT", 1500);
  if (!ok && !m.bad) {                      /* a run that was broken off may have left it in a stream */
    for (i = 0; i < 6 && md_wait(&m, 0x20, 200); ++i) md_w(&m, 0, halt[i]);
    Sleep(1000);
    ok = md_ask(&m, "AT", 1500) || md_ask(&m, "AT", 1500);
  }
  if (ok) {
    (void)md_ask(&m, "AT+FCLASS=?", 1500);
    ok = md_ask(&m, "AT+FCLASS=8", 1500);
    if (!ok) puts("no voice mode: this modem has no sound that a program can use");
  }
  if (ok) {
    (void)md_ask(&m, "AT+VLS=?", 1500);
    (void)md_ask(&m, "AT+VSM=?", 1500);
    (void)md_ask(&m, "AT+VIP", 1500);
    (void)md_ask(&m, "AT+FLO=2", 1500);     /* RTS/CTS: XON and XOFF could be samples */
    puts("speaker: a beep of one second, made by the modem");
    ok = md_ask(&m, "AT+VLS=4", 1500);
    if (ok) beep = md_ask(&m, "AT+VTS=[1000,0,100]", 4000);
    pcm_ok = md_ask(&m, lin1[0], 1500) ? 1 : md_ask(&m, lin1[1], 1500) ? 2 : 0;
    prio = GetThreadPriority(GetCurrentThread());
    (void)SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    if (ok && pcm_ok) {
      puts("speaker: four notes in two seconds, sent as 8-bit samples at 8000 Hz");
      for (i = 0; i < MD_RATE * 2; ++i) {   /* triangle waves, each note fading out */
        const uint32_t q = i % (MD_RATE / 2), ph = q * (uint32_t)note[i / (MD_RATE / 2)] % MD_RATE;
        const int tri = ph < MD_RATE / 2 ? (int)ph * 4 - MD_RATE : MD_RATE * 3 - (int)ph * 4;
        out[i] = (int8_t)(uint8_t)(128 + tri * 80 / MD_RATE * (int)(MD_RATE / 2 - q) / (MD_RATE / 2));
      }
      t = su_now_us(NULL);
      played = md_play(&m, out, MD_RATE * 2, &ev);
      printf("  %s after %u ms (2000 expected), ran dry %u times\n", played ? "done" : "FAILED", (unsigned)((su_now_us(NULL) - t) / 1000), ev.under);
    }
    if (pcm_ok && !m.bad && md_ask(&m, "AT+VLS=6", 1500)) {
      /* 16 bits: the CL-MD56xx cuts its 16-bit samples off at 127 and -128 for the 8-bit format
         instead of scaling them, so that is only noise (2026-12-26) */
      if (md_ask(&m, lin2[pcm_ok - 1], 1500)) {
        printf("microphone: speak now, %u seconds\n", sec);
        fflush(stdout);
        t = su_now_us(NULL);
        got = md_record(&m, pcm, MD_RATE * 2 * sec, &ev) / 2;
      }
      if (got > MD_START) {
        long sum = 0, clip = 0;
        int peak = 0, mean;
        for (i = MD_START; i < (uint32_t)got; ++i) sum += md_s16(pcm, i);
        mean = (int)(sum / (got - MD_START));
        for (i = MD_START; i < (uint32_t)got; ++i) {
          const int v = md_s16(pcm, i), d = v < mean ? mean - v : v - mean;
          if (d > peak) peak = d;
          clip += v > 32700 || v < -32700;
        }
        printf("  %ld samples in %u ms, lost data %u times, loudest %d of 32767%s\n", got, (unsigned)((su_now_us(NULL) - t) / 1000), ev.over, peak,
               clip > got / 100 ? ": too loud, turn the microphone down" : peak < 1000 ? ": very quiet. Is the microphone on, and in the right jack?" : "");
        puts(md_wav("modem-mic.wav", pcm, (uint32_t)got) ? "  saved as modem-mic.wav (16 bits)" : "  could not write modem-mic.wav");
        if (peak < 1000) peak = 1000;
        for (i = 0; i < (uint32_t)got; ++i) md_put16(pcm, i, i < MD_START ? 0 : (md_s16(pcm, i) - mean) * 120 / peak);
        if (md_ask(&m, "AT+VLS=4", 1500) && md_ask(&m, lin1[pcm_ok - 1], 1500)) {
          for (k = 0; k < 2; ++k) {             /* first at half level, then at full level */
            for (i = 0; i < (uint32_t)got; ++i) out[i] = (int8_t)(uint8_t)(128 + md_s16(pcm, i) / (k ? 1 : 2));
            Sleep(700);
            printf("speaker: your recording at %s level\n", k ? "full" : "half");
            fflush(stdout);
            ev.under = 0;
            t = su_now_us(NULL);
            if (!md_play(&m, out, (uint32_t)got, &ev)) played = 0;
            printf("  %s after %u ms, ran dry %u times\n", played ? "done" : "FAILED", (unsigned)((su_now_us(NULL) - t) / 1000), ev.under);
          }
        }
      } else puts("  FAILED");
    }
    (void)SetThreadPriority(GetCurrentThread(), prio);
    (void)md_ask(&m, "AT+VLS=0", 1500);
    (void)md_ask(&m, "AT+FCLASS=0", 1500);
  }
  free(pcm);
  md_w(&m, 2, 0);
  md_w(&m, 4, 0);
  if (m.bad) return md_stopped();
  printf("beep: %s; samples to the speaker: %s; microphone: %s\n", beep ? "ok" : "no", played ? "ok" : "no", got > MD_START ? "ok" : "no");
  ok = beep && played && got > MD_START;
  puts(ok ? "RESULT: PASS: all steps ran. Did the notes and your recording sound clean?" : "RESULT: FAIL: a step did not work (lines above)");
  return ok ? 0 : 1;
}
/* the core on the driver, with memory; 0 = open */
static int mem_core(isa8888_backend *be) {
  char err[400];
  if (ctl_core_open(be, err, sizeof(err)) != 0) { fprintf(stderr, "refusing: %s\n", err); return 1; }
  if (!be->mem_read) {
    fprintf(stderr, "ISA memory is not open: run `it8888ctl mem-open` in the card setup, before any card access (needs driver feature 20000h)\n");
    ctl_core_close(be);
    return 1;
  }
  return 0;
}
/* 1 = not all of it is open in this boot (`mem-open low`): said, and closed */
static int mem_outside(isa8888_backend *be, uint32_t first, uint32_t last) {
  uint32_t a, b;
  if (!isa8888_win32_mem_range(be, &a, &b) || (first >= a && last <= b)) return 0;
  fprintf(stderr, "only ISA %05X-%05X is open in this boot (setup low)\n", (unsigned)a, (unsigned)b);
  ctl_core_close(be);
  return 1;
}
/* first last (the last address, not a length), 5 or 6 hex digits with 0x */
static int mem_span(int ac, char **av, uint32_t *a, uint32_t *b, uint32_t unit) {
  if (ac < 4) return 0;
  *a = u32(av[2]); *b = u32(av[3]);
  if (*a < IT8888_MEM_FIRST || *b > IT8888_MEM_LAST || *a > *b || *a % unit || (*b + 1u) % unit) {
    fprintf(stderr, "%s: <first> <last> inside 0xA0000-0xFFFFF, on %u-byte boundaries, e.g. 0xD0000 0xD3FFF\n", av[1], (unsigned)unit);
    return 0;
  }
  return 1;
}
static int cmd_mem_scan(HANDLE h, int ac, char **av) {
  isa8888_backend be;
  isa8888_mem_area a[32];
  uint32_t first = 0xA0000, last = 0xFFFFF;
  int n, i;
  (void)h;
  if (ac > 2 && !mem_span(ac, av, &first, &last, ISA8888_MEM_STEP)) {
    puts("mem-scan [first last]   what is in memory on the ISA bus (default: all that is open); reads only");
    return 2;
  }
  if (mem_core(&be)) return 1;
  if (ac <= 2) (void)isa8888_win32_mem_range(&be, &first, &last);
  else if (mem_outside(&be, first, last)) return 1;
  n = isa8888_mem_scan(&be, first, last, a, 32);
  ctl_core_close(&be);
  if (n < 0) { puts("RESULT: STOPPED: a memory read failed: power off at the wall for 30 s before anything else"); return 3; }
  for (i = 0; i < n; ++i) {
    printf("%05X-%05X %3u KB  ", (unsigned)a[i].first, (unsigned)a[i].last, (unsigned)((a[i].last - a[i].first + 1) / 1024));
    if (a[i].kind == ISA8888_MEM_ROM)
      printf("card BIOS, %u bytes, checksum %s\n", (unsigned)a[i].rom_bytes, a[i].rom_sum_ok ? "OK" : "WRONG");
    else
      puts(a[i].kind == ISA8888_MEM_DATA ? "something answers" : "nothing (FF)");
  }
  puts("RESULT: OK");
  return 0;
}
static int cmd_mem_read(HANDLE h, int ac, char **av) {
  isa8888_backend be;
  uint32_t first, last, n, i;
  uint8_t *b;
  const char *out = NULL;
  int k, rc = 0;
  (void)h;
  for (k = 4; k < ac; ++k) if (!strncmp(av[k], "out=", 4)) out = av[k] + 4;
  if (!mem_span(ac, av, &first, &last, 1)) { puts("mem-read <first> <last> [out=file.bin]   e.g. mem-read 0xC0000 0xC7FFF out=vgabios.bin"); return 2; }
  n = last - first + 1;
  b = (uint8_t *)malloc(n);
  if (!b) return 1;
  if (mem_core(&be) || mem_outside(&be, first, last)) { free(b); return 1; }
  if (be.mem_read(be.ctx, first, 1, b, n) != 0) {
    puts("RESULT: STOPPED: a memory read failed: power off at the wall for 30 s before anything else");
    rc = 3;
  }
  ctl_core_close(&be);
  if (!rc && out) {
    FILE *f = isa8888_fopen(out, "wb");
    size_t w = f ? fwrite(b, 1, n, f) : 0;
    if (f && fclose(f) != 0) w = 0;
    if (w != n) { fprintf(stderr, "could not write %s\n", out); rc = 1; }
    else printf("wrote %u bytes to %s\n", (unsigned)n, out);
  } else if (!rc) {
    for (i = 0; i < n; i += 16) {
      uint32_t j;
      printf("%05X:", (unsigned)(first + i));
      for (j = i; j < i + 16 && j < n; ++j) printf(" %02X", b[j]);
      printf("  ");
      for (j = i; j < i + 16 && j < n; ++j) putchar(b[j] >= 0x20 && b[j] < 0x7F ? b[j] : '.');
      putchar('\n');
    }
  }
  free(b);
  return rc;
}
/* one byte, and the read of it that follows every card write */
static int cmd_mem_write(HANDLE h, int ac, char **av) {
  isa8888_backend be;
  uint32_t at = ac > 2 ? u32(av[2]) : 0, val = ac > 3 ? u32(av[3]) : 256;
  uint8_t v = (uint8_t)val, back = 0;
  int bad;
  (void)h;
  if (ac != 4 || val > 255 || at < IT8888_MEM_FIRST || at > IT8888_MEM_LAST) {
    puts("mem-write <address> <byte>   e.g. mem-write 0xD4001 0xA5\n"
         "  Writes one byte to memory on a card and reads it back. It can switch something on another card: know what is there.");
    return 2;
  }
  if (mem_core(&be) || mem_outside(&be, at, at)) return 1;
  bad = be.mem_write(be.ctx, at, 1, &v, 1) != 0 || be.mem_read(be.ctx, at, 1, &back, 1) != 0;
  ctl_core_close(&be);
  if (bad) { puts("RESULT: STOPPED: a memory access failed: power off at the wall for 30 s before anything else"); return 3; }
  printf("%05X: wrote %02X, reads %02X\n", (unsigned)at, v, back);
  return 0;
}
static int cmd_mem_test(HANDLE h, int ac, char **av) {
  isa8888_backend be;
  isa8888_mem_test t;
  uint32_t first, last, n;
  uint8_t *save;
  unsigned w;
  int k, rc = 0;
  (void)h;
  if (!mem_span(ac, av, &first, &last, 4)) {
    puts("mem-test <first> <last>   e.g. mem-test 0xD0000 0xD3FFF\n"
         "  Writes patterns to RAM on the card (1, 2 and 4 bytes at a time), reads them back and puts the old bytes back.\n"
         "  Only for an address where the card has RAM: a write can switch something on another card.");
    return 2;
  }
  n = last - first + 1;
  save = (uint8_t *)malloc(n);
  if (!save) return 1;
  if (mem_core(&be) || mem_outside(&be, first, last)) { free(save); return 1; }
  for (w = 1; w <= 4 && rc != 3; w *= 2) {
    k = isa8888_mem_ram_test(&be, first, n, w, save, &t);
    if (k < 0) { puts("RESULT: STOPPED: a memory access failed: power off at the wall for 30 s before anything else"); rc = 3; break; }
    printf("%u byte(s) at a time: %u bytes, %u wrong%s\n", w, (unsigned)t.tested, (unsigned)t.bad, t.restored ? "" : ", old contents NOT back");
    if (t.bad) printf("  first at %05X: wrote %02X, read %02X\n", (unsigned)t.first_bad, t.wrote, t.read);
    if (k) rc = 1;
  }
  ctl_core_close(&be);
  free(save);
  if (rc != 3) puts(rc ? "RESULT: FAIL" : "RESULT: PASS");
  return rc;
}

/*
 * ddma-precheck first-read [reps] (added 2026-12-12): which access makes the
 * next IT8888 config read fail once?  Each trial:
 *   clean:    HAL identity read of the IT8888 until it answers (max 10, 100 ms apart)
 *   stimulus: one of the accesses the bridge makes in normal runs (below)
 *   probe:    one identity read, recorded ok / FFFF
 * Round 1 probes with the HAL path (IOCTL_IT8888_PCI_DUMPCFG, vendor/device),
 * round 2 with the driver's own-device path (IOCTL_IT8888_CFG_READ of 00h).
 * Stimuli: 0 nothing; 1 read 8246; 2 write 8343=00; 3 16-bit write 8344 with
 * reg 43 selected (8343=43, 8344=FFFF, 8343=00); 4 one 32-bit upload write at
 * DRAM FFFFF writing 00 (8343=44, 8345=0F, 8343=43, 8344=0000FFFF dword,
 * 8343=00); 5 one PORT_BATCH of 100 writes 8343=00; 6 the bridge's exit sequence
 * (32 x voice select, reg 00=03, reg 0D=03, then reg 4Ch=00: GF1 reset), one
 * call per write as the bridge does.  Config reads and normal PIO only.
 * Log ddma-precheck-first-read-<time>.log, flushed before every step.
 */
#ifndef OPW
#define OPW(p, w, v) { (uint16_t)(p), (uint8_t)(w), IT8888_BATCH_OP_WRITE, 0, 0, (uint32_t)(v) }
#define OPR(p, w)    { (uint16_t)(p), (uint8_t)(w), 0, 0, 0, 0 }
#endif
static int fr_hal(HANDLE h, uint8_t bus, uint32_t *id) {
  IT8888_PCI_CFG_DUMP x;
  DWORD r = 0;
  memset(&x, 0, sizeof(x));
  x.Bus = bus;
  *id = 0;
  if (!DeviceIoControl(h, IOCTL_IT8888_PCI_DUMPCFG, &x, sizeof(x), &x, sizeof(x), &r, NULL)) return 0;
  *id = (x.BytesRead >= 4) ? rd32u(x.Data, 0) : rd16u(x.Data, 0);
  return x.BytesRead >= 64 && *id == 0x88881283u;
}
static int fr_own(HANDLE h, uint32_t *id) {
  IT8888_CFG_ACCESS a;
  DWORD r = 0;
  memset(&a, 0, sizeof(a));
  a.Offset = 0; a.Width = 4; a.Reserved = IT8888_CFG_FLAG_RAW;
  *id = 0;
  if (!DeviceIoControl(h, IOCTL_IT8888_CFG_READ, &a, sizeof(a), &a, sizeof(a), &r, NULL)) return 0;
  *id = a.Value;
  return a.Value == 0x88881283u;
}
static const char *fr_names[7] = {
  "nothing (control)", "read 8246", "write 8343=00", "16-bit write 8344 (reg 43)",
  "32-bit upload write at FFFFF", "PORT_BATCH 100 x 8343=00", "bridge exit sequence (GF1 reset)"};

static int fr_stim(HANDLE h, int s) {
  unsigned i;
  ULONG v = 0;
  switch (s) {
  case 0: return 1;
  case 1: { IT8888_PORT_BATCH_OP o = OPR(0x8246, 1); return iot_single(h, &o, &v); }
  case 2: { IT8888_PORT_BATCH_OP o = OPW(0x8343, 1, 0x00); return iot_single(h, &o, NULL); }
  case 3: {
    const IT8888_PORT_BATCH_OP o[] = { OPW(0x8343, 1, 0x43), OPW(0x8344, 2, 0xFFFF), OPW(0x8343, 1, 0x00) };
    for (i = 0; i < 3; ++i) if (!iot_single(h, &o[i], NULL)) return 0;
    return 1; }
  case 4: {
    const IT8888_PORT_BATCH_OP o[] = { OPW(0x8343, 1, 0x44), OPW(0x8345, 1, 0x0F), OPW(0x8343, 1, 0x43),
                                       OPW(0x8344, 4, 0x0000FFFFu), OPW(0x8343, 1, 0x00) };
    for (i = 0; i < 5; ++i) if (!iot_single(h, &o[i], NULL)) return 0;
    return 1; }
  case 5: {
    static iot_batch b;
    static ULONG out[IT8888_BATCH_MAX_OPS];
    DWORD r = 0;
    memset(&b, 0, sizeof(b));
    b.h.Version = IT8888_BATCH_VERSION; b.h.Count = 100;
    for (i = 0; i < 100; ++i) { IT8888_PORT_BATCH_OP o = OPW(0x8343, 1, 0x00); b.op[i] = o; }
    return DeviceIoControl(h, IOCTL_IT8888_PORT_BATCH, &b, (DWORD)(sizeof(b.h) + 100 * sizeof(b.op[0])),
                           out, (DWORD)(100 * sizeof(ULONG)), &r, NULL); }
  case 6: {
    for (i = 0; i < 32; ++i) {
      IT8888_PORT_BATCH_OP o[] = { OPW(0x8342, 1, 0), OPW(0x8343, 1, 0x00), OPW(0x8345, 1, 0x03),
                                         OPW(0x8343, 1, 0x0D), OPW(0x8345, 1, 0x03) };
      unsigned k;
      o[0].Value = i;
      for (k = 0; k < 5; ++k) if (!iot_single(h, &o[k], NULL)) return 0;
    }
    { IT8888_PORT_BATCH_OP a = OPW(0x8343, 1, 0x4C), b2 = OPW(0x8345, 1, 0x00);
      if (!iot_single(h, &a, NULL) || !iot_single(h, &b2, NULL)) return 0; }
    Sleep(1);
    return 1; }
  }
  return 0;
}

static int pc_first_read(HANDLE h, unsigned reps, unsigned rb, unsigned rd, unsigned rf) {
  uint8_t rp[256], br[256];
  unsigned fail[2][7], round, s, k;
  uint8_t bus;
  memset(fail, 0, sizeof(fail));
  if (!pc_dump(h, (uint8_t)rb, (uint8_t)rd, (uint8_t)rf, rp) || !pc_dump(h, rp[0x19], 0, 0, br)) {
    PC_SAY("first-read: cannot find the root port / IT8893; stopping"); return 1; }
  bus = br[0x19];
  PC_SAY("first-read: IT8888 at %u:0.0, %u repetitions per stimulus, 2 probe paths", bus, reps);
  for (round = 0; round < 2; ++round) {
    for (s = 0; s < 7; ++s) {
      for (k = 0; k < reps; ++k) {
        uint32_t id = 0;
        int ok = 0, tries = 0;
        do { ok = fr_hal(h, bus, &id); if (!ok) Sleep(100); } while (!ok && ++tries < 10);
        if (!ok) { PC_SAY("clean: the IT8888 does not answer HAL reads (last %08X); stopping", id); return 1; }
        if (tries) PC_SAY("clean took %d extra HAL read(s)", tries);
        PC_SAY("%s probe, stimulus %u (%s), rep %u", round ? "driver" : "HAL", s, fr_names[s], k + 1);
        if (!fr_stim(h, (int)s)) { PC_SAY("stimulus %u failed (driver call error %lu); stopping", s, GetLastError()); return 1; }
        ok = round ? fr_own(h, &id) : fr_hal(h, bus, &id);
        if (!ok) { ++fail[round][s]; PC_SAY("  -> NO ANSWER (%08X)", id); }
      }
    }
  }
  PC_SAY("== first-read table: failures out of %u per cell", reps);
  PC_SAY("  stimulus                               HAL probe  driver probe");
  for (s = 0; s < 7; ++s)
    PC_SAY("  %u %-36s %5u      %5u", s, fr_names[s], fail[0][s], fail[1][s]);
  return 0;
}

/*
 * ddma-precheck first-read2 [reps] (added 2026-12-12): follow-up to first-read,
 * which showed the first IT8888 config read after any I/O cycle to it returns
 * all-ones and the next one works.  Sections (default 3 reps per cell):
 *   a  delay sweep: read 8246, wait 0/1/10/100/1000/5000 ms, probe
 *   b  what clears it: read 8246, then [nothing | HAL read of the IT8893 |
 *      HAL read of the root port | a second read 8246 | one IT8888 config read],
 *      then probe
 *   c  offsets and sizes: read 8246, then one driver-path read of 00/04/40/54h
 *      at width 1, 2 or 4 (fails = all-ones for that width)
 *   d  is a config write lost: IO_Space_3 (64h, must read 00000000: disabled):
 *      [read 8246], write 64h = 00000100 (bit31 enable stays 0: no decode) as the
 *      first config access, read 64h twice, restore 0 and verify.  Control
 *      without the read 8246.
 *   e  first I/O after a config cycle: values of read 8246 right after a config
 *      read and right after another I/O
 *   f  status before / after one failing probe: IT8888 04h and 54h, IT8893 04h,
 *      1Ch (secondary status), 3Ch (bridge control), root port 04h, 1Ch, 3Ch
 *      and PCIe device status; changes only, nothing cleared
 *   g  data-line test (IDSEL coupling theory): an I/O write whose data has
 *      AD16 = 1 vs 0: 8343 = 00 / 01 / FF (register select only), and the
 *      32-bit upload write at DRAM FFFFF (byte 00) with filler byte 346h = 00
 *      vs 01 (346h: the GF1 has no write register there)
 * The probe is the HAL identity read of the IT8888 (as first-read round 1)
 * unless said otherwise.  Config accesses to the root port, IT8893 and IT8888
 * plus normal GUS PIO only; no DMA, no DDMA register.
 */
static uint8_t f2_bus, f2_brb, f2_rpb, f2_rpd, f2_rpf;

static int f2_hal_quiet(HANDLE h, uint8_t b, uint8_t d, uint8_t f, uint8_t *out) {
  IT8888_PCI_CFG_DUMP x;
  DWORD r = 0;
  memset(&x, 0, sizeof(x));
  x.Bus = b; x.Device = d; x.Function = f;
  if (!DeviceIoControl(h, IOCTL_IT8888_PCI_DUMPCFG, &x, sizeof(x), &x, sizeof(x), &r, NULL)) return 0;
  if (x.BytesRead < 64 || rd16u(x.Data, 0) == 0xFFFF) return 0;
  if (out) memcpy(out, x.Data, 256);
  return 1;
}
static int f2_own(HANDLE h, uint16_t off, uint8_t w, uint32_t *v) {
  IT8888_CFG_ACCESS a;
  DWORD r = 0;
  memset(&a, 0, sizeof(a));
  a.Offset = off; a.Width = w; a.Reserved = IT8888_CFG_FLAG_RAW;
  *v = 0xFFFFFFFFu;
  if (!DeviceIoControl(h, IOCTL_IT8888_CFG_READ, &a, sizeof(a), &a, sizeof(a), &r, NULL)) return 0;
  *v = a.Value;
  return 1;
}
static int f2_ownw(HANDLE h, uint16_t off, uint32_t v) {
  IT8888_CFG_ACCESS a;
  DWORD r = 0;
  memset(&a, 0, sizeof(a));
  a.Offset = off; a.Width = 4; a.Value = v; a.Reserved = IT8888_CFG_FLAG_RAW;
  return DeviceIoControl(h, IOCTL_IT8888_CFG_WRITE, &a, sizeof(a), NULL, 0, &r, NULL);
}
/* HAL identity read of the IT8888 until it answers (max 10, 100 ms apart) */
static int f2_clean(HANDLE h) {
  uint32_t id;
  int tries = 0;
  while (!fr_hal(h, f2_bus, &id)) {
    if (++tries >= 10) { PC_SAY("clean: the IT8888 does not answer HAL reads (last %08X); stopping", id); return 0; }
    Sleep(100);
  }
  return 1;
}
static int f2_rd8246(HANDLE h, ULONG *v) {
  IT8888_PORT_BATCH_OP o = OPR(0x8246, 1);
  ULONG t = 0;
  if (!iot_single(h, &o, &t)) { PC_SAY("read 8246 failed (error %lu); stopping", GetLastError()); return 0; }
  if (v) *v = t & 0xFF;
  return 1;
}
static int f2_wr(HANDLE h, uint16_t port, uint8_t w, uint32_t v) {
  IT8888_PORT_BATCH_OP o = iot_opw(port, w, v);
  if (!iot_single(h, &o, NULL)) { PC_SAY("write %04X failed (error %lu); stopping", port, GetLastError()); return 0; }
  return 1;
}
static int f2_probe(HANDLE h) { uint32_t id; return fr_hal(h, f2_bus, &id); }

static unsigned f2_pcie_cap(const uint8_t *c) {
  unsigned p = c[0x34] & 0xFC, n = 0;
  while (p >= 0x40 && p < 0xFC && n++ < 48) {
    if (c[p] == 0x10) return p;
    p = c[p + 1] & 0xFC;
  }
  return 0;
}

typedef struct { uint32_t v[11]; int ok[11]; } f2_snap;
static const char *f2_snap_names[11] = {
  "IT8888 04h cmd/status", "IT8888 54h retry/discard", "IT8893 04h cmd/status", "IT8893 1Ch sec status/io",
  "IT8893 3Ch bridge ctl", "root port 04h cmd/status", "root port 1Ch sec status/io", "root port 3Ch bridge ctl",
  "root port PCIe dev ctl/status", "IT8893 PCIe dev ctl/status", "(unused)"};
static void f2_take(HANDLE h, f2_snap *s, int it8888_too) {
  uint8_t c[256];
  unsigned cap;
  memset(s, 0, sizeof(*s));
  if (f2_hal_quiet(h, f2_brb, 0, 0, c)) {
    s->v[2] = rd32u(c, 0x04); s->v[3] = rd32u(c, 0x1C); s->v[4] = rd32u(c, 0x3C);
    s->ok[2] = s->ok[3] = s->ok[4] = 1;
    if ((cap = f2_pcie_cap(c)) != 0) { s->v[9] = rd32u(c, cap + 8); s->ok[9] = 1; }
  }
  if (f2_hal_quiet(h, f2_rpb, f2_rpd, f2_rpf, c)) {
    s->v[5] = rd32u(c, 0x04); s->v[6] = rd32u(c, 0x1C); s->v[7] = rd32u(c, 0x3C);
    s->ok[5] = s->ok[6] = s->ok[7] = 1;
    if ((cap = f2_pcie_cap(c)) != 0) { s->v[8] = rd32u(c, cap + 8); s->ok[8] = 1; }
  }
  if (it8888_too) {
    s->ok[0] = f2_own(h, 0x04, 4, &s->v[0]) && s->v[0] != 0xFFFFFFFFu;
    s->ok[1] = f2_own(h, 0x54, 4, &s->v[1]) && s->v[1] != 0xFFFFFFFFu;
  }
}

static int pc_first_read2(HANDLE h, unsigned reps, unsigned rb, unsigned rd, unsigned rf) {
  uint8_t rp[256], br[256];
  unsigned k, i;
  if (!pc_dump(h, (uint8_t)rb, (uint8_t)rd, (uint8_t)rf, rp) || !pc_dump(h, rp[0x19], 0, 0, br)) {
    PC_SAY("first-read2: cannot find the root port / IT8893; stopping"); return 1; }
  f2_rpb = (uint8_t)rb; f2_rpd = (uint8_t)rd; f2_rpf = (uint8_t)rf;
  f2_brb = rp[0x19]; f2_bus = br[0x19];
  PC_SAY("first-read2: root port %u:%u.%u, IT8893 %u:0.0, IT8888 %u:0.0, %u reps per cell",
         rb, rd, rf, f2_brb, f2_bus, reps);
  if (!f2_clean(h)) return 1;

  /* a: delay sweep */
  {
    static const DWORD ms[6] = {0, 1, 10, 100, 1000, 5000};
    unsigned fail[6] = {0};
    PC_SAY("== a: delay between read 8246 and the probe");
    for (i = 0; i < 6; ++i)
      for (k = 0; k < reps; ++k) {
        if (!f2_clean(h)) return 1;
        PC_SAY("a: delay %lu ms, rep %u", ms[i], k + 1);
        if (!f2_rd8246(h, NULL)) return 1;
        if (ms[i]) Sleep(ms[i]);
        if (!f2_probe(h)) ++fail[i];
      }
    PC_SAY("a: delay ms     0     1    10   100  1000  5000   (failures of %u)", reps);
    PC_SAY("a: probe     %5u %5u %5u %5u %5u %5u", fail[0], fail[1], fail[2], fail[3], fail[4], fail[5]);
  }

  /* b: what clears it */
  {
    static const char *nm[5] = {"nothing", "HAL read IT8893", "HAL read root port", "second read 8246",
                                "one IT8888 config read"};
    unsigned fail[5] = {0}, first_fail4 = 0;
    PC_SAY("== b: what between read 8246 and the probe clears it");
    for (i = 0; i < 5; ++i)
      for (k = 0; k < reps; ++k) {
        if (!f2_clean(h)) return 1;
        PC_SAY("b: %s, rep %u", nm[i], k + 1);
        if (!f2_rd8246(h, NULL)) return 1;
        if (i == 1) (void)f2_hal_quiet(h, f2_brb, 0, 0, NULL);
        if (i == 2) (void)f2_hal_quiet(h, f2_rpb, f2_rpd, f2_rpf, NULL);
        if (i == 3 && !f2_rd8246(h, NULL)) return 1;
        if (i == 4 && !f2_probe(h)) ++first_fail4;
        if (!f2_probe(h)) ++fail[i];
      }
    PC_SAY("b: in between                 probe failures (of %u)", reps);
    for (i = 0; i < 5; ++i) PC_SAY("b:   %-26s %5u", nm[i], fail[i]);
    PC_SAY("b:   (the in-between IT8888 read itself failed %u of %u)", first_fail4, reps);
  }

  /* c: offsets and sizes, driver path */
  {
    static const uint16_t offs[4] = {0x00, 0x04, 0x40, 0x54};
    static const uint8_t ws[3] = {1, 2, 4};
    unsigned fail[4][3], j;
    uint32_t last[4][3];
    memset(fail, 0, sizeof(fail));
    memset(last, 0, sizeof(last));
    PC_SAY("== c: driver-path read of offset/width as the first config access after read 8246");
    for (i = 0; i < 4; ++i)
      for (j = 0; j < 3; ++j)
        for (k = 0; k < reps; ++k) {
          uint32_t v, ones = ws[j] == 1 ? 0xFFu : ws[j] == 2 ? 0xFFFFu : 0xFFFFFFFFu;
          if (!f2_clean(h)) return 1;
          PC_SAY("c: %02Xh width %u, rep %u", offs[i], ws[j], k + 1);
          if (!f2_rd8246(h, NULL)) return 1;
          if (!f2_own(h, offs[i], ws[j], &v) || (v & ones) == ones) ++fail[i][j];
          else last[i][j] = v;
        }
    PC_SAY("c: offset   width 1   width 2   width 4   failures of %u (last good value)", reps);
    for (i = 0; i < 4; ++i)
      PC_SAY("c:   %02Xh   %3u %02X    %3u %04X  %3u %08X", offs[i], fail[i][0], last[i][0] & 0xFF,
             fail[i][1], last[i][1] & 0xFFFF, fail[i][2], last[i][2]);
  }

  /* d: is a config write lost */
  {
    uint32_t v0 = 0, r1, r2;
    unsigned landed[2] = {0, 0}, restored = 1, pass;
    PC_SAY("== d: config write to 64h (IO_Space_3, disabled) as the first config access");
    if (!f2_clean(h) || !f2_own(h, 0x64, 4, &v0) || v0 != 0) {
      PC_SAY("d: skipped: 64h reads %08X, not 00000000", v0);
    } else {
      for (pass = 0; pass < 2; ++pass)
        for (k = 0; k < reps; ++k) {
          if (!f2_clean(h)) return 1;
          PC_SAY("d: %s, rep %u: write 64h = 00000100", pass ? "after read 8246" : "control (no I/O)", k + 1);
          if (pass && !f2_rd8246(h, NULL)) return 1;
          if (!f2_ownw(h, 0x64, 0x00000100u)) { PC_SAY("d: write call failed (error %lu)", GetLastError()); }
          f2_own(h, 0x64, 4, &r1); f2_own(h, 0x64, 4, &r2);
          PC_SAY("d:   64h reads %08X then %08X", r1, r2);
          if (r2 == 0x00000100u) ++landed[pass];
          /* restore: settle with one read first, then write 0 and verify */
          f2_own(h, 0x00, 4, &r1);
          f2_ownw(h, 0x64, 0);
          f2_own(h, 0x64, 4, &r1);
          if (r1 != 0) { PC_SAY("d:   RESTORE: 64h reads %08X after writing 0, retrying", r1);
            f2_own(h, 0x00, 4, &r2); f2_ownw(h, 0x64, 0); f2_own(h, 0x64, 4, &r1);
            if (r1 != 0) { PC_SAY("d:   RESTORE FAILED: 64h = %08X (bit31 is 0: space still disabled); stopping", r1); restored = 0; break; }
          }
        }
      PC_SAY("d: write landed: control %u of %u, after read 8246 %u of %u; 64h restored to 0: %s",
             landed[0], reps, landed[1], reps, restored ? "yes" : "NO");
      if (!restored) return 1;
    }
  }

  /* e: first I/O after a config cycle */
  {
    PC_SAY("== e: read 8246 right after a config read, then right after an I/O");
    for (k = 0; k < reps; ++k) {
      ULONG v1 = 0, v2 = 0;
      if (!f2_clean(h)) return 1;
      if (!f2_rd8246(h, &v1) || !f2_rd8246(h, &v2)) return 1;
      PC_SAY("e: rep %u: after config %02lX, after I/O %02lX; probe %s", k + 1, v1, v2, f2_probe(h) ? "ok" : "NO ANSWER");
    }
  }

  /* f: status before / after one failing probe */
  {
    f2_snap a, b;
    int fp;
    PC_SAY("== f: status before / after one failing probe (changes only; nothing cleared)");
    if (!f2_clean(h)) return 1;
    f2_take(h, &a, 1);
    if (!f2_rd8246(h, NULL)) return 1;
    fp = f2_probe(h);
    f2_take(h, &b, 0);          /* bridges first, before any IT8888 access */
    (void)f2_clean(h);
    b.ok[0] = f2_own(h, 0x04, 4, &b.v[0]) && b.v[0] != 0xFFFFFFFFu;
    b.ok[1] = f2_own(h, 0x54, 4, &b.v[1]) && b.v[1] != 0xFFFFFFFFu;
    PC_SAY("f: the probe %s", fp ? "ANSWERED (no failure to look at)" : "failed as expected");
    for (i = 0; i < 10; ++i) {
      if (!a.ok[i] || !b.ok[i]) { PC_SAY("f:   %-30s not read (%d/%d)", f2_snap_names[i], a.ok[i], b.ok[i]); continue; }
      PC_SAY("f:   %-30s %08X -> %08X%s", f2_snap_names[i], a.v[i], b.v[i], a.v[i] != b.v[i] ? "   CHANGED" : "");
    }
  }

  /* g: data-line test */
  {
    static const char *nm[5] = {"write 8343=00", "write 8343=01", "write 8343=FF",
                                "32-bit 8344=0000FFFF (346h=00)", "32-bit 8344=0001FFFF (346h=01)"};
    unsigned fail[5] = {0};
    PC_SAY("== g: I/O writes with AD16 low vs high in the data phase");
    for (i = 0; i < 5; ++i)
      for (k = 0; k < reps; ++k) {
        int ok = 1;
        if (!f2_clean(h)) return 1;
        if (i >= 3) {   /* DRAM address FFFFF: 44h = 0F, select 43h; then settle before the test write */
          if (!f2_wr(h, 0x8343, 1, 0x44) || !f2_wr(h, 0x8345, 1, 0x0F) || !f2_wr(h, 0x8343, 1, 0x43)) return 1;
          if (!f2_clean(h)) return 1;
        }
        PC_SAY("g: %s, rep %u", nm[i], k + 1);
        switch (i) {
        case 0: ok = f2_wr(h, 0x8343, 1, 0x00); break;
        case 1: ok = f2_wr(h, 0x8343, 1, 0x01); break;
        case 2: ok = f2_wr(h, 0x8343, 1, 0xFF); break;
        case 3: ok = f2_wr(h, 0x8344, 4, 0x0000FFFFu); break;
        case 4: ok = f2_wr(h, 0x8344, 4, 0x0001FFFFu); break;
        }
        if (!ok) return 1;
        if (!f2_probe(h)) ++fail[i];
        if (i != 0 && !f2_wr(h, 0x8343, 1, 0x00)) return 1;   /* leave register select at 00 */
      }
    PC_SAY("g: stimulus                          probe failures (of %u)", reps);
    for (i = 0; i < 5; ++i) PC_SAY("g:   %-32s %5u", nm[i], fail[i]);
  }
  (void)f2_clean(h);
  PC_SAY("first-read2 done");
  return 0;
}

/*
 * ddma-precheck first-read3 [reps] (added 2026-12-12): is it the IT8888 or the
 * bus-3 address lines?  first-read2: after any I/O to the IT8888 the first
 * config cycle to it is lost (reads all-ones, writes dropped); only an IT8888
 * config cycle clears that, time does not, I/O data values do not matter.
 * Here: stimulus = read 8246, then one in-between config access by the raw CF8
 * path (no throw-away read first), then the HAL probe of 3:0.0:
 *   i   nothing
 *   ii  read 3:0.1 00h   function 1 of device 0: same IDSEL line as the IT8888,
 *                        which is single-function, so nobody claims it
 *   iii read 3:1.0 00h   device 1: IDSEL on AD17 (if the IT8893 maps device N
 *                        to AD16+N; its datasheet does not say), AD16 low
 *   iv  read 3:15.0 00h  device 15: AD31
 *   v   read 3:0.0 FCh   the IT8888 itself, another offset
 *   vi  write 3:0.1 64h = 00000000 (no function there: lost either way)
 * plus controls from a clean state (no I/O): ii, iii, iv then the probe (does
 * an unclaimed bus-3 config cycle create the state?), and j: read 3:1.0, then
 * read 8246, then the probe.  The empty-slot reads set the IT8893's received
 * master-abort bit, which is already set.  Config accesses + read 8246 only.
 */
static int f3_raw(HANDLE h, uint8_t b, uint8_t d, uint8_t f, uint8_t off, int wr, uint32_t *v) {
  IT8888_PCI_CFG_RW rw;
  DWORD r = 0;
  memset(&rw, 0, sizeof(rw));
  rw.Bus = b; rw.Device = d; rw.Function = f; rw.Offset = off; rw.Width = 4;
  rw.Write = (uint8_t)(wr ? 1 : 0); rw.Value = wr ? *v : 0;
  rw.Reserved[0] = IT8888_CFG_FLAG_RAW;
  if (!DeviceIoControl(h, IOCTL_IT8888_PCI_CFGRW, &rw, sizeof(rw), &rw, sizeof(rw), &r, NULL)) return 0;
  if (!wr) *v = rw.Value;
  return 1;
}
static int pc_first_read3(HANDLE h, unsigned reps, unsigned rb, unsigned rd, unsigned rf) {
  static const char *nm[6] = {"nothing", "read 3:0.1 00h (same IDSEL)", "read 3:1.0 00h (AD17)",
                              "read 3:15.0 00h (AD31)", "read 3:0.0 FCh (IT8888)", "write 3:0.1 64h=0"};
  static const uint8_t dv[6] = {0, 0, 1, 15, 0, 0}, fn[6] = {0, 1, 0, 0, 0, 1}, of[6] = {0, 0, 0, 0, 0xFC, 0x64};
  uint8_t rp[256], br[256];
  unsigned fail[6] = {0}, cfail[6] = {0}, jfail = 0, i, k;
  uint32_t got[6], cgot[6], v;
  if (!pc_dump(h, (uint8_t)rb, (uint8_t)rd, (uint8_t)rf, rp) || !pc_dump(h, rp[0x19], 0, 0, br)) {
    PC_SAY("first-read3: cannot find the root port / IT8893; stopping"); return 1; }
  f2_rpb = (uint8_t)rb; f2_rpd = (uint8_t)rd; f2_rpf = (uint8_t)rf;
  f2_brb = rp[0x19]; f2_bus = br[0x19];
  PC_SAY("first-read3: IT8888 %u:0.0, %u reps per cell, in-between accesses by raw CF8", f2_bus, reps);
  if (!f2_clean(h)) return 1;
  v = 0; f3_raw(h, f2_bus, 0, 0, 0x0C, 0, &v);
  PC_SAY("IT8888 0Ch = %08X: header type %02X (%s)", v, (v >> 16) & 0xFF,
         ((v >> 16) & 0x80) ? "MULTI-function: 3:0.1 is not an empty function, ii/vi are not valid" : "single-function");
  v = 0; f3_raw(h, f2_bus, 0, 1, 0x00, 0, &v);
  PC_SAY("3:0.1 00h on a clean state = %08X (%s)", v, v == 0xFFFFFFFFu ? "nobody there, as expected"
         : "something answers: the IT8888 claims function 1 (datasheet p.30 says function 0 only), so ii/vi are claimed cycles");
  if (!f2_clean(h)) return 1;
  for (i = 0; i < 6; ++i)
    for (k = 0; k < reps; ++k) {
      uint32_t x = 0;
      if (!f2_clean(h)) return 1;
      PC_SAY("after I/O, %s, rep %u", nm[i], k + 1);
      if (!f2_rd8246(h, NULL)) return 1;
      if (i) f3_raw(h, f2_bus, dv[i], fn[i], of[i], i == 5, &x);
      got[i] = x;
      if (!f2_probe(h)) ++fail[i];
    }
  for (i = 1; i <= 3; ++i)
    for (k = 0; k < reps; ++k) {
      uint32_t x = 0;
      if (!f2_clean(h)) return 1;
      PC_SAY("clean, %s, rep %u", nm[i], k + 1);
      f3_raw(h, f2_bus, dv[i], fn[i], of[i], 0, &x);
      cgot[i] = x;
      if (!f2_probe(h)) ++cfail[i];
    }
  for (k = 0; k < reps; ++k) {
    uint32_t x = 0;
    if (!f2_clean(h)) return 1;
    PC_SAY("j: read 3:1.0, read 8246, probe, rep %u", k + 1);
    f3_raw(h, f2_bus, 1, 0, 0, 0, &x);
    if (!f2_rd8246(h, NULL)) return 1;
    if (!f2_probe(h)) ++jfail;
  }
  PC_SAY("== first-read3: probe failures of %u (value the in-between access returned, last rep)", reps);
  PC_SAY("  in between                       after I/O        clean (no I/O)");
  for (i = 0; i < 6; ++i) {
    char c1[24] = "", c2[40] = "-";
    if (i && i != 5) snprintf(c1, sizeof(c1), " (%08X)", got[i]);
    if (i >= 1 && i <= 3) snprintf(c2, sizeof(c2), "%u (%08X)", cfail[i], cgot[i]);
    PC_SAY("  %-32s %u%-12s %s", nm[i], fail[i], c1, c2);
  }
  PC_SAY("  j: read 3:1.0, then read 8246     %u", jfail);
  if (fail[0] == reps) {
    int ii = fail[1] == 0, iii = fail[2] == 0, iv = fail[3] == 0;
    if (ii && !iii && !iv)
      PC_SAY("reading: only the cycle with the IT8888's own IDSEL line clears it -> IDSEL/AD16 precharge (board/electrical)");
    else if (!ii && !iii && !iv)
      PC_SAY("reading: no unclaimed cycle clears it -> the IT8888 needs one cycle aimed at it (internal state)");
    else if (ii && iii && iv)
      PC_SAY("reading: any bus-3 config cycle clears it -> the IT8893's first type-0 conversion after I/O");
    else
      PC_SAY("reading: mixed result, see the table");
    if (cfail[2] || cfail[3])
      PC_SAY("reading: an unclaimed config cycle on a clean state CREATES the failure -> address-line (IDSEL) state, not I/O as such");
  } else {
    PC_SAY("reading: the control (nothing in between) did not fail every time; no reading");
  }
  (void)f2_clean(h);
  return 0;
}

/*
 * ddma-precheck first-read4 clear-rma [reps] (added 2026-12-12): does the lost
 * first config cycle after I/O reach bus 3 and get master-aborted there?
 * first-read3: any type-0 config cycle on bus 3 after the I/O clears the state,
 * also to empty device numbers 1 and 15 (AD17/AD31), so the IT8888 need not
 * be selected.  Left: the IT8893 drops/garbles its first downstream config
 * after a downstream I/O, or the cycle runs and nobody claims it.
 * Method: clear the "received master abort" status bit (bit 13 of the
 * secondary status, W1C) of the IT8893 (1Eh) and of the root port (1Eh), then
 * watch which accesses set it again.  Writes: only 2000h to those two status
 * words (clears that one sticky bit; the I/O base/limit bytes in the same
 * dword are written back unchanged).  Refuses without the word clear-rma.
 *   A  clean IT8888 config read (raw CF8)        expect: no new bit
 *   B  raw read of 3:1.0 (empty slot)            expect: IT8893 bit set
 *   C  read 8246 alone                            (does I/O set anything?)
 *   D  read 8246, then raw read of 3:0.0 00h (the lost one)
 * Each step: clear, check both bits are 0, act, read both bits.
 */
static int f4_sec(HANDLE h, uint8_t b, uint8_t d, uint8_t f, uint32_t *v) {
  IT8888_PCI_CFG_RW rw;
  DWORD r = 0;
  memset(&rw, 0, sizeof(rw));
  rw.Bus = b; rw.Device = d; rw.Function = f; rw.Offset = 0x1C; rw.Width = 4;
  if (!DeviceIoControl(h, IOCTL_IT8888_PCI_CFGRW, &rw, sizeof(rw), &rw, sizeof(rw), &r, NULL)) return 0;
  *v = rw.Value;
  return 1;
}
static int f4_clr(HANDLE h, uint8_t b, uint8_t d, uint8_t f) {
  IT8888_PCI_CFG_RW rw;
  DWORD r = 0;
  memset(&rw, 0, sizeof(rw));
  rw.Bus = b; rw.Device = d; rw.Function = f; rw.Offset = 0x1E; rw.Width = 2; rw.Write = 1; rw.Value = 0x2000;
  return DeviceIoControl(h, IOCTL_IT8888_PCI_CFGRW, &rw, sizeof(rw), &rw, sizeof(rw), &r, NULL);
}
static int pc_first_read4(HANDLE h, unsigned reps, unsigned rb, unsigned rd, unsigned rf) {
  static const char *nm[4] = {"A clean IT8888 config read", "B read empty slot 3:1.0", "C read 8246 alone",
                              "D read 8246 + IT8888 config read"};
  uint8_t rp[256], br[256];
  unsigned i, k, setb[4] = {0}, setr[4] = {0}, lost = 0, other = 0;
  uint32_t s0b, s0r, x;
  if (!pc_dump(h, (uint8_t)rb, (uint8_t)rd, (uint8_t)rf, rp) || !pc_dump(h, rp[0x19], 0, 0, br)) {
    PC_SAY("first-read4: cannot find the root port / IT8893; stopping"); return 1; }
  f2_rpb = (uint8_t)rb; f2_rpd = (uint8_t)rd; f2_rpf = (uint8_t)rf;
  f2_brb = rp[0x19]; f2_bus = br[0x19];
  if (!f2_clean(h)) return 1;
  if (!f4_sec(h, f2_brb, 0, 0, &s0b) || !f4_sec(h, f2_rpb, f2_rpd, f2_rpf, &s0r)) { PC_SAY("cannot read 1Ch; stopping"); return 1; }
  PC_SAY("first-read4: IT8893 1Ch=%08X, root port 1Ch=%08X before (secondary status = upper 16 bits)", s0b, s0r);
  for (i = 0; i < 4; ++i)
    for (k = 0; k < reps; ++k) {
      uint32_t a = 0, b = 0;
      if (!f2_clean(h)) return 1;
      f4_clr(h, f2_brb, 0, 0); f4_clr(h, f2_rpb, f2_rpd, f2_rpf);
      f4_sec(h, f2_brb, 0, 0, &a); f4_sec(h, f2_rpb, f2_rpd, f2_rpf, &b);
      if ((a | b) & 0x20000000u) { PC_SAY("bit 13 did not clear (IT8893 %08X, root port %08X); stopping", a, b); return 1; }
      PC_SAY("%s, rep %u", nm[i], k + 1);
      x = 0;
      switch (i) {
      case 0: f3_raw(h, f2_bus, 0, 0, 0x00, 0, &x); break;
      case 1: f3_raw(h, f2_bus, 1, 0, 0x00, 0, &x); break;
      case 2: if (!f2_rd8246(h, NULL)) return 1; break;
      case 3: if (!f2_rd8246(h, NULL)) return 1; f3_raw(h, f2_bus, 0, 0, 0x00, 0, &x); if (x == 0xFFFFFFFFu) ++lost; break;
      }
      f4_sec(h, f2_brb, 0, 0, &a); f4_sec(h, f2_rpb, f2_rpd, f2_rpf, &b);
      PC_SAY("  access returned %08X; IT8893 sec status %04X, root port sec status %04X", x, a >> 16, b >> 16);
      if (a & 0x20000000u) ++setb[i];
      if (b & 0x20000000u) ++setr[i];
      if (((a >> 16) & ~0x2220u) || ((b >> 16) & ~0x2000u)) ++other;
    }
  f2_clean(h);
  f4_clr(h, f2_brb, 0, 0); f4_clr(h, f2_rpb, f2_rpd, f2_rpf);
  PC_SAY("== first-read4: received-master-abort set afterwards (of %u)", reps);
  PC_SAY("  step                                 IT8893 S_RMA  root port S_RMA");
  for (i = 0; i < 4; ++i) PC_SAY("  %-36s %5u        %5u", nm[i], setb[i], setr[i]);
  PC_SAY("  D: the IT8888 read was lost (FFFFFFFF) %u of %u; other new status bits in %u steps", lost, reps, other);
  if (setb[1] == reps) {
    if (lost && setb[3] == lost) PC_SAY("reading: the lost read ran on bus 3 and nobody claimed it (master abort): the IT8888 ignored it");
    else if (lost && setb[3] == 0) PC_SAY("reading: the lost read never ended in a bus-3 master abort: the IT8893 dropped or answered it itself");
    else PC_SAY("reading: mixed, see the table");
  } else PC_SAY("reading: the empty-slot read did not set the IT8893 bit every time: the method does not work here");
  PC_SAY("both bits were left cleared (they were set before: %s, %s)",
         (s0b & 0x20000000u) ? "IT8893 yes" : "IT8893 no", (s0r & 0x20000000u) ? "root port yes" : "root port no");
  return 0;
}

/*
 * ddma-precheck watch <seconds> [rp=B:D.F] (added 2026-12-12): repeats only the
 * IT8888 identity reads every 250 ms and counts the times it does not answer.
 * Per sample: HAL path (IOCTL_IT8888_PCI_DUMPCFG of the IT8888, vendor/device)
 * and the driver's own-device path (IOCTL_IT8888_CFG_READ of 00h and 04h).
 * Config reads only.
 */
static int pc_watch(HANDLE h, unsigned secs, unsigned rb, unsigned rd, unsigned rf) {
  uint8_t rp[256], br[256], it[256];
  unsigned n = 0, bad_hal = 0, bad_own = 0, i, total = secs * 4;
  if (!pc_dump(h, (uint8_t)rb, (uint8_t)rd, (uint8_t)rf, rp) || !pc_dump(h, rp[0x19], 0, 0, br)) {
    PC_SAY("watch: cannot find the root port / IT8893; stopping"); return 1; }
  PC_SAY("watch: IT8888 expected at %u:0.0, %u samples 250 ms apart", br[0x19], total);
  for (i = 0; i < total; ++i) {
    IT8888_CFG_ACCESS a0, a4;
    DWORD r = 0;
    int hal, own;
    memset(it, 0, sizeof(it));
    hal = pc_dump(h, br[0x19], 0, 0, it) && rd32u(it, 0) == 0x88881283u;
    memset(&a0, 0, sizeof(a0)); a0.Offset = 0; a0.Width = 4; a0.Reserved = IT8888_CFG_FLAG_RAW;
    memset(&a4, 0, sizeof(a4)); a4.Offset = 4; a4.Width = 4; a4.Reserved = IT8888_CFG_FLAG_RAW;
    own = DeviceIoControl(h, IOCTL_IT8888_CFG_READ, &a0, sizeof(a0), &a0, sizeof(a0), &r, NULL) &&
          DeviceIoControl(h, IOCTL_IT8888_CFG_READ, &a4, sizeof(a4), &a4, sizeof(a4), &r, NULL) &&
          a0.Value == 0x88881283u;
    ++n;
    if (!hal) ++bad_hal;
    if (!own) ++bad_own;
    if (!hal || !own)
      PC_SAY("sample %u: HAL %s (00=%08X 04=%08X)  driver path %s (00=%08X 04=%08X)", i + 1, hal ? "ok" : "NO ANSWER",
             rd32u(it, 0), rd32u(it, 4), own ? "ok" : "NO ANSWER", a0.Value, a4.Value);
    else if ((i % 40) == 0)
      PC_SAY("sample %u: ok (04=%08X)", i + 1, a4.Value);
    Sleep(250);
  }
  PC_SAY("watch done: %u samples, HAL path failed %u, driver path failed %u", n, bad_hal, bad_own);
  return (bad_hal || bad_own) ? 3 : 0;
}

/*
 * aspm show|off|restore [bits] [rp=B:D.F] (added 2026-12-12): Active State
 * Power Management bits of ONE PCIe root port (default 0:28.3), Link Control
 * bits 1:0 only.
 *   show     read and decode Link Capabilities / Control / Status
 *   off      write Link Control back with bits 1:0 cleared, read back
 *   restore  write Link Control back with bits 1:0 = <bits> (default 3), read back
 * Reads: IOCTL_IT8888_PCI_DUMPCFG (as pci-dumpcfg).  The one write:
 * IOCTL_IT8888_PCI_CFGRW Write=1 width 2 (as pci-cfgwrite, used by
 * the old restore scripts on 0:28.3, removed 2026-12-20).  The driver writes it as
 * a read-modify-write of the whole dword 50h-53h, so Link Status (52h) is
 * written with its own value: its two RW1C bandwidth-status bits (14, 15) are
 * cleared if set; nothing else changes.  Nothing else is written, on no other
 * device.  Log: aspm-<mode>-<time>.log, flushed before the write.
 * Windows or the BIOS may set the bits again (e.g. on resume); a write that does
 * not stick is reported and is harmless.
 */
static const char *aspm_l0s[8] = {"<64ns", "64-128ns", "128-256ns", "256-512ns", "512ns-1us", "1-2us", "2-4us", ">4us"};
static const char *aspm_l1[8] = {"<1us", "1-2us", "2-4us", "4-8us", "8-16us", "16-32us", "32-64us", ">64us"};

/* aspm auto (2026-12-23, experiment): the driver switches the same two bits by
   itself, off while the card is in use and back after a quiet spell
   (IOCTL_IT8888_SET_ASPM, driver/aspm.c).  `aspm auto show` works while another
   program owns the card.  Returns 0 = read, -1 = the driver has no such mode. */
static int drv_aspm(HANDLE h, IT8888_ASPM *a) {
  DWORD r = 0;
  memset(a, 0, sizeof(*a));
  if (!DeviceIoControl(h, IOCTL_IT8888_GET_ASPM, NULL, 0, a, sizeof(*a), &r, NULL) ||
      r < sizeof(*a) || a->Version != IT8888_ASPM_VERSION)
    return -1;
  return 0;
}
static void print_aspm_auto(const IT8888_ASPM *a) {
  static const char *const bits[] = {"off", "L0s", "L1", "L0s+L1"};
  if (a->Flags & IT8888_ASPM_F_ROOT_PORT)
    printf("aspm auto: root port %u:%u.%u, link supports %s, ASPM to put back: %s\n", a->Bus, a->Device, a->Function,
           a->SupportBits ? bits[a->SupportBits & 3] : "no ASPM", bits[a->BaseBits & 3]);
  else
    printf("aspm auto: no PCIe root port found above the IT8888\n");
  if (a->Mode == IT8888_ASPM_MODE_AUTO)
    printf("aspm auto: ON: off after %u ms of use%s, back after %u ms quiet; card writes: %s; now %s, ASPM %s\n",
           (unsigned)a->BusyMs, a->BusyMs ? "" : " (before the first access)", (unsigned)a->IdleMs,
           (a->Options & IT8888_ASPM_OPT_IGNORE_WRITE) ? "ignore" : "wait",
           (a->Flags & IT8888_ASPM_F_IN_USE) ? "in use" : "quiet",
           (a->Flags & IT8888_ASPM_F_HELD_OFF) ? "held off" : "left on");
  else
    printf("aspm auto: not on%s%s\n", (a->Flags & IT8888_ASPM_F_FAILED) ? ": it STOPPED ITSELF, a switch did not take" : "",
           (a->Flags & IT8888_ASPM_F_HELD_OFF) ? "; ASPM is still off and goes back at the next safe moment" : "");
  printf("aspm auto: turned off %u, put back %u, failed %u; one switch takes %u us (worst %u); had to wait: DMA %u, "
         "card write %u, gap %u, stop %u\n", (unsigned)a->Offs, (unsigned)a->Ons, (unsigned)a->Fails,
         (unsigned)a->LastSwitchUs, (unsigned)a->MaxSwitchUs, (unsigned)a->WaitDma, (unsigned)a->WaitWrite,
         (unsigned)a->WaitGap, (unsigned)a->WaitStop);
}
static int aspm_ms(const char *s, uint32_t lo, uint32_t *out) {
  char *end = NULL;
  unsigned long v = strtoul(s, &end, 10);
  if (!isdigit((unsigned char)*s) || *end || v < lo || v > 600000ul) return 0;
  *out = (uint32_t)v;
  return 1;
}
static int cmd_aspm_auto(HANDLE h, int ac, char **av) {
  IT8888_ASPM a, q;
  DWORD r = 0, e;
  int i, off = 0, show = 0;
  if (drv_aspm(h, &a) != 0) {
    printf("aspm auto: this driver has no automatic ASPM: build and install it from this checkout\n");
    return 1;
  }
  memset(&q, 0, sizeof(q));
  q.Version = IT8888_ASPM_VERSION;
  q.Flags = IT8888_ASPM_SET_MODE;
  q.Mode = IT8888_ASPM_MODE_AUTO;
  q.BusyMs = 0;
  q.IdleMs = 1000;
  if (a.Mode == IT8888_ASPM_MODE_AUTO) { q.BusyMs = a.BusyMs; q.IdleMs = a.IdleMs; q.Options = a.Options; }
  for (i = 3; i < ac; ++i) {
    if (!strcmp(av[i], "show")) show = 1;
    else if (!strcmp(av[i], "off")) off = 1;
    else if (!strncmp(av[i], "busy=", 5) && aspm_ms(av[i] + 5, 0, &q.BusyMs)) {}
    else if (!strncmp(av[i], "idle=", 5) && aspm_ms(av[i] + 5, 1, &q.IdleMs)) {}
    else if (!strcmp(av[i], "writes=wait")) q.Options &= ~IT8888_ASPM_OPT_IGNORE_WRITE;
    else if (!strcmp(av[i], "writes=ignore")) q.Options |= IT8888_ASPM_OPT_IGNORE_WRITE;
    else if (!strcmp(av[i], "clear=counts")) q.Flags |= IT8888_ASPM_CLEAR_COUNTS;
    else {
      printf("aspm auto: unknown or out of range: %s\n"
             "usage: aspm auto [busy=ms] [idle=ms] [writes=wait|ignore] [clear=counts]   turn it on (or change it)\n"
             "       aspm auto off     stop, and put ASPM back\n"
             "       aspm auto show    no bus cycle; works while another program uses the card\n"
             "  busy   the card is in use this long before ASPM goes off: 0-600000, default 0 = before the first access\n"
             "  idle   the card is quiet this long before ASPM comes back: 1-600000, default 1000 (Windows rounds up to\n"
             "         its clock tick, usually 15.6 ms)\n"
             "  writes wait (default) = never switch between a card write and a card read plus the rule 6 gap;\n"
             "         ignore = switch there too\n"
             "  Lasts until the driver restarts or the PC reboots.\n", av[i]);
      return 2;
    }
  }
  if (!show) {
    if (off) { q.Mode = IT8888_ASPM_MODE_LEAVE; q.BusyMs = q.IdleMs = 0; }
    if (!DeviceIoControl(h, IOCTL_IT8888_SET_ASPM, &q, sizeof(q), &a, sizeof(a), &r, NULL) || r < sizeof(a)) {
      e = GetLastError();
      if (e == ERROR_NOT_SUPPORTED) {
        print_aspm_auto(&a);
        printf("aspm auto: NOT turned on: %s\n",
               !(a.Flags & IT8888_ASPM_F_ROOT_PORT) ? "no root port" : !a.SupportBits ? "this link has no ASPM (an ASM1083/1085 never has)"
               : "ASPM is off now and was off when the driver started, so there is nothing to put back. If `aspm off` did that, run `aspm restore` first");
      } else if (e == ERROR_SHARING_VIOLATION) {
        printf("aspm auto: another program is using the card: set it before that program starts\n");
        return 4;
      } else {
        printf("aspm auto: failed (error %lu)\n", e);
      }
      return 1;
    }
  }
  print_aspm_auto(&a);
  return (a.Flags & IT8888_ASPM_F_FAILED) ? 3 : 0;
}

static int cmd_aspm(HANDLE h, int ac, char **av) {
  unsigned rb = 0, rd = 28, rf = 3, bits = 3, ptr = 0, seen = 0;
  int rp_given = 0, rp_auto = 0;
  const char *mode = (ac > 2) ? av[2] : "show";
  uint8_t p[256];
  char logpath[MAX_PATH];
  SYSTEMTIME st;
  int i, wr;
  for (i = 3; i < ac; ++i) {
    if (_strnicmp(av[i], "rp=", 3) == 0) {
      if (isa8888_sscanf(av[i] + 3, "%u:%u.%u", &rb, &rd, &rf) != 3 || rb > 255 || rd > 31 || rf > 7) {
        fprintf(stderr, "rp= wants B:D.F, e.g. rp=0:28.3\n"); return 2; }
      rp_given = 1;
    } else {
      bits = (unsigned)strtoul(av[i], NULL, 0) & 3;
    }
  }
  /* 2026-12-17: without rp=, the root port above the IT8888 (bridge-path),
     not the reference machine's 0:28.3 */
  if (!rp_given) rp_auto = bp_root_port(h, &rb, &rd, &rf);
  if (strcmp(mode, "show") && strcmp(mode, "off") && strcmp(mode, "restore")) {
    puts("aspm show|off|restore [bits] [rp=B:D.F]   Link Control ASPM bits 1:0 of one root port (default: the root port above the IT8888)\n"
         "  off: clears bits 1:0; restore: sets bits 1:0 to <bits> (default 3 = L0s+L1); everything else written back unchanged\n"
         "aspm auto [busy=ms] [idle=ms] | off | show   the driver does it: off while the card is in use, back when it is quiet");
    return 2;
  }
  wr = strcmp(mode, "show") != 0;
  GetLocalTime(&st);
  snprintf(logpath, sizeof(logpath), "aspm-%s-%04u%02u%02u-%02u%02u%02u.log", mode, st.wYear, st.wMonth, st.wDay,
           st.wHour, st.wMinute, st.wSecond);
  ddst_log = CreateFileA(logpath, FILE_APPEND_DATA, FILE_SHARE_READ, NULL, OPEN_ALWAYS,
                         FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH, NULL);
  ddst_flush = 1;
  QueryPerformanceFrequency(&ddst_qpf);
  QueryPerformanceCounter(&ddst_t0);
  ddst_say("aspm %s %u:%u.%u %04u-%02u-%02u %02u:%02u:%02u", mode, rb, rd, rf, st.wYear, st.wMonth, st.wDay,
           st.wHour, st.wMinute, st.wSecond);
  if (!rp_given)
    ddst_say("root port %u:%u.%u: %s", rb, rd, rf, rp_auto ? "found above the IT8888 (bridge-path)" : "the path was not found, so the old default 0:28.3");
  if (!pc_dump(h, (uint8_t)rb, (uint8_t)rd, (uint8_t)rf, p)) { ddst_say("cannot read %u:%u.%u", rb, rd, rf); goto out; }
  if (rd16u(p, 6) & 0x10)
    for (ptr = p[0x34] & 0xFC; ptr >= 0x40 && p[ptr] != 0x10 && seen < 48; ptr = p[ptr + 1] & 0xFC, ++seen) {}
  if (ptr < 0x40 || ptr > 0xEC || p[ptr] != 0x10) { ddst_say("no PCIe capability; nothing done"); goto out; }
  {
    unsigned type = (rd16u(p, ptr + 2) >> 4) & 0xF;
    uint32_t lcap = rd32u(p, ptr + 0xC);
    uint16_t lctl = rd16u(p, ptr + 0x10), lsts = rd16u(p, ptr + 0x12), want, after;
    IT8888_PCI_CFG_RW rw;
    DWORD r = 0;
    ddst_say("%04X:%04X PCIe cap @%02X, port type %u%s", rd16u(p, 0), rd16u(p, 2), ptr, type, type == 4 ? " (root port)" : "");
    ddst_say("link cap %08X: port %u, max x%u gen%u, ASPM support %u, L0s exit %s, L1 exit %s", lcap, lcap >> 24,
             (lcap >> 4) & 0x3F, lcap & 0xF, (lcap >> 10) & 3, aspm_l0s[(lcap >> 12) & 7], aspm_l1[(lcap >> 15) & 7]);
    ddst_say("link control @%02X = %04X: ASPM=%u (%s), common clock=%u; link status %04X: x%u gen%u",
             ptr + 0x10, lctl, lctl & 3, (lctl & 3) == 0 ? "off" : (lctl & 3) == 1 ? "L0s" : (lctl & 3) == 2 ? "L1" : "L0s+L1",
             (lctl >> 6) & 1, lsts, (lsts >> 4) & 0x3F, lsts & 0xF);
    if (!wr) goto out;
    if (type != 4) { ddst_say("not a root port: refusing to write"); goto out; }
    want = (uint16_t)((lctl & ~3u) | (strcmp(mode, "off") == 0 ? 0u : bits));
    if (want == lctl) { ddst_say("already %04X: nothing written", lctl); goto out; }
    ddst_say("writing link control %04X -> %04X (only bits 1:0 differ)", lctl, want);
    memset(&rw, 0, sizeof(rw));
    rw.Bus = (uint8_t)rb; rw.Device = (uint8_t)rd; rw.Function = (uint8_t)rf;
    rw.Offset = (uint8_t)(ptr + 0x10); rw.Width = 2; rw.Value = want; rw.Write = 1;
    if (!DeviceIoControl(h, IOCTL_IT8888_PCI_CFGRW, &rw, sizeof(rw), &rw, sizeof(rw), &r, NULL)) {
      ddst_say("write failed (error %lu)", GetLastError()); goto out; }
    memset(&rw, 0, sizeof(rw));
    rw.Bus = (uint8_t)rb; rw.Device = (uint8_t)rd; rw.Function = (uint8_t)rf;
    rw.Offset = (uint8_t)(ptr + 0x10); rw.Width = 2;
    if (!DeviceIoControl(h, IOCTL_IT8888_PCI_CFGRW, &rw, sizeof(rw), &rw, sizeof(rw), &r, NULL)) {
      ddst_say("read-back failed (error %lu)", GetLastError()); goto out; }
    after = (uint16_t)rw.Value;
    ddst_say("read back %04X: ASPM=%u %s", after, after & 3,
             after == want ? "(took)" : "(did NOT stick: the port keeps its value; harmless)");
    ddst_say("to undo: it8888ctl aspm restore %u", lctl & 3);
  }
out:
  {
    IT8888_ASPM a;
    if (drv_aspm(h, &a) == 0 && a.Mode == IT8888_ASPM_MODE_AUTO)
      ddst_say("note: automatic ASPM is on (`aspm auto show`): the driver changes these bits again as the card is used");
  }
  ddst_say("log %s", ddst_log != INVALID_HANDLE_VALUE ? logpath : "(none)");
  if (ddst_log != INVALID_HANDLE_VALUE) { CloseHandle(ddst_log); ddst_log = INVALID_HANDLE_VALUE; }
  return 0;
}
/* the same registers through the driver's own-device path (IOCTL_IT8888_CFG_READ:
   WDF bus interface GetBusData from pci.sys, what init/cfgread/cfgwrite use) */
static HANDLE pc_h;
static void pc_ownpath(void) {
  static const uint8_t offs[] = {0x00, 0x04, 0x40, 0x44, 0x48, 0x4C, 0x50, 0x54, 0x58, 0x5C, 0x60};
  char line[200];
  size_t n = 0;
  unsigned i;
  cfg_settle(pc_h);
  for (i = 0; i < sizeof(offs); ++i) {
    IT8888_CFG_ACCESS a;
    DWORD r = 0;
    memset(&a, 0, sizeof(a));
    a.Offset = offs[i]; a.Width = 4;
    if (DeviceIoControl(pc_h, IOCTL_IT8888_CFG_READ, &a, sizeof(a), &a, sizeof(a), &r, NULL))
      n += (size_t)snprintf(line + n, sizeof(line) - n, " %02X=%08X", offs[i], a.Value);
    else
      n += (size_t)snprintf(line + n, sizeof(line) - n, " %02X=err%lu", offs[i], GetLastError());
    if (n >= sizeof(line)) break;
  }
  PC_SAY("IT8888 via the driver's own-device path (bus interface):%s", line);
}

static int cmd_ddma_precheck(HANDLE h, int ac, char **av) {
  uint8_t rp[256], br[256], it[256];
  unsigned rb = 0, rd = 28, rf = 3;
  char label[40] = "", logpath[MAX_PATH];
  int i;
  pc_win wr, wb = {0};   /* wb: read only after a bridge was found */
  uint16_t crp = 0, cbr = 0, cit = 0;
  const char *bn = "IT8893";
  SYSTEMTIME st;
  unsigned watch = 0, first = 0, first2 = 0, first3 = 0, first4 = 0;
  int rp_given = 0, rp_auto = 0;
  i = 2;
  if (ac > 2 && !strcmp(av[2], "first-read4")) {
    if (ac < 4 || strcmp(av[3], "clear-rma")) {
      puts("ddma-precheck first-read4 clear-rma [reps]: clears the received-master-abort status bit of the\n"
           "IT8893 and the root port (W1C) to see which accesses set it again.  Give the word clear-rma.");
      return 2;
    }
    first4 = (ac > 4 && isdigit((unsigned char)av[4][0])) ? (unsigned)strtoul(av[4], NULL, 0) : 3;
    if (first4 < 1) first4 = 1;
    if (first4 > 20) first4 = 20;
    snprintf(label, sizeof(label), "%s", "first-read4");
    i = (ac > 4 && isdigit((unsigned char)av[4][0])) ? 5 : 4;
  }
  else if (ac > 2 && !strcmp(av[2], "first-read3")) {
    first3 = (ac > 3 && isdigit((unsigned char)av[3][0])) ? (unsigned)strtoul(av[3], NULL, 0) : 3;
    if (first3 < 1) first3 = 1;
    if (first3 > 20) first3 = 20;
    snprintf(label, sizeof(label), "%s", "first-read3");
    i = (ac > 3 && isdigit((unsigned char)av[3][0])) ? 4 : 3;
  }
  else if (ac > 2 && !strcmp(av[2], "first-read2")) {
    first2 = (ac > 3 && isdigit((unsigned char)av[3][0])) ? (unsigned)strtoul(av[3], NULL, 0) : 3;
    if (first2 < 1) first2 = 1;
    if (first2 > 20) first2 = 20;
    snprintf(label, sizeof(label), "%s", "first-read2");
    i = (ac > 3 && isdigit((unsigned char)av[3][0])) ? 4 : 3;
  }
  else if (ac > 2 && !strcmp(av[2], "first-read")) {
    first = (ac > 3 && isdigit((unsigned char)av[3][0])) ? (unsigned)strtoul(av[3], NULL, 0) : 5;
    if (first < 1) first = 1;
    if (first > 50) first = 50;
    snprintf(label, sizeof(label), "%s", "first-read");
    i = (ac > 3 && isdigit((unsigned char)av[3][0])) ? 4 : 3;
  }
  else if (ac > 2 && !strcmp(av[2], "watch")) {
    watch = (ac > 3) ? (unsigned)strtoul(av[3], NULL, 0) : 60;
    if (watch < 1) watch = 1;
    if (watch > 3600) watch = 3600;
    snprintf(label, sizeof(label), "%s", "watch");
    i = (ac > 3) ? 4 : 3;
  }
  for (; i < ac; ++i) {
    if (_strnicmp(av[i], "rp=", 3) == 0) {
      if (isa8888_sscanf(av[i] + 3, "%u:%u.%u", &rb, &rd, &rf) != 3 || rb > 255 || rd > 31 || rf > 7) {
        fprintf(stderr, "rp= wants B:D.F, e.g. rp=0:28.3\n"); return 2; }
      rp_given = 1;
    } else if (!strcmp(av[i], "help") || !strcmp(av[i], "-h")) {
      puts("ddma-precheck [label] [rp=B:D.F]  |  ddma-precheck watch <seconds>  |  ddma-precheck first-read [reps]  |  ddma-precheck first-read2 [reps]  |  ddma-precheck first-read3 [reps]  |  ddma-precheck first-read4 clear-rma [reps]\n  snapshot/watch: read-only PCI config; first-read/first-read2 add normal GUS PIO (no DMA);\n  first-read2 also writes IT8888 64h (disabled I/O space 3) and restores it to 0.\n  PCI config snapshot of the root port (default 0:28.3),\n"
           "  the IT8893 behind it and the IT8888 behind that; prints and writes ddma-precheck[-label]-<time>.log");
      return 0;
    } else if (!watch && !first && !first2 && !first3 && !first4) {
      size_t j, k = 0;
      for (j = 0; av[i][j] && k < sizeof(label) - 1; ++j) {
        char c = av[i][j];
        label[k++] = (char)((isalnum((unsigned char)c) || c == '-' || c == '_') ? c : '_');
      }
      label[k] = 0;
    }
  }
  GetLocalTime(&st);
  snprintf(logpath, sizeof(logpath), "ddma-precheck%s%s-%04u%02u%02u-%02u%02u%02u.log", label[0] ? "-" : "", label,
           st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
  ddst_log = CreateFileA(logpath, FILE_APPEND_DATA, FILE_SHARE_READ, NULL, OPEN_ALWAYS,
                         FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH, NULL);
  if (ddst_log == INVALID_HANDLE_VALUE) fprintf(stderr, "cannot create %s (printing only)\n", logpath);
  ddst_flush = 1;
  pc_flags = 0;
  pc_h = h;
  QueryPerformanceFrequency(&ddst_qpf);
  QueryPerformanceCounter(&ddst_t0);
  /* 2026-12-17: without rp=, the root port above the IT8888 (one GET_INFO for
     its bus, config reads only), not the reference machine's 0:28.3 */
  if (!rp_given) rp_auto = bp_root_port(h, &rb, &rd, &rf);
  else { uint8_t ib = 0; (void)bp_itbus(h, &ib); }   /* the IT8888's device number */
  PC_SAY("ddma-precheck %s %04u-%02u-%02u %02u:%02u:%02u (%s)", label,
         st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond,
         first4 ? "PCI config reads, read 8246, and W1C clears of the received-master-abort bits" : (first || first2 || first3) ? "PCI config reads plus normal GUS PIO stimuli, no DMA" : "read-only: PCI config reads only");
  {
    char m[200];
    int re = ddst_reinstalled(h, m, sizeof(m));
    PC_SAY("driver: %s", m);
    if (re == 1) PC_FLAG("the driver was (re)installed after this power-on, or the card was not reset after a hibernation or Fast Startup");
  }
  if (watch || first || first2 || first3 || first4) {
    int wrc = watch ? pc_watch(h, watch, rb, rd, rf) : first4 ? pc_first_read4(h, first4, rb, rd, rf) : first3 ? pc_first_read3(h, first3, rb, rd, rf)
            : first2 ? pc_first_read2(h, first2, rb, rd, rf)
                                                              : pc_first_read(h, first, rb, rd, rf);
    PC_SAY("log %s", ddst_log != INVALID_HANDLE_VALUE ? logpath : "(none)");
    if (ddst_log != INVALID_HANDLE_VALUE) { CloseHandle(ddst_log); ddst_log = INVALID_HANDLE_VALUE; }
    return wrc;
  }

  if (!rp_given)
    PC_SAY("root port %u:%u.%u: %s", rb, rd, rf, rp_auto ? "found above the IT8888 (bridge-path)" : "the path was not found, so the old default 0:28.3");
  /* 1. root port */
  if (!pc_dump(h, (uint8_t)rb, (uint8_t)rd, (uint8_t)rf, rp)) { PC_SAY("cannot read root port %u:%u.%u", rb, rd, rf); goto done; }
  PC_SAY("== root port %u:%u.%u  %04X:%04X class %02X%02X%02X header %02X", rb, rd, rf, rd16u(rp, 0), rd16u(rp, 2),
         rp[0x0B], rp[0x0A], rp[0x09], rp[0x0E]);
  if ((rp[0x0E] & 0x7F) != 1) { PC_SAY("%u:%u.%u is not a bridge; stopping", rb, rd, rf); goto done; }
  crp = pc_cmdsts("RP", rp);
  pc_type1("RP", rp, &wr);
  pc_caps("RP", rp);

  /* 2. device 0 on the root port's secondary bus (the IT8893) */
  if (!pc_dump(h, rp[0x19], 0, 0, br)) { PC_SAY("nothing at %u:0.0 (the root port's secondary bus)", rp[0x19]); goto flags; }
  PC_SAY("== bus %u dev 0 (root port's secondary)  %04X:%04X class %02X%02X%02X prog-if %02X header %02X", rp[0x19],
         rd16u(br, 0), rd16u(br, 2), br[0x0B], br[0x0A], br[0x09], br[0x09], br[0x0E]);
  /* 2026-12-17: the IT8893 (reference machine) or an ASM1083 adapter */
  if (rd16u(br, 0) == 0x1B21 && rd16u(br, 2) == 0x1080) bn = "ASM1083";
  else if (rd16u(br, 0) != 0x1283 || rd16u(br, 2) != 0x8893) { bn = "BRIDGE"; PC_SAY("%u:0.0 is neither the IT8893 (1283:8893) nor an ASM1083 (1B21:1080); decoded as a plain bridge", rp[0x19]); }
  if ((br[0x0E] & 0x7F) != 1) { PC_SAY("%u:0.0 is not a bridge; stopping", rp[0x19]); goto flags; }
  cbr = pc_cmdsts(bn, br);
  pc_type1(bn, br, &wb);
  pc_caps(bn, br);
  if (!strcmp(bn, "IT8893")) pc_it8893(br);
  else if (!strcmp(bn, "ASM1083")) bp_asm108x(br);

  /* 3. device 0 on the IT8893's secondary bus (the IT8888); empty slots are not probed */
  {
    int got = 0, t;
    for (t = 1; t <= 5 && !got; ++t) {
      got = pc_dump(h, br[0x19], bp_it_dev, bp_it_fn, it);
      if (!got) { PC_SAY("try %d/5: no answer from %u:%u.%u through the HAL path", t, br[0x19], bp_it_dev, bp_it_fn); if (t < 5) Sleep(100); }
    }
    pc_ownpath();
    if (!got) { PC_SAY("nothing at %u:0.0 (the IT8893's secondary bus) after 5 tries; other slots not probed", br[0x19]); goto flags; }
  }
  PC_SAY("== bus %u dev 0 (%s's secondary)  %04X:%04X class %02X%02X%02X header %02X", br[0x19], bn, rd16u(it, 0),
         rd16u(it, 2), it[0x0B], it[0x0A], it[0x09], it[0x0E]);
  if (rd16u(it, 0) != 0x1283 || rd16u(it, 2) != 0x8888) { PC_FLAG("expected the IT8888 (1283:8888) at %u:0.0", br[0x19]); goto flags; }
  cit = pc_cmdsts("IT8888", it);
  pc_it8888(it);

flags:
  PC_SAY("== summary");
  PC_SAY("bus master: root port=%u %s=%u IT8888=%u; I/O enable: %u %u %u; memory enable: %u %u %u",
         (crp >> 2) & 1, bn, (cbr >> 2) & 1, (cit >> 2) & 1, crp & 1, cbr & 1, cit & 1, (crp >> 1) & 1, (cbr >> 1) & 1, (cit >> 1) & 1);
  if (!(crp & 1)) PC_FLAG("root port I/O enable is OFF: no PIO reaches the card");
  if (wr.io_on && pc_in(xl_alias, wr.iob, wr.iol) && pc_in(xl_alias + 0xFFF, wr.iob, wr.iol))
    PC_SAY("root port I/O window covers %04X-%04X", xl_alias, xl_alias + 0xFFF);
  else
    PC_FLAG("root port I/O window does not cover %04X-%04X", xl_alias, xl_alias + 0xFFF);
  pc_isa_check("RP", &wr);
  if (wr.bc & 8) PC_FLAG("root port has VGA Enable set");
  pc_upstream_check("RP", &wr, crp);
  if (cbr) {
    int sub = br[0x09] == 1 || (!strcmp(bn, "ASM1083") && (br[0x40] & 0x40));
    if (wb.io_on && pc_in(xl_alias, wb.iob, wb.iol) && pc_in(xl_alias + 0xFFF, wb.iob, wb.iol))
      PC_SAY("%s I/O window covers %04X-%04X", bn, xl_alias, xl_alias + 0xFFF);
    else if (sub)
      PC_SAY("%s I/O window does NOT cover %04X-%04X (%s %08X-%08X); it is in subtractive (legacy) mode, so it forwards them anyway",
             bn, xl_alias, xl_alias + 0xFFF, wb.io_on ? "open" : "closed", wb.iob, wb.iol);
    else
      PC_FLAG("%s I/O window does NOT cover %04X-%04X (%s %08X-%08X) and it decodes positively: PIO would not pass it (`it8888ctl bridge-open`)",
              bn, xl_alias, xl_alias + 0xFFF, wb.io_on ? "open" : "closed", wb.iob, wb.iol);
    if (!(cbr & 1)) PC_FLAG("%s I/O enable is OFF", bn);
    pc_isa_check(bn, &wb);
    if (wb.bc & 8) PC_FLAG("%s has VGA Enable set", bn);
    pc_upstream_check(bn, &wb, cbr);
  }
  if (cit && !(cit & 4)) PC_FLAG("IT8888 bus master is OFF: it cannot do DDMA");
  pc_vga_scan(h);
done:
  PC_SAY("ddma-precheck done: %d FLAG line(s); log %s", pc_flags, ddst_log != INVALID_HANDLE_VALUE ? logpath : "(none)");
  if (ddst_log != INVALID_HANDLE_VALUE) { CloseHandle(ddst_log); ddst_log = INVALID_HANDLE_VALUE; }
  return 0;
}
/* alive (2026-12-13): "is the bridge alive after a restart?"  The only
   hardware access is up to three raw config reads of the IT8888's 00h
   (IOCTL_IT8888_CFG_READ with IT8888_CFG_FLAG_RAW: one GetBusData each, no
   settle read, no card I/O, no DDMA window, no write).  Read 2 and 3 happen
   only when the read before was fast.  Opening the device does nothing on
   the bus (the driver has no file-create callback).  A slow read (20 ms or
   more) or a refusal stops at once: STILL WEDGED, power off.  ALIVE needs a
   fast read of 1283:8888.  Exit 0 alive, 3 still wedged, 4 busy (another
   program owns the driver: error 32, not a wedge), 1 error. */
static int cmd_alive(HANDLE h) {
  int k, good = 0;
  char bt[80] = "";
  {
    ULONGLONG up = GetTickCount64();
    FILETIME ft; ULARGE_INTEGER u; SYSTEMTIME st, lt;
    GetSystemTimeAsFileTime(&ft);
    u.LowPart = ft.dwLowDateTime; u.HighPart = ft.dwHighDateTime;
    u.QuadPart -= up * 10000ull;
    ft.dwLowDateTime = u.LowPart; ft.dwHighDateTime = u.HighPart;
    if (FileTimeToSystemTime(&ft, &st) && SystemTimeToTzSpecificLocalTime(NULL, &st, &lt))
      snprintf(bt, sizeof(bt), "%04u-%02u-%02u %02u:%02u:%02u", lt.wYear, lt.wMonth, lt.wDay, lt.wHour, lt.wMinute, lt.wSecond);
  }
  QueryPerformanceFrequency(&ddst_qpf);   /* sbst_ms() is NaN without these, and NaN >= 20 is false */
  QueryPerformanceCounter(&ddst_t0);
  r6_spun_ms = 0.0;
  {
    IT8888_SAFETY sf;
    if (drv_safety(h, &sf) == 0 && (sf.Reserved[0] & IT8888_CFGLOCK_LOCKED)) {
      printf("alive: the driver's config lock is closed (ASM1083, a card was accessed): a config read would freeze the PC, "
             "so none is sent and alive cannot test the IT8888.\n"
             "alive: card I/O still works in this state. To get config access back: `it8888ctl bridge-reset`, then init and the windows again.\n");
      fflush(stdout);
      return 5;
    }
  }
  printf("alive: this boot started about %s; up to 3 raw config reads of the IT8888 00h, nothing else\n", bt);
  for (k = 1; k <= 3; ++k) {
    IT8888_CFG_ACCESS ca;
    DWORD r = 0;
    double t0, dt;
    BOOL ok;
    memset(&ca, 0, sizeof(ca)); ca.Offset = 0; ca.Width = 4; ca.Reserved = IT8888_CFG_FLAG_RAW;
    t0 = sbst_ms();
    ok = DeviceIoControl(h, IOCTL_IT8888_CFG_READ, &ca, sizeof(ca), &ca, sizeof(ca), &r, NULL);
    dt = sbst_ms() - t0;
    if (!(dt >= 0.0 && dt < 1.0e9)) dt = 1.0e9;   /* a broken timer counts as slow, never as fast */
    if (!ok) {
      DWORD e = GetLastError();
      printf("alive: read %d refused (error %lu) after %.3f ms\n", k, e, dt);
      if (e == ERROR_SHARING_VIOLATION) {   /* 2026-12-14: the one-owner rule, not a wedge */
        IT8888_STATE st;
        if (drv_state(h, &st) == 0 && (st.Flags & IT8888_STATE_OWNED))
          printf("BUSY: the it8888vdma driver is in use by another program (pid %u); the read never reached the bus. "
                 "Close that program and run alive again. This is NOT a wedge: no power-off needed for this.\n", (unsigned)st.OwnerProcessId);
        else
          printf("BUSY: the it8888vdma driver is in use by another program; the read never reached the bus. "
                 "Close that program and run alive again. This is NOT a wedge: no power-off needed for this.\n");
        fflush(stdout);
        return 4;
      }
      printf("STILL WEDGED (the driver refused the read): run nothing else; power off at the wall for 30 s\n");
      fflush(stdout);
      return 3;
    }
    printf("alive: read %d: 00h = %08X in %.3f ms\n", k, (unsigned)ca.Value, dt);
    fflush(stdout);
    if (dt >= SBST_SLOW_MS) {
      printf("STILL WEDGED (read %d took %.1f ms; a healthy read takes well under 1 ms): run nothing else; power off at the wall for 30 s\n", k, dt);
      fflush(stdout);
      return 3;
    }
    if (ca.Value == 0x88881283u) { good = 1; break; }
    if (ca.Value == 0xFFFFFFFFu && k == 1) {
      printf("alive:   fast FFFFFFFF on read 1 (the known lost first config cycle after card I/O): one more read\n");
      continue;
    }
    printf("alive:   unexpected value (1283:8888 expected)\n");
  }
  if (good) {
    printf("ALIVE: the IT8888 answers config reads at normal speed (this says nothing about the card)\n");
    return 0;
  }
  printf("STILL WEDGED (no fast read of 1283:8888 in 3 tries): run nothing else; power off at the wall for 30 s\n");
  return 3;
}

/* ---- floppy commands: thin wrappers on the core floppy engine ------------
   2026-12-20: fdc-read, fdc-image, fdc-write-test and fdc-write-image used to
   carry their own copy of the FDC sequence.  The sequence now lives once, in
   software/core/cards/isa8888_floppy.c (the same code DOSBox-X's live A:
   runs), on the core's win32 backend (it8888ctl_core.c).  What stays here:
   arguments, the driver preflight, the image file, Ctrl-C, the console and
   log lines.  The card rules are the core's: a timed gate read before every
   arm and finish, 00h into the 8237 command register, MSR polled every 3 ms
   while DMA runs, any access of 20 ms or more stops all card access for good
   (no finish: power off at the wall). */

/* 2026-12-14 07:38: Ctrl-C during fdc-image left channel 2 armed (abandoned
   arm, wall power-off).  Ctrl-C only asks; the loop stops between core calls,
   each of which ends with the channel finished. */
static volatile LONG fdc_stop_req;
static BOOL WINAPI fdc_ctrl(DWORD t) {
  if (t == CTRL_C_EVENT || t == CTRL_BREAK_EVENT) {
    if (!fdc_stop_req) fputs("\n  Ctrl-C: stopping after the current transfer finishes (do not close the window)\n", stdout);
    fdc_stop_req = 1;
    return TRUE;
  }
  return FALSE;
}

/* The core's lines go to the log; a stop reason also to the console. */
static void fdc_core_log(void *ctx, const char *m) {
  int keep = ddst_console;
  (void)ctx;
  if (strstr(m, "no more card access")) { fdc_dead = 1; ddst_console = 1; }
  ddst_say("%s", m);
  ddst_console = keep;
}

/* Log file only, a stop reason also on the console. */
static void fdc_detail_log(void *ctx, const char *m) {
  int keep = ddst_console;
  ddst_console = 0;
  fdc_core_log(ctx, m);
  ddst_console = keep;
}

typedef struct fdc_run {
  isa8888_backend be;
  isa8888_floppy *f;
  int be_open;
} fdc_run;

static int fdc_log_open(const char *logpath) {
  ddst_log = CreateFileA(logpath, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS,
                         FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH, NULL);
  if (ddst_log == INVALID_HANDLE_VALUE) { fprintf(stderr, "cannot create %s\n", logpath); return 1; }
  ddst_flush = 1; ddst_console = 1;
  sbst_dead = 0; sbst_nowin = 0; fdc_dead = 0;
  QueryPerformanceFrequency(&ddst_qpf);
  QueryPerformanceCounter(&ddst_t0);
  return 0;
}
static void fdc_log_close(void) {
  ddst_console = 1;
  if (ddst_log != INVALID_HANDLE_VALUE) { CloseHandle(ddst_log); ddst_log = INVALID_HANDLE_VALUE; }
}

/* Preflight on it8888ctl's own handle (hardware-free calls only, so it never
   becomes the driver's owner), then the core backend.  need = the DMA channels
   the command arms (bit 2 = the floppy's).  0 = ready; nothing reached the card
   otherwise. */
static int fdc_preflight(HANDLE h, fdc_run *r, unsigned need, int force) {
  IT8888_STATE ds;
  char msg[512], err[400];
  memset(r, 0, sizeof(*r));
  {
    int re = ddst_reinstalled(h, msg, sizeof(msg));
    ddst_say("preflight: %s", msg);
    (void)ddst_features(h);
    if (re != 0 && !force) { ddst_say("refusing: see the line above (driver reinstalled after this power-on, or a start from hibernation or Fast Startup without a card reset, or cannot tell); force=1 to run anyway"); return 1; }
  }
  if (drv_state(h, &ds) != 0) { ddst_say("refusing: this driver has no GET_STATE"); return 1; }
  if ((need & 0x04u) && !(ds.ChannelAllowMask & 0x04u)) {
    ddst_say("refusing: channel 2 is not in the driver's allow mask (%02X): `it8888ctl setup` allows it when a floppy controller answers", (unsigned)ds.ChannelAllowMask);
    return 1;
  }
  if ((ds.ChannelAllowMask & need) != need) {
    ddst_say("refusing: the driver's allow mask is %02X and this needs %02X: `it8888ctl setup` allows both when the floppy controller and the PicoGUS answer", (unsigned)ds.ChannelAllowMask, need);
    return 1;
  }
  if (ds.Flags & (IT8888_STATE_ARMED | IT8888_STATE_ABANDONED)) { ddst_say("refusing: the driver reports a channel armed; power off first. Nothing was sent."); return 1; }
  if (ctl_core_open(&r->be, err, sizeof(err)) != 0) { ddst_say("refusing: %s", err); return 1; }
  r->be_open = 1;
  return 0;
}
/* The same and the floppy engine. */
static int fdc_start(HANDLE h, fdc_run *r, const char *geo, unsigned base, unsigned retries, int force) {
  isa8888_floppy_opts fo;
  char err[400];
  if (fdc_preflight(h, r, 0x04u, force)) return 1;
  base = xl_real((uint16_t)base);   /* the core talks to the driver itself */
  memset(&fo, 0, sizeof(fo));
  fo.base = (uint16_t)base;
  fo.geometry = geo;
  fo.retries = retries;
  fo.log = fdc_core_log;
  r->f = isa8888_floppy_create(&r->be, &fo, err, sizeof(err));
  if (!r->f) { ddst_say("refusing: %s", err); ctl_core_close(&r->be); r->be_open = 0; return 1; }
  ddst_say("core: floppy engine on %s, %s, FDC at %04X", ctl_core_kind(), isa8888_floppy_geometry(r->f)->short_name, base);
  return 0;
}
static void fdc_end(fdc_run *r) {
  if (r->f) isa8888_floppy_destroy(r->f);   /* motor off (a read after the DOR write), unless stopped */
  if (r->be_open) ctl_core_close(&r->be);
  r->f = NULL; r->be_open = 0;
}
static const char *fdc_code_name(int rc) {
  switch (rc) {
  case ISA8888_FLOPPY_OK: return "OK";
  case ISA8888_FLOPPY_BAD_DATA: return "CRC error";
  case ISA8888_FLOPPY_NOT_FOUND: return "not found";
  case ISA8888_FLOPPY_FAILED: return "FDC error";
  case ISA8888_FLOPPY_STOPPED: return "STOPPED (slow or refused access)";
  case ISA8888_FLOPPY_BAD_ARG: return "bad argument";
  case ISA8888_FLOPPY_PROTECTED: return "write protected";
  case ISA8888_FLOPPY_VERIFY: return "read back failed";
  default: return "?";
  }
}
#define FDC_POWER_OFF "a slow or refused access: power off at the wall for 30 s before anything else"

static int fdc_common_arg(const char *a, char *geo, size_t geolen, unsigned *base, char *logpath, int *force) {
  if (!strncmp(a, "geom=", 5)) { snprintf(geo, geolen, "%s", a + 5); return 1; }
  if (!strncmp(a, "base=", 5)) { *base = u32(a + 5); return 1; }
  if (!strncmp(a, "log=", 4)) { snprintf(logpath, MAX_PATH, "%s", a + 4); return 1; }
  if (!strncmp(a, "force=", 6)) { *force = (int)u32(a + 6); return 1; }
  return 0;
}

/* ---- fdc-read: one sector, its bytes on the console ---- */
static int cmd_fdc_read(HANDLE h, int ac, char **av) {
  unsigned base = 0x87F0, lba = 0, c = 0, hd = 0, s = 1, have_chs = 0, retries = 5, i;
  int force = 0, a, rc = 1, k;
  uint8_t sec[512];
  char logpath[MAX_PATH] = "", outpath[MAX_PATH] = "", geo[16] = "360k";
  fdc_run r;
  for (a = 2; a < ac; ++a) {
    if (fdc_common_arg(av[a], geo, sizeof(geo), &base, logpath, &force)) continue;
    if (!strncmp(av[a], "chs=", 4)) { if (isa8888_sscanf(av[a] + 4, "%u:%u:%u", &c, &hd, &s) != 3) { fprintf(stderr, "chs=C:H:S\n"); return 2; } have_chs = 1; }
    else if (!strncmp(av[a], "out=", 4)) snprintf(outpath, sizeof(outpath), "%s", av[a] + 4);
    else if (!strncmp(av[a], "retries=", 8)) retries = u32(av[a] + 8);
    else if (isdigit((unsigned char)av[a][0])) lba = u32(av[a]);
    else {
      fprintf(stderr, "fdc-read [lba | chs=C:H:S] [geom=360k|360k-250|320k|320k-250|1200k] [out=file.bin] [retries=5] [base=0x87F0] [log=path]\n"
                      "  one 512-byte sector through the core floppy engine (its track is read in one arm)\n");
      return 2;
    }
  }
  {
    const isa8888_fdc_geometry *g = isa8888_fdc_geometry_by_name(geo);
    if (!g) { fprintf(stderr, "geom must be 360k, 360k-250, 320k, 320k-250 or 1200k\n"); return 2; }
    if (have_chs) {
      if (!isa8888_fdc_chs_valid(g, c, hd, s)) { fprintf(stderr, "chs=%u:%u:%u is not on a %s disk\n", c, hd, s, geo); return 2; }
      lba = isa8888_fdc_chs_to_lba(g, c, hd, s);
    } else if (isa8888_fdc_lba_to_chs(g, lba, (uint32_t *)&c, (uint32_t *)&hd, (uint32_t *)&s) != 0) {
      fprintf(stderr, "lba %u is not on a %s disk\n", lba, geo); return 2;
    }
  }
  if (!logpath[0]) {
    SYSTEMTIME st;
    GetLocalTime(&st);
    snprintf(logpath, sizeof(logpath), "fdc-read-%04u%02u%02u-%02u%02u%02u.log", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
  }
  if (fdc_log_open(logpath)) return 1;
  ddst_say("fdc-read: lba %u (C/H/S %u/%u/%u), %s, FDC at %04X, log %s", lba, c, hd, s, geo, base, logpath);
  if (fdc_start(h, &r, geo, base, retries, force)) goto out;
  ddst_console = 0;
  k = isa8888_floppy_read(r.f, lba, sec);
  ddst_console = 1;
  if (k == ISA8888_FLOPPY_OK || k == ISA8888_FLOPPY_BAD_DATA) {
    for (i = 0; i < 512u; i += 16u) {
      unsigned j;
      char line[100];
      int n = snprintf(line, sizeof(line), "%03X:", i);
      for (j = 0; j < 16u; ++j) n += snprintf(line + n, sizeof(line) - (size_t)n, " %02X", sec[i + j]);
      n += snprintf(line + n, sizeof(line) - (size_t)n, "  ");
      for (j = 0; j < 16u; ++j) line[n++] = (char)(sec[i + j] >= 0x20 && sec[i + j] < 0x7F ? sec[i + j] : '.');
      line[n] = 0;
      ddst_say("%s", line);
    }
    if (outpath[0]) {
      FILE *f = isa8888_fopen(outpath, "wb");
      if (f) { fwrite(sec, 1, 512, f); fclose(f); }
      ddst_say("%s %s", f ? "wrote" : "could not write", outpath);
    }
  }
  ddst_say("RESULT: %s%s", fdc_code_name(k), k == ISA8888_FLOPPY_STOPPED ? ": " FDC_POWER_OFF : k == ISA8888_FLOPPY_BAD_DATA ? " on every try: the bytes above are the last try's" : "");
  rc = k == ISA8888_FLOPPY_OK ? 0 : k == ISA8888_FLOPPY_STOPPED ? 3 : 1;
out:
  fdc_end(&r);
  fdc_log_close();
  return rc;
}

/* ---- fdc-image: the whole disk (or start/count) into an image file ----
   Sector by sector through isa8888_floppy_read: the core reads each track
   side in one arm and, for a track that stops early, the rest one sector at
   a time with retries.  A sector that keeps its CRC error keeps the last
   try's bytes (like ddrescue); one not found is zero-filled.  Both are
   listed.  The checks of the old command stay: no headers on the first track
   or 4 "no address mark" sectors in a row (wrong geom=), the boot sector's
   layout against geom= (bpb=1), Ctrl-C between sectors. */
static int cmd_fdc_image(HANDLE h, int ac, char **av) {
  unsigned base = 0x87F0, start = 0, count = 0, retries = 5, total, spt, heads, lba, ma_run = 0, nbad = 0, bpbcheck = 1;
  int force = 0, a, rc = 1, k = 0, stopped = 0, user_stop = 0, wrong_geom = 0, ok_cnt = 0;
  uint8_t *img = NULL, res[7];
  unsigned *bad = NULL;
  char logpath[MAX_PATH] = "", outpath[MAX_PATH] = "", geo[16] = "360k";
  double tstart;
  fdc_run r;
  isa8888_floppy_stats fs;
  memset(&r, 0, sizeof(r));
  for (a = 2; a < ac; ++a) {
    if (fdc_common_arg(av[a], geo, sizeof(geo), &base, logpath, &force)) continue;
    if (!strncmp(av[a], "out=", 4)) snprintf(outpath, sizeof(outpath), "%s", av[a] + 4);
    else if (!strncmp(av[a], "start=", 6)) start = u32(av[a] + 6);
    else if (!strncmp(av[a], "count=", 6)) count = u32(av[a] + 6);
    else if (!strncmp(av[a], "retries=", 8)) retries = u32(av[a] + 8);
    else if (!strncmp(av[a], "bpb=", 4)) bpbcheck = u32(av[a] + 4);
    else if (!strncmp(av[a], "track=", 6)) { /* track reads are always on now (the core's sequence) */ }
    else {
      fprintf(stderr, "fdc-image [out=disk.img] [geom=360k|360k-250|320k|320k-250|1200k] [bpb=1] [start=lba] [count=n] [retries=5] [base=0x87F0] [log=path]\n"
                      "  reads the disk through the core floppy engine into one image file: one DMA arm per track side;\n"
                      "  a track that stops early is read on one sector at a time, with retries\n"
                      "  a sector with a CRC error on every try keeps the last try's bytes; one not found is zero-filled; both are listed\n"
                      "  bpb=1 (default): after the first track, check the boot sector's layout against geom= and stop with the right geom=\n"
                      "  the console shows one line per track; every step is in the log.  Ctrl-C stops between sectors\n");
      return 2;
    }
  }
  {
    const isa8888_fdc_geometry *g = isa8888_fdc_geometry_by_name(geo);
    if (!g) { fprintf(stderr, "geom must be 360k, 360k-250, 320k, 320k-250 or 1200k\n"); return 2; }
    spt = g->sectors_per_track; heads = g->heads; total = isa8888_fdc_total_sectors(g);
  }
  if (count == 0) count = total - (start < total ? start : total);
  if (start >= total || start + count > total || retries < 1 || retries > 50) {
    fprintf(stderr, "fdc-image: start + count must be within %u sectors for %s, retries 1-50\n", total, geo); return 2;
  }
  if (!outpath[0]) {
    SYSTEMTIME st;
    GetLocalTime(&st);
    snprintf(outpath, sizeof(outpath), "fdc-image-%s-%04u%02u%02u-%02u%02u%02u.img", geo, st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
  }
  if (!logpath[0]) snprintf(logpath, sizeof(logpath), "%s.log", outpath);
  img = (uint8_t *)calloc(count, 512);
  bad = (unsigned *)calloc(count, sizeof(unsigned));
  if (!img || !bad) { fprintf(stderr, "out of memory\n"); free(img); free(bad); return 1; }
  if (fdc_log_open(logpath)) { free(img); free(bad); return 1; }
  ddst_say("fdc-image: %s, sectors %u-%u of %u, FDC at %04X, out %s, log %s", geo, start, start + count - 1, total, base, outpath, logpath);
  if (fdc_start(h, &r, geo, base, retries, force)) goto out;
  fdc_stop_req = 0;
  SetConsoleCtrlHandler(fdc_ctrl, TRUE);
  tstart = sbst_ms();
  for (lba = start; lba < start + count; ++lba) {
    unsigned cyl = lba / (heads * spt), head = (lba / spt) % heads, sec = lba % spt + 1;
    int nres = 0;
    if (fdc_stop_req) { ddst_say("img: Ctrl-C: stopped cleanly before C/H/S %u/%u/%u (lba %u), channel finished", cyl, head, sec, lba); stopped = 1; user_stop = 1; break; }
    ddst_console = 0;
    k = isa8888_floppy_read(r.f, lba, img + (size_t)(lba - start) * 512u);
    ddst_console = 1;
    isa8888_floppy_last_result(r.f, res, &nres);
    if (k == ISA8888_FLOPPY_STOPPED) { stopped = 1; ddst_say("img: stopped at C/H/S %u/%u/%u (lba %u)", cyl, head, sec, lba); break; }
    if (k == ISA8888_FLOPPY_OK) { ++ok_cnt; ma_run = 0; }
    else if (k == ISA8888_FLOPPY_BAD_DATA) {
      bad[nbad++] = lba;
      ddst_say("img: lba %u (C/H/S %u/%u/%u) CRC error on all %u tries: kept the last try's data", lba, cyl, head, sec, retries);
    } else {
      memset(img + (size_t)(lba - start) * 512u, 0, 512);
      bad[nbad++] = lba;
      ddst_say("img: lba %u (C/H/S %u/%u/%u) unreadable (%s): zero-filled", lba, cyl, head, sec, fdc_code_name(k));
      if (k == ISA8888_FLOPPY_NOT_FOUND && nres == 7 && (res[1] & 0x01)) {
        if (lba == start && sec == 1) {
          ddst_say("img: no sector headers on the first track (ST1 %02X: missing address mark) at this data rate: the disk is not %s "
                   "(try another geom=), or the track is unformatted. Stopping; the channel is finished.", res[1], geo);
          stopped = 1; wrong_geom = 1; ++lba; break;
        }
        if (++ma_run >= 4) {
          ddst_say("img: 4 sectors in a row with no address mark: wrong geom= (data rate) or an unformatted area. Stopping; the channel is finished.");
          stopped = 1; wrong_geom = 1; ++lba; break;
        }
      }
    }
    if (bpbcheck && start == 0 && lba + 1 == spt) {
      /* 2026-12-14 08:01: a DOS 2.0 320K disk (8 sectors/track, media FF) read
         as 360K gave a "bad" sector 9 on every track (ST1 04: no such sector). */
      const uint8_t *b = img;
      unsigned bps = b[11] | (unsigned)b[12] << 8, bspt = b[24] | (unsigned)b[25] << 8, bhd = b[26] | (unsigned)b[27] << 8;
      unsigned btot = b[19] | (unsigned)b[20] << 8;
      bpbcheck = 0;
      if (bps == 512 && bspt >= 8 && bspt <= 18 && bhd >= 1 && bhd <= 2 && btot >= 320 && btot <= 2880) {
        ddst_say("img: boot sector: %u sectors/track, %u heads, %u sectors, media %02X", bspt, bhd, btot, b[21]);
        if (bspt != spt || btot != total || bhd != heads) {
          const isa8888_fdc_geometry *bg = isa8888_fdc_geometry_match(bspt, bhd, btot);
          ddst_say("img: the disk's own boot sector says it is not %s%s%s. Stopping cleanly (bpb=0 reads it as %s anyway).", geo,
                   bg ? ": run again with geom=" : " (no matching geom= here)", bg ? bg->short_name : "", geo);
          stopped = 1; wrong_geom = 1; ++lba; break;
        }
      } else {
        ddst_say("img: boot sector has no usable BPB (DOS 1.x or not a DOS disk): keeping geom=%s", geo);
      }
    }
    if (sec == spt || lba + 1 == start + count) {
      double el = (sbst_ms() - tstart) / 1000.0;
      unsigned done = lba - start + 1;
      ddst_say("track C%02u H%u done: %u of %u sectors, %u bad, %.0f s, about %.0f s left", cyl, head, done, count, nbad, el,
               el / done * (count - done));
    }
  }
  SetConsoleCtrlHandler(fdc_ctrl, FALSE);
  {
    FILE *f = isa8888_fopen(outpath, "wb");
    size_t want = (size_t)(stopped ? (lba - start) : count) * 512;
    if (f) { fwrite(img, 1, want, f); fclose(f); }
    ddst_say("image: %s %s (%u bytes)", f ? "wrote" : "could not write", outpath, (unsigned)want);
  }
  {
    unsigned i;
    for (i = 0; i < nbad; ++i) ddst_say("  bad: lba %u (C/H/S %u/%u/%u)", bad[i], bad[i] / (heads * spt), (bad[i] / spt) % heads, bad[i] % spt + 1);
  }
  isa8888_floppy_get_stats(r.f, &fs);
  if (stopped) ddst_say("RESULT: STOPPED after %d good sectors (see the log); %s", ok_cnt,
                        k == ISA8888_FLOPPY_STOPPED ? FDC_POWER_OFF :
                        user_stop ? "you pressed Ctrl-C; the channel was finished cleanly, nothing to power off" :
                        wrong_geom ? "wrong geom= or unformatted; the channel was finished cleanly" : "FDC error");
  else ddst_say("RESULT: %s, %d of %u sectors read, %u bad, %u retries; track reads %u whole, %u fell back to single sectors (%.0f s)",
                nbad ? "DONE WITH BAD SECTORS" : "OK", ok_cnt, count, nbad, fs.sector_tries, fs.track_ok,
                fs.track_partial + fs.track_failed, (sbst_ms() - tstart) / 1000.0);
  rc = stopped ? 3 : (nbad ? 1 : 0);
out:
  fdc_end(&r);
  fdc_log_close();
  free(img); free(bad);
  return rc;
}

/* ---- fdc-gus-image: the whole disk while a PicoGUS on the SAME ISA8888 is
   used (core cards/isa8888_fdcgus.c has the sequence) ---- */
static int fgi_stop(void *c) { (void)c; return fdc_stop_req != 0; }
static void fgi_log(void *c, const char *m) { (void)c; ddst_say("%s", m); }
static int cmd_fdc_gus_image(HANDLE h, int ac, char **av) {
  isa8888_fdcgus_opts o;
  isa8888_fdcgus_result res;
  const isa8888_fdc_geometry *g;
  unsigned base = 0x87F0, gus = 0x8240, i, ok = 0, bad = 0, sh = 0, up = 0, ub = 0, gr = 0, gb_ = 0, slow = 0;
  int force = 0, a, rc = 1, k;
  uint8_t *img = NULL;
  char logpath[MAX_PATH] = "", outpath[MAX_PATH] = "", geo[16] = "360k", err[400];
  double t0;
  fdc_run r;
  memset(&r, 0, sizeof(r));
  memset(&o, 0, sizeof(o));
  o.pace[1] = 50; o.pace[2] = 10; o.pace[3] = 3;
  for (a = 2; a < ac; ++a) {
    if (fdc_common_arg(av[a], geo, sizeof(geo), &base, logpath, &force)) continue;
    if (!strncmp(av[a], "out=", 4)) snprintf(outpath, sizeof(outpath), "%s", av[a] + 4);
    else if (!strncmp(av[a], "gus=", 4)) gus = u32(av[a] + 4);
    else if (!strncmp(av[a], "bytes=", 6)) o.upload_bytes = u32(av[a] + 6);
    else if (!strncmp(av[a], "retries=", 8)) o.retries = u32(av[a] + 8);
    else if (!strncmp(av[a], "pace=", 5) && isa8888_sscanf(av[a] + 5, "%u,%u,%u,%u", &o.pace[0], &o.pace[1], &o.pace[2], &o.pace[3]) == 4) { }
    else {
      fprintf(stderr, "fdc-gus-image [out=disk.img] [geom=360k|360k-250|320k|320k-250|1200k] [pace=0,50,10,3] [bytes=512] [retries=5] [base=0x87F0] [gus=0x8240] [log=path]\n"
                      "  a floppy controller and a PicoGUS (GUS mode) on ONE ISA8888: reads the whole disk (DMA channel 2) and, after each\n"
                      "  track side, uploads bytes= to the PicoGUS (channel 1) and reads every byte back; never both channels armed\n"
                      "  pace=: for each quarter of the disk, ms between PicoGUS port accesses while a track comes in (0 = none)\n"
                      "  needs windows cfg5C 8340, cfg60 8240 (16 bytes), cfg64 87F0 and channels 1 and 2 allowed: software\\testbed\\one_card.ps1 does it all\n"
                      "  Ctrl-C stops between tracks\n");
      return 2;
    }
  }
  g = isa8888_fdc_geometry_by_name(geo);
  if (!g) { fprintf(stderr, "geom must be 360k, 360k-250, 320k, 320k-250 or 1200k\n"); return 2; }
  for (i = 0; i < ISA8888_FDCGUS_PARTS; ++i) if (o.pace[i] > 1000) { fprintf(stderr, "pace= is 0-1000 ms\n"); return 2; }
  if (o.retries > 50 || o.upload_bytes > 8192 || (o.upload_bytes & 15)) { fprintf(stderr, "retries 1-50, bytes a multiple of 16 up to 8192\n"); return 2; }
  if (!outpath[0]) {
    SYSTEMTIME st;
    GetLocalTime(&st);
    snprintf(outpath, sizeof(outpath), "fdc-gus-image-%s-%04u%02u%02u-%02u%02u%02u.img", geo, st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
  }
  if (!logpath[0]) snprintf(logpath, sizeof(logpath), "%s.log", outpath);
  img = (uint8_t *)calloc(isa8888_fdc_total_sectors(g), 512);
  if (!img) { fprintf(stderr, "out of memory\n"); return 1; }
  if (fdc_log_open(logpath)) { free(img); return 1; }
  ddst_say("fdc-gus-image: %s, FDC at %04X, PicoGUS at %04X, pace %u,%u,%u,%u ms, out %s, log %s", geo, base, gus, o.pace[0], o.pace[1], o.pace[2], o.pace[3], outpath, logpath);
  if (fdc_preflight(h, &r, 0x06u, force)) goto out;
  /* the three windows, before the first card access (any decode speed: behind
     an ASM1083 the driver stores fast windows as slow).  Read on the core's
     handle: it owns the driver now, h would be refused. */
  {
    static const struct { uint16_t reg, port, len; } w[3] = {{0x5C, 0x8340, 8}, {0x60, 0x8240, 16}, {0x64, 0x87F0, 8}};
    int miss = 0;
    for (i = 0; i < 3; ++i) {
      uint32_t v = 0;
      if (ctl_core_cfg_read(&r.be, w[i].reg, &v) != 0) { ddst_say("refusing: cannot read cfg%02X", w[i].reg); goto out; }
      ddst_say("preflight: cfg%02X = %08X", w[i].reg, (unsigned)v);
      if (!isa8888_cfg_pos_covers(v, xl_real(w[i].port), w[i].len)) { ddst_say("cfg%02X should have the ports %04X-%04X", w[i].reg, xl_real(w[i].port), xl_real(w[i].port) + w[i].len - 1u); miss = 1; }
    }
    if (miss) { ddst_say("refusing: the card setup for both cards was not run in this boot (software\\testbed\\one_card.ps1). Nothing was sent to the cards."); goto out; }
  }
  o.fdc_base = xl_real((uint16_t)base);
  o.gus_base = xl_real((uint16_t)gus);
  o.geometry = geo;
  o.stop = fgi_stop;
  o.log = fgi_log;
  o.detail = fdc_detail_log;
  ddst_say("core: floppy engine and GF1 code on %s", ctl_core_kind());
  fdc_stop_req = 0;
  SetConsoleCtrlHandler(fdc_ctrl, TRUE);
  t0 = sbst_ms();
  k = isa8888_fdcgus_run(&r.be, &o, img, &res, err, sizeof(err));
  SetConsoleCtrlHandler(fdc_ctrl, FALSE);
  if (k < 0) { ddst_say("RESULT: NOT RUN: %s", err); goto out; }
  for (i = 0; i < ISA8888_FDCGUS_PARTS; ++i) {
    const isa8888_fdcgus_part *p = &res.part[i];
    if (!p->tracks && !p->groups && !p->sectors_ok && !p->sectors_bad) continue;
    ddst_say("part %u (PicoGUS every %u ms): %u tracks, %u sectors good, %u bad, %u tracks not whole at first; %u uploads, %u bad; %u port checks during floppy DMA, %u bad, slowest access %u us",
             i + 1, o.pace[i], p->tracks, p->sectors_ok, p->sectors_bad, p->short_tracks, p->uploads, p->upload_bad, p->groups, p->group_bad, p->slowest_us);
    ok += p->sectors_ok; bad += p->sectors_bad; sh += p->short_tracks; up += p->uploads; ub += p->upload_bad; gr += p->groups; gb_ += p->group_bad;
    if (p->slowest_us > slow) slow = p->slowest_us;
  }
  if (k != 2) {
    FILE *f = isa8888_fopen(outpath, "wb");
    size_t want = (size_t)res.sectors * 512, put = f ? fwrite(img, 1, want, f) : 0;
    if (f) fclose(f);
    ddst_say("image: %s %s (%u bytes)", put == want ? "wrote" : "could not write", outpath, (unsigned)want);
    if (put != want) k = 1;
  }
  ddst_say("RESULT: %s, %u of %u sectors read, %u bad, %u tracks retried; %u uploads, %u bad; %u port checks during floppy DMA, %u bad, slowest %u us (%.0f s)%s",
           k == 0 ? "OK" : k == 1 ? "FAIL" : "STOPPED", ok, (unsigned)res.sectors, bad, sh, up, ub, gr, gb_, slow, (sbst_ms() - t0) / 1000.0,
           res.stopped ? ". " FDC_POWER_OFF : k == 2 ? ". The channels were finished cleanly, nothing to power off" : "");
  rc = k == 0 ? 0 : k == 1 ? 1 : 3;
out:
  fdc_end(&r);
  fdc_log_close();
  free(img);
  return rc;
}

/* ---- fdc-write-test: format + write + read back ONE scratch track ----
   It destroys that track: refused without wipe=yes and an explicit cyl=.
   READ ID before and after the format and after the write show what the
   track holds at each step.  format=0 writes onto the existing format. */
static int cmd_fdc_write_test(HANDLE h, int ac, char **av) {
  unsigned base = 0x87F0, cyl = 0xFFFFu, head = 0, wipe = 0, dofmt = 1, seed = 0x5A, spt, i;
  int force = 0, a, rc = 1, k;
  uint8_t chrn[4];
  static uint8_t pat[18 * 512], back[18 * 512];
  char logpath[MAX_PATH] = "", geo[16] = "360k";
  fdc_run r;
  memset(&r, 0, sizeof(r));
  for (a = 2; a < ac; ++a) {
    if (fdc_common_arg(av[a], geo, sizeof(geo), &base, logpath, &force)) continue;
    if (!strncmp(av[a], "cyl=", 4)) cyl = u32(av[a] + 4);
    else if (!strncmp(av[a], "head=", 5)) head = u32(av[a] + 5);
    else if (!strcmp(av[a], "wipe=yes")) wipe = 1;
    else if (!strncmp(av[a], "format=", 7)) dofmt = u32(av[a] + 7) ? 1u : 0u;
    else if (!strncmp(av[a], "seed=", 5)) seed = u32(av[a] + 5);
    else {
      fprintf(stderr, "fdc-write-test cyl=N head=0|1 wipe=yes [format=1|0] [geom=360k|360k-250|320k|320k-250|1200k] [seed=0x5A] [log=path]\n"
                      "  DESTROYS one track: FORMAT TRACK, WRITE DATA of a pattern to every sector, read back and compare\n");
      return 2;
    }
  }
  {
    const isa8888_fdc_geometry *g = isa8888_fdc_geometry_by_name(geo);
    if (!g) { fprintf(stderr, "geom must be 360k, 360k-250, 320k, 320k-250 or 1200k\n"); return 2; }
    if (!wipe || cyl == 0xFFFFu) { fprintf(stderr, "fdc-write-test: refusing: it overwrites a track. Give cyl=N and wipe=yes, on a scratch disk.\n"); return 2; }
    if (cyl >= g->cylinders || head >= g->heads) { fprintf(stderr, "cyl must be 0-%u, head 0-%u for %s\n", g->cylinders - 1u, g->heads - 1u, geo); return 2; }
    spt = g->sectors_per_track;
  }
  for (i = 0; i < spt * 512u; ++i) pat[i] = (uint8_t)(seed + i * 7u + (i / 512u) * 31u);
  if (!logpath[0]) {
    SYSTEMTIME st;
    GetLocalTime(&st);
    snprintf(logpath, sizeof(logpath), "fdc-write-test-%04u%02u%02u-%02u%02u%02u.log", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
  }
  if (fdc_log_open(logpath)) return 1;
  ddst_say("fdc-write-test: %s, cylinder %u head %u, %u sectors, FDC at %04X, log %s", geo, cyl, head, spt, base, logpath);
  if (fdc_start(h, &r, geo, base, 1, force)) goto out;
  k = isa8888_floppy_check_writable(r.f);
  if (k == ISA8888_FLOPPY_PROTECTED) { ddst_say("RESULT: the disk is write protected (notch covered): nothing was written. Uncover the notch on a SCRATCH disk."); rc = 3; goto out; }
  if (k != ISA8888_FLOPPY_OK) goto failed;
  k = isa8888_floppy_read_id(r.f, cyl, head, chrn);
  ddst_say("READ ID before: %s  C=%02X H=%02X R=%02X N=%02X", fdc_code_name(k), chrn[0], chrn[1], chrn[2], chrn[3]);
  if (k == ISA8888_FLOPPY_STOPPED) goto failed;
  if (dofmt) {
    k = isa8888_floppy_format_track(r.f, cyl, head);
    if (k != ISA8888_FLOPPY_OK) goto failed;
    ddst_say("FORMAT TRACK OK: %u sector IDs written for C%u H%u", spt, cyl, head);
    k = isa8888_floppy_read_id(r.f, cyl, head, chrn);
    ddst_say("READ ID after format: %s  C=%02X H=%02X R=%02X N=%02X", fdc_code_name(k), chrn[0], chrn[1], chrn[2], chrn[3]);
    if (k == ISA8888_FLOPPY_STOPPED) goto failed;
  }
  k = isa8888_floppy_write_track(r.f, cyl, head, pat);
  if (k != ISA8888_FLOPPY_OK) goto failed;
  ddst_say("WRITE DATA OK: %u bytes written to C%u H%u sectors 1-%u", spt * 512u, cyl, head, spt);
  k = isa8888_floppy_read_track(r.f, cyl, head, back);
  if (k != ISA8888_FLOPPY_OK) goto failed;
  for (i = 0; i < spt * 512u && back[i] == pat[i]; ++i)
    ;
  if (i < spt * 512u) { ddst_say("RESULT: read back DIFFERS at sector %u offset %u (wrote %02X, read %02X)", i / 512u + 1u, i % 512u, pat[i], back[i]); rc = 1; goto out; }
  ddst_say("RESULT: OK - formatted, wrote %u bytes over DMA RAM->ISA, read them back over DMA ISA->RAM, all identical", spt * 512u);
  rc = 0;
  goto out;
failed:
  {
    uint8_t res[7];
    int n = 0;
    isa8888_floppy_last_result(r.f, res, &n);
    ddst_say("RESULT: %s%s (last result: %d bytes, ST0 %02X ST1 %02X ST2 %02X)", fdc_code_name(k),
             k == ISA8888_FLOPPY_STOPPED ? ": " FDC_POWER_OFF : "", n, res[0], res[1], res[2]);
    rc = k == ISA8888_FLOPPY_STOPPED ? 3 : 1;
  }
out:
  fdc_end(&r);
  fdc_log_close();
  return rc;
}

/* ---- fdc-write-image: an image file back onto a disk ----
   Per track side (isa8888_floppy_put_track): FORMAT TRACK, WRITE DATA, read
   back and compare, up to retries passes (a recalibrate before the last).
   Exit: 0 OK, 3 bad tracks or write protected, 1 stopped, 4 Ctrl-C. */
static int cmd_fdc_write_image(HANDLE h, int ac, char **av) {
  unsigned base = 0x87F0, wipe = 0, dofmt = 1, verify = 1, retries = 3, c0 = 0, c1 = 0xFFFFu, cyl, head, spt, heads, cyls;
  unsigned nbad = 0, nok = 0, nretry = 0, badlist[160], nbl = 0, i;
  int force = 0, a, rc = 1, k = ISA8888_FLOPPY_OK, stopped = 0, user_stop = 0;
  uint8_t *img = NULL;
  long long isz = 0;
  char inpath[MAX_PATH] = "", logpath[MAX_PATH] = "", geo[16] = "auto";
  double tstart;
  fdc_run r;
  FILE *fi;
  memset(&r, 0, sizeof(r));
  for (a = 2; a < ac; ++a) {
    if (fdc_common_arg(av[a], geo, sizeof(geo), &base, logpath, &force)) continue;
    if (!strncmp(av[a], "in=", 3)) snprintf(inpath, sizeof(inpath), "%s", av[a] + 3);
    else if (!strcmp(av[a], "wipe=yes")) wipe = 1;
    else if (!strncmp(av[a], "format=", 7)) dofmt = u32(av[a] + 7) ? 1u : 0u;
    else if (!strncmp(av[a], "verify=", 7)) verify = u32(av[a] + 7) ? 1u : 0u;
    else if (!strncmp(av[a], "retries=", 8)) { retries = u32(av[a] + 8); if (retries < 1) retries = 1; if (retries > 10) retries = 10; }
    else if (!strncmp(av[a], "cyl=", 4)) { c0 = u32(av[a] + 4); c1 = c0; }
    else if (!strncmp(av[a], "cyls=", 5)) { char *d = strchr(av[a] + 5, '-'); c0 = u32(av[a] + 5); c1 = d ? u32(d + 1) : c0; }
    else {
      fprintf(stderr, "fdc-write-image in=file.img wipe=yes [geom=auto|360k|360k-250|320k|320k-250|1200k] [format=1|0] [verify=1|0]\n"
                      "                [retries=3] [cyls=A-B | cyl=N] [log=path]\n"
                      "  WRITES the image over the whole disk (or the cylinders named): per track side FORMAT TRACK, WRITE DATA,\n"
                      "  then a read back and compare.  geom=auto goes by the file size (368640 = 360k, 327680 = 320k, 1228800 = 1200k).\n"
                      "  format=0 writes onto the existing format.  Ctrl-C stops between tracks.\n");
      return 2;
    }
  }
  if (!wipe || !inpath[0]) { fprintf(stderr, "fdc-write-image: refusing: it overwrites the disk. Give in=<image> and wipe=yes.\n"); return 2; }
  fi = isa8888_fopen(inpath, "rb");
  if (!fi) { fprintf(stderr, "cannot open %s\n", inpath); return 2; }
  _fseeki64(fi, 0, SEEK_END); isz = _ftelli64(fi); _fseeki64(fi, 0, SEEK_SET);
  if (!strcmp(geo, "auto")) {
    if (isz == 368640) snprintf(geo, sizeof(geo), "%s", "360k");
    else if (isz == 327680) snprintf(geo, sizeof(geo), "%s", "320k");
    else if (isz == 1228800) snprintf(geo, sizeof(geo), "%s", "1200k");
    else { fclose(fi); fprintf(stderr, "geom=auto: %lld bytes is not a 360K, 320K or 1.2M image; give geom=\n", isz); return 2; }
  }
  {
    const isa8888_fdc_geometry *g = isa8888_fdc_geometry_by_name(geo);
    if (!g) { fclose(fi); fprintf(stderr, "geom must be auto, 360k, 360k-250, 320k, 320k-250 or 1200k\n"); return 2; }
    spt = g->sectors_per_track; heads = g->heads; cyls = g->cylinders;
  }
  if (isz != (long long)cyls * heads * spt * 512) {
    fclose(fi); fprintf(stderr, "%s is %lld bytes; a %s image is %u bytes\n", inpath, isz, geo, cyls * heads * spt * 512u); return 2;
  }
  if (c1 == 0xFFFFu) c1 = cyls - 1;
  if (c0 > c1 || c1 >= cyls) { fclose(fi); fprintf(stderr, "cylinders must be within 0-%u\n", cyls - 1); return 2; }
  img = (uint8_t *)malloc((size_t)isz);
  if (!img || fread(img, 1, (size_t)isz, fi) != (size_t)isz) { fclose(fi); free(img); fprintf(stderr, "cannot read %s\n", inpath); return 1; }
  fclose(fi);
  if (!logpath[0]) snprintf(logpath, sizeof(logpath), "%s.write.log", inpath);
  if (fdc_log_open(logpath)) { free(img); return 1; }
  ddst_say("fdc-write-image: %s -> disk, %s, cylinders %u-%u, %s%s, FDC at %04X, log %s", inpath, geo, c0, c1,
           dofmt ? "format + write" : "write onto the existing format", verify ? " + read back" : "", base, logpath);
  if (fdc_start(h, &r, geo, base, 1, force)) goto out;
  k = isa8888_floppy_check_writable(r.f);
  if (k == ISA8888_FLOPPY_PROTECTED) { ddst_say("RESULT: the disk is write protected (notch covered): nothing was written"); rc = 3; goto out; }
  if (k != ISA8888_FLOPPY_OK) { ddst_say("RESULT: %s before any write%s", fdc_code_name(k), k == ISA8888_FLOPPY_STOPPED ? ": " FDC_POWER_OFF : ""); rc = 1; goto out; }
  fdc_stop_req = 0;
  SetConsoleCtrlHandler(fdc_ctrl, TRUE);
  tstart = sbst_ms();
  for (cyl = c0; cyl <= c1 && !stopped; ++cyl) {
    for (head = 0; head < heads && !stopped; ++head) {
      const uint8_t *src = img + ((size_t)(cyl * heads + head) * spt) * 512u;
      unsigned passes = 0;
      if (fdc_stop_req) { stopped = 1; user_stop = 1; break; }
      ddst_console = 0;
      k = isa8888_floppy_put_track(r.f, cyl, head, src, (dofmt ? ISA8888_FLOPPY_PUT_FORMAT : 0u) | (verify ? ISA8888_FLOPPY_PUT_VERIFY : 0u),
                                   retries, &passes);
      ddst_console = 1;
      if (passes > 1) nretry += passes - 1u;
      if (k == ISA8888_FLOPPY_STOPPED || k == ISA8888_FLOPPY_PROTECTED) { stopped = 1; break; }
      if (k == ISA8888_FLOPPY_OK) ++nok;
      else { ++nbad; if (nbl < 160) badlist[nbl++] = cyl * 2u + head; }
      ddst_say("track C%02u H%u: %s%s (%.0f s)", cyl, head, k == ISA8888_FLOPPY_OK ? "OK" : "FAILED",
               k == ISA8888_FLOPPY_OK && passes > 1 ? " after a retry" : k != ISA8888_FLOPPY_OK ? (k == ISA8888_FLOPPY_VERIFY ? ": read back" : "") : "",
               (sbst_ms() - tstart) / 1000.0);
    }
  }
  SetConsoleCtrlHandler(fdc_ctrl, FALSE);
  for (i = 0; i < nbl; ++i) ddst_say("  bad: C%02u H%u", badlist[i] / 2u, badlist[i] % 2u);
  if (user_stop) {
    ddst_say("RESULT: stopped by Ctrl-C between tracks: %u track sides written, %u failed; the channel is finished", nok, nbad); rc = 4;
  } else if (stopped) {
    ddst_say("RESULT: STOPPED after %u track sides written, %u failed: %s", nok, nbad,
             k == ISA8888_FLOPPY_STOPPED ? FDC_POWER_OFF : "the disk became write protected"); rc = 1;
  } else {
    ddst_say("RESULT: %s - %u track sides written%s, %u failed, %u retries (%.0f s)", nbad ? "DONE WITH BAD TRACKS" : "OK", nok,
             verify ? " and verified" : "", nbad, nretry, (sbst_ms() - tstart) / 1000.0);
    rc = nbad ? 3 : 0;
  }
out:
  fdc_end(&r);
  fdc_log_close();
  free(img);
  return rc;
}

static void usage(void) {
  puts("it8888ctl commands:\n"
       " setup (the whole card setup of a boot in one go, and which cards are fitted; setup plan prints it)\n"
       " recover (reset the slot, the IT8888 and the ISA cards without a power-off; recover yes does it)\n"
       " fdc-read (one floppy sector)  fdc-image (a whole floppy into an image file)\n"
       " fdc-gus-image (the same while a PicoGUS on the same ISA8888 is used)\n"
       " fdc-write-test (format + write + read back ONE scratch track)  fdc-write-image (an image file back onto a disk)\n"
       " cards (list the ISA8888 cards), version, state, safety (driver only, no bus cycle)\n"
       " channels (show or set the DMA channels this card may use)\n"
       " irq (a real hardware interrupt from the ISA cards: show, on, off, test)\n"
       " several cards: it8888ctl card=<which> <command>, or set IT8888_CARD; <which> = number, slot (28.3), asm1083 or it8893\n"
       " bridge-path (read-only: the bridges above the IT8888)  bridge-open (open the alias block on them, once per boot)\n"
       " alias (print, auto or set the alias block)  bridge-reset (ASM1083: bus reset, gets config access back)\n"
       " mem-open (memory on the ISA bus, for VGA cards and the PicoMEM; once per boot)  mem-scan  mem-read  mem-test\n"
       " modem-test (a serial port or modem on the ISA bus: asks it who it is, never dials)\n"
       " scsi-test (a SCSI card with an NCR 5380 inside, and the drives on its cable: only reads, without write=<ID>)\n"
       " ide-test (the IDE port of a sound card and the drives on it: only reads; needs a 16-bit slot)\n"
       " io-test (a multi-I/O card: its serial, parallel, game, IDE and floppy ports; nothing is sent out or written)\n"
       " pgus-test (all a PicoGUS has in its mode besides GUS and Sound Blaster: MIDI, joystick, Tandy, CMS, AdLib, mouse, CD-ROM)\n"
       " pgus-set (its settings: joystick, mouse port, MIDI port, disc image)\n"
       " modem-sound (a voice modem's speaker and microphone jacks: a beep, notes, a recording; never dials)\n"
       "other:\n"
       " info alive aspm (show, off, restore, auto) ddma-precheck ddma-step-test sb-step-test dma16-test port-cfg-probe io-timing dumpcfg\n pci-dumpcfg pci-cfgread pci-cfgwrite bridge-iowin init cfgread cfgwrite window in out\n dma-alloc dma-alloc-low dma-info dma-fill dma-dump dma-check dma-free vreset vout vin vsnap vprepare ddma-arm\n ddma-start ddma-poll ddma-finish ddma-status ddma-r8 ddma-w8 ddma-clear irq-status irq-ack wait-irq\n trace trace-clear panic-reset clear-errors ddma-probe-ch-safe dma-ramp\n"
       "Gravis / PicoGUS:\n"
       " pgus-check gus-ddma-tone-test gus-ddma-wav-stream pgus-fwstring pgus-read8 pgus-write8 gus-dma-kick\n gus-dram-dump gus-voice-stop gus-dram-fill-safe gus-known-good-selftest-safe gus-dma-state-safe\n gus-ddma-land-low-safe gus-ddma-wav-load-low-safe gus-play-loaded-region-safe");
}
/* cards (2026-12-23): every card the driver runs.  Driver state only, no bus
   cycle, works while the cards are in use.  One line per card for the scripts:
     card <n> slot <bus:dev.fn|-> bridge <asm1083|it8893|vvvv:dddd|-> at <b:d.f> ports <base>-<limit> channels <list> */
static void chan_list(unsigned mask, char *out, size_t n) {
  unsigned i;
  size_t at = 0;
  out[0] = 0;
  for (i = 0; i < 8; ++i)
    if ((mask >> i) & 1u) at += (size_t)snprintf(out + at, n - at, "%s%u", at ? "," : "", i);
  if (!at) snprintf(out, n, "none");
}
static int cmd_cards(void) {
#ifdef IT8888CTL_FAKE
  puts("card 1 slot - bridge - at 0:0.0 ports 8000-8FFF channels 1,3");
  return 0;
#else
  isa8888_card_id c[ISA8888_CARDS_MAX];
  int i, n = isa8888_win32_cards(c, ISA8888_CARDS_MAX);
  if (n == 0) { fprintf(stderr, "open %s failed: %lu\n", IT8888_DEVICE_DOS_NAME, GetLastError()); return 1; }
  for (i = 0; i < n; ++i) {
    char slot[24] = "-", br[24] = "-", ch[24];
    if (!c[i].alias) {
      printf("card %u: this driver has no IOCTL_IT8888_GET_CARD (before contract 3): it runs one card only\n", c[i].number);
      continue;
    }
    if (c[i].have_root) snprintf(slot, sizeof(slot), "%u:%u.%u", c[i].root_bus, c[i].root_dev, c[i].root_fn);
    if (isa8888_card_match("asm1083", &c[i])) snprintf(br, sizeof(br), "asm1083");
    else if (isa8888_card_match("it8893", &c[i])) snprintf(br, sizeof(br), "it8893");
    else if (c[i].have_bridge) snprintf(br, sizeof(br), "%04X:%04X", c[i].bridge_vendor, c[i].bridge_device);
    chan_list(c[i].channels, ch, sizeof(ch));
    printf("card %u slot %s bridge %s at %u:%u.%u ports %04X-%04X channels %s\n", c[i].number, slot, br, c[i].bus, c[i].dev,
           c[i].fn, c[i].alias, c[i].alias + 0xFFFu, ch);
  }
  return 0;
#endif
}
/* channels [list|0xMASK [save]] (2026-12-23): the card's DMA channel allow
   mask, without a driver restart.  Driver state only, no bus cycle. */
static int cmd_channels(HANDLE h, int ac, char **av) {
  IT8888_STATE st;
  IT8888_CHANNELS c;
  DWORD r = 0;
  char list[24];
  memset(&c, 0, sizeof(c));
  if (ac < 3) {
    if (drv_state(h, &st) != 0) { printf("channels: this driver has no GET_STATE\n"); return 1; }
    chan_list(st.ChannelAllowMask, list, sizeof(list));
    printf("channels %s (mask 0x%02X)\n", list, (unsigned)st.ChannelAllowMask);
    return 0;
  }
  if (!_strnicmp(av[2], "0x", 2)) c.Mask = u32(av[2]);
  else {
    const char *p = av[2];
    while (*p >= '0' && *p <= '7') {
      c.Mask |= 1u << (*p++ - '0');
      if (*p == ',' && p[1]) ++p; else break;
    }
    if (*p) c.Mask = 0x100;   /* not a list */
  }
  if (ac > 3 && !strcmp(av[3], "save")) c.Flags = IT8888_CHANNELS_PERSIST;
  if (c.Mask > 0xEF || (c.Mask & 0x10) || ac > 4 || (ac > 3 && !c.Flags)) {
    fprintf(stderr, "channels [list|0xMASK [save]]   e.g. channels 1,3   channels 1,2,3 save   (0-7, not 4)\n"
                    "  Which DMA channels this card may unmask, from now on; save keeps it for the next driver start too.\n"
                    "  Only allow a channel whose DREQ line a fitted card drives: an open line can start a transfer by itself\n"
                    "  and freeze the PC. PicoGUS or Sound Blaster alone: 1,3. With a floppy controller fitted: 1,2,3.\n");
    return 2;
  }
  if (!DeviceIoControl(h, IOCTL_IT8888_SET_CHANNELS, &c, sizeof(c), &c, sizeof(c), &r, NULL)) {
    DWORD e = GetLastError();
    const char *hint = drv_err_hint(e);
    fprintf(stderr, "channels: not changed (error %lu)%s%s\n", e, e == ERROR_INVALID_FUNCTION ? ": this driver cannot change it "
            "while it runs, rebuild it or use set_channel_mask.ps1" : hint ? ": " : "", (e != ERROR_INVALID_FUNCTION && hint) ? hint : "");
    return 1;
  }
  chan_list(c.Mask, list, sizeof(list));
  printf("channels %s (mask 0x%02X, was 0x%02X)%s\n", list, (unsigned)c.Mask, (unsigned)c.OldMask,
         (c.Flags & IT8888_CHANNELS_PERSIST) ? ", saved" : ", until the driver restarts");
  return 0;
}
/* irq [on|off|test [ne2k] [gus] [n=1000]] (contract 6, 2026-12-25): a real
   hardware interrupt from the ISA cards, for a card with the small board on the
   slot's INTA# (driver/irq.c). */
#ifndef IT8888CTL_FAKE
typedef struct irq_card {
  const char *name, *title;
  uint16_t status, flag;                       /* 8xxx */
  int (*start)(HANDLE h);                      /* 0 = answers, and quiet */
  int (*raise)(HANDLE h);
  uint32_t flags;
  struct { uint16_t port; uint8_t v; } ack[IT8888_IRQ_OPS], quiet[IT8888_IRQ_OPS];
} irq_card;

/* a write with a read of the same card before it: two writes in a row upset this bus */
static int irq_wr(HANDLE h, uint16_t status, uint16_t port, uint8_t v) {
  uint8_t s;
  return port_in8(h, status, &s) || port_out8(h, port, v);
}
#define NEW(r, v) irq_wr(h, 0x8307, (uint16_t)(0x8300 + (r)), (v))
#define GUW(p, v) irq_wr(h, 0x8246, (uint16_t)(0x8240 + (p)), (v))
static int irq_ne_start(HANDLE h) {
  uint8_t v = 0, t = 0;
  int i;
  if (port_in8(h, 0x8300, &v) || v == 0xFF) return 1;
  if (NEW(0x00, 0x21) || port_in8(h, 0x831F, &v) || port_out8(h, 0x831F, v)) return 1;   /* its reset */
  for (i = 0; i < 100 && !(t & 0x80); ++i) { Sleep(1); if (port_in8(h, 0x8307, &t)) return 1; }
  return NEW(0x00, 0x21) || NEW(0x0E, 0x48) || NEW(0x0C, 0x20) || NEW(0x0D, 0x02) ||   /* off the wire: monitor, loopback */
         NEW(0x0F, 0x00) || NEW(0x07, 0xFF) || port_in8(h, 0x8307, &t);
}
/* reads two bytes of its own RAM: "remote DMA done" */
static int irq_ne_raise(HANDLE h) {
  uint8_t v;
  return NEW(0x0F, 0x40) || NEW(0x00, 0x22) || NEW(0x0A, 2) || NEW(0x0B, 0) || NEW(0x08, 0) || NEW(0x09, 0x40) ||
         NEW(0x00, 0x0A) || port_in8(h, 0x8310, &v) || port_in8(h, 0x8310, &v);
}
static int irq_gf(HANDLE h, uint8_t r, uint8_t v) { return GUW(0x103, r) || GUW(0x105, v); }
static int irq_gu_start(HANDLE h) {
  uint8_t s = 0;
  if (port_in8(h, 0x8246, &s) || s == 0xFF) return 1;
  if (irq_gf(h, 0x4C, 0)) return 1;
  Sleep(2);
  if (irq_gf(h, 0x4C, 1)) return 1;
  Sleep(2);
  return GUW(0, 0x0B) || irq_gf(h, 0x4C, 5) || irq_gf(h, 0x45, 0) || GUW(8, 4) || GUW(9, 0x60) || GUW(9, 0x80) ||
         port_in8(h, 0x8246, &s);
}
/* its timer 1, about 1 ms */
static int irq_gu_raise(HANDLE h) {
  uint8_t s;
  return irq_gf(h, 0x46, 0xF4) || irq_gf(h, 0x45, 4) || GUW(8, 4) || GUW(9, 1) || port_in8(h, 0x8246, &s);
}
#undef NEW
#undef GUW
static const irq_card irq_cards[2] = {
  {"ne2k", "NE2000 at 300h", 0x8307, 0x40, irq_ne_start, irq_ne_raise, IT8888_IRQ_ACK_STATUS,
   {{0, 0}}, {{0x830F, 0x00}, {0x8307, 0xFF}}},
  {"gus", "Gravis Ultrasound at 240h", 0x8246, 0x04, irq_gu_start, irq_gu_raise, 0,
   {{0x8343, 0x45}, {0x8345, 0x00}, {0x8248, 0x04}, {0x8249, 0x60}, {0x8249, 0x80}},
   {{0x8343, 0x45}, {0x8345, 0x00}, {0x8248, 0x04}, {0x8249, 0x60}, {0x8249, 0x80}}},
};
static int irq_info(HANDLE h, IT8888_IRQ_INFO *i) {
  DWORD r = 0;
  return DeviceIoControl(h, IOCTL_IT8888_IRQ_INFO, NULL, 0, i, sizeof(*i), &r, NULL) ? 0 : 1;
}
/* as the guest's own driver would: acknowledge the card, then the line may come back */
static int irq_serve(HANDLE h, const irq_card *c) {
  uint8_t s;
  int k;
  if ((c->flags & IT8888_IRQ_ACK_STATUS) && irq_wr(h, c->status, c->status, (uint8_t)c->flag)) return 1;
  for (k = 0; k < (int)IT8888_IRQ_OPS && c->ack[k].port; ++k)
    if (irq_wr(h, c->status, c->ack[k].port, c->ack[k].v)) return 1;
  return port_in8(h, c->status, &s);
}
/* Another thread waits for an interrupt, as in DOSBox-X: card accesses must not
   wait with it.  The slowest of them in us, or -1. */
static volatile LONG irq_waiter_stop;
static DWORD WINAPI irq_waiter(LPVOID p) {
  IT8888_WAIT_IRQ_REQUEST w = {100, 0};
  DWORD r = 0;
  while (!irq_waiter_stop && DeviceIoControl((HANDLE)p, IOCTL_IT8888_WAIT_IRQ, &w, sizeof(w), NULL, 0, &r, NULL)) {}
  return 0;
}
static double irq_wait_blocks(HANDLE h, uint16_t status) {
  void *h2 = NULL;
  isa8888_card_id id;
  char err[256] = "";
  HANDLE t;
  LARGE_INTEGER fq, a, b;
  double most = -1;
  uint8_t v;
  int i;
  if (isa8888_win32_open_card(isa8888_getenv("IT8888_CARD"), &h2, &id, err, sizeof(err)) != 0) { printf("  %s\n", err); return -1; }
  irq_waiter_stop = 0;
  t = CreateThread(NULL, 0, irq_waiter, h2, 0, NULL);
  QueryPerformanceFrequency(&fq);
  for (i = 0; t && i < 60; ++i) {
    double us;
    Sleep(7);
    QueryPerformanceCounter(&a);
    if (port_in8(h, status, &v)) { most = -1; break; }
    QueryPerformanceCounter(&b);
    us = (double)(b.QuadPart - a.QuadPart) * 1e6 / (double)fq.QuadPart;
    if (us > most) most = us;
  }
  irq_waiter_stop = 1;
  if (t) { WaitForSingleObject(t, 2000); CloseHandle(t); }
  CloseHandle((HANDLE)h2);
  return most;
}
/* 0 = passed, 1 = failed, 2 = not there.  generic: the driver does not know the
   card, it only switches the line off and on (IT8888_IRQ_GENERIC). */
static int irq_test_card(HANDLE h, const irq_card *c, unsigned n, int generic) {
  IT8888_IRQ_ARM a;
  IT8888_IRQ_INFO f;
  IT8888_WAIT_IRQ_REQUEST w = {200, 0};
  LARGE_INTEGER fq, t0;
  double us, sum = 0, most = 0, held = 0;
  unsigned i, got = 0, lost = 0;
  uint8_t s = 0;
  DWORD r = 0;
  int k, rc = 1;
  printf("\n%s%s\n", c->title, generic ? ", the driver does not touch the card" : "");
  if (c->start(h)) { printf("  it does not answer: not tested\n"); return 2; }
  /* the card's own flag first, without any interrupt: is it the card or the wire? */
  if (c->raise(h)) return 1;
  for (i = 0; i < 50 && !(s & c->flag); ++i) { if (port_in8(h, c->status, &s)) return 1; if (!(s & c->flag)) Sleep(1); }
  if (!(s & c->flag)) { printf("  RESULT %s: the card never asked for an interrupt (status %02X)\n", c->name, s); return 1; }
  if (c->start(h)) return 1;
  memset(&a, 0, sizeof(a));
  a.Version = IT8888_IRQ_VERSION;
  a.Flags = generic ? IT8888_IRQ_GENERIC : c->flags;
  if (!generic) { a.StatusPort = xl_real(c->status); a.StatusMask = (uint8_t)c->flag; }
  for (k = 0; !generic && k < (int)IT8888_IRQ_OPS; ++k) {
    if (c->ack[k].port) { a.Ack[k].Port = xl_real(c->ack[k].port); a.Ack[k].Value = c->ack[k].v; a.AckCount = (uint8_t)(k + 1); }
    if (c->quiet[k].port) { a.Quiet[k].Port = xl_real(c->quiet[k].port); a.Quiet[k].Value = c->quiet[k].v; a.QuietCount = (uint8_t)(k + 1); }
  }
  if (!ioctl(h, IOCTL_IT8888_IRQ_ARM, &a, sizeof(a), &a, sizeof(a), &r)) return 1;
  if (a.Result == IT8888_IRQ_ARM_CARD) { printf("  the card is not quiet (status %02X): not connected\n", a.Status); return 1; }
  if (a.Result == IT8888_IRQ_ARM_LINE) {
    printf("  something already holds the interrupt line (PIC IRQ bits %04X): not connected, it would hang the PC.\n"
           "  Another ISA card? Take the jumpers of the other cards off, or power off for 30 s.\n", a.Lines);
    return 1;
  }
  if (!irq_info(h, &f)) printf("  the line in the I/O APIC: %08X\n", f.Entry);
  if (a.Result == IT8888_IRQ_ARM_MODE) {
    printf("  RESULT %s: Windows did not set the line up as level triggered, active low: disconnected\n", c->name);
    return 1;
  }
  if (!generic) {
    /* The card is quiet now.  A line that something else holds low calls the handler about 60000
       times a second, and the test below would then pass by polling (M93p, 2027-01-02: a jumper
       on an IRQ without a card).  Another device on a shared line is far below this. */
    unsigned before;
    if (irq_info(h, &f)) return 1;
    before = f.NotOurs;
    Sleep(50);
    if (irq_info(h, &f)) return 1;
    if (f.Quieted || f.NotOurs - before > 1000) {
      (void)ioctl(h, IOCTL_IT8888_IRQ_DISARM, NULL, 0, NULL, 0, &r);
      printf("  RESULT %s: the interrupt line is low all the time, with the card quiet: %u calls in 50 ms.\n"
             "  An IRQ jumper on a line that no card drives? Only this card's may be on. Power off for 30 s to change it\n",
             c->name, f.NotOurs - before);
      return 1;
    }
  }
  if (generic) held = irq_wait_blocks(h, c->status);
  QueryPerformanceFrequency(&fq);
  for (i = 0; i < n; ++i) {
    unsigned before = got;
    if (!generic) (void)ioctl(h, IOCTL_IT8888_IRQ_ACK, NULL, 0, NULL, 0, &r);
    QueryPerformanceCounter(&t0);
    if (c->raise(h)) break;
    (void)ioctl(h, IOCTL_IT8888_WAIT_IRQ, &w, sizeof(w), NULL, 0, &r);
    if (irq_info(h, &f)) break;
    if (generic && (irq_serve(h, c) || !ioctl(h, IOCTL_IT8888_IRQ_RESUME, NULL, 0, NULL, 0, &r))) break;
    got = f.Count;
    if (got == before) { if (++lost >= 5) break; continue; }
    us = (double)((LONGLONG)f.LastQpc - t0.QuadPart) * 1e6 / (double)fq.QuadPart;
    sum += us;
    if (us > most) most = us;
    if (f.Quieted) break;
  }
  if (generic) { Sleep(20); (void)c->start(h); }   /* a late one would still be counted; then its interrupt is off */
  (void)ioctl(h, IOCTL_IT8888_IRQ_DISARM, NULL, 0, NULL, 0, &r);
  if (irq_info(h, &f)) return 1;
  if (generic) printf("  %u of %u interrupts arrived, not answered in time %u\n", f.Count, n, f.StillActive);
  else printf("  %u of %u interrupts arrived, line still active after %u, calls for other devices %u\n", f.Count, n, f.StillActive, f.NotOurs);
  if (f.Count)
    printf("  from the first card access to the handler: %.0f us on average, %.0f us at most\n", sum / f.Count, most);
  if (f.Quieted)
    printf("  STOPPED by the driver: %s\n", f.Quieted == IT8888_IRQ_QUIET_STUCK ? "the card did not let go of the line" :
           f.Quieted == IT8888_IRQ_QUIET_MASKED ? "the line stayed active with the card off, so the line was switched off. Restart the PC"
                                                : "something else held the line");
  if (generic) printf("  slowest of 60 card accesses while another thread waits for an interrupt: %.0f us\n", held);
  rc = !(f.Count == n && !f.Quieted && !lost);
  if (!rc && (held < 0 || held >= 20000)) {
    printf("  RESULT %s: the interrupts arrive, but waiting for one holds up the card accesses\n", c->name);
    return 1;
  }
  printf("  RESULT %s: %s\n", c->name, !rc ? "HARDWARE INTERRUPTS WORK IN WINDOWS" :
         f.Count == 0 ? "no interrupt arrived (JP0 and this card's jumper on? the right number?)" : "interrupts arrive, but not one for one");
  return rc;
}
/* ROOT\IT8888IRQ, the second device of the driver: Windows gives it the
   interrupt that the card itself cannot ask for (driver/irq.c). */
static const char irq_hwid[] = "ROOT\\IT8888IRQ\0";      /* a list: two zeros at the end */
static int irq_dev_find(HDEVINFO *set, SP_DEVINFO_DATA *dev) {
  DWORD i;
  char id[256];
  *set = SetupDiGetClassDevsA(NULL, "ROOT", NULL, DIGCF_ALLCLASSES);
  if (*set == INVALID_HANDLE_VALUE) return 0;
  for (i = 0; ; ++i) {
    memset(dev, 0, sizeof(*dev));
    dev->cbSize = sizeof(*dev);
    if (!SetupDiEnumDeviceInfo(*set, i, dev)) break;
    memset(id, 0, sizeof(id));
    if (SetupDiGetDeviceRegistryPropertyA(*set, dev, SPDRP_HARDWAREID, NULL, (BYTE *)id, sizeof(id) - 2, NULL) &&
        !_stricmp(id, irq_hwid)) return 1;
  }
  SetupDiDestroyDeviceInfoList(*set);
  *set = INVALID_HANDLE_VALUE;
  return 0;
}
static int irq_dev_say(const char *what) {
  DWORD e = GetLastError();
  printf("IRQ: %s failed: error %lu (0x%lX)%s\n", what, (unsigned long)e, (unsigned long)e,
         e == ERROR_ACCESS_DENIED ? ": run this as administrator" : "");
  return 0;
}
/* 1 = it is there and has the driver */
static int irq_dev_make(void) {
  static const GUID system_class = {0x4d36e97d, 0xe325, 0x11ce, {0xbf, 0xc1, 0x08, 0x00, 0x2b, 0xe1, 0x03, 0x18}};
  HDEVINFO set;
  SP_DEVINFO_DATA dev;
  BOOL reboot = FALSE;
  ULONG status = 0, problem = 0;
  int ok = 0, made = 0;
  if (!irq_dev_find(&set, &dev)) {
    set = SetupDiCreateDeviceInfoList(&system_class, NULL);
    if (set == INVALID_HANDLE_VALUE) return irq_dev_say("making the interrupt device (list)");
    memset(&dev, 0, sizeof(dev));
    dev.cbSize = sizeof(dev);
    if (!SetupDiCreateDeviceInfoA(set, "IT8888IRQ", &system_class, "ISA8888 hardware interrupt", NULL, DICD_GENERATE_ID, &dev) ||
        !SetupDiSetDeviceRegistryPropertyA(set, &dev, SPDRP_HARDWAREID, (const BYTE *)irq_hwid, sizeof(irq_hwid)) ||
        !SetupDiCallClassInstaller(DIF_REGISTERDEVICE, set, &dev)) {
      irq_dev_say("making the interrupt device");
      SetupDiDestroyDeviceInfoList(set);
      return 0;
    }
    made = 1;
  }
  ok = CM_Get_DevNode_Status(&status, &problem, dev.DevInst, 0) == CR_SUCCESS && (status & DN_DRIVER_LOADED);
  if (!ok) {                               /* new, or its driver went with a reinstall */
    ok = DiInstallDevice(NULL, set, &dev, NULL, 0, &reboot);
    if (!ok) {
      irq_dev_say("installing the driver for the interrupt device");
      if (made) SetupDiCallClassInstaller(DIF_REMOVE, set, &dev);
    } else if (reboot) puts("IRQ: Windows wants a restart of the PC for the interrupt device");
  }
  SetupDiDestroyDeviceInfoList(set);
  return ok;
}
/* A new start of the device: it asks again.  Its CM problem, or -1. */
static int irq_dev_restart(void) {
  HDEVINFO set;
  SP_DEVINFO_DATA dev;
  ULONG status = 0, problem = 0;
  CONFIGRET c;
  if (!irq_dev_find(&set, &dev)) return -1;
  c = CM_Disable_DevNode(dev.DevInst, 0);
  if (c != CR_SUCCESS) printf("IRQ: the interrupt device could not be stopped (CM %lu)\n", (unsigned long)c);
  Sleep(300);
  c = CM_Enable_DevNode(dev.DevInst, 0);
  if (c != CR_SUCCESS) printf("IRQ: the interrupt device could not be started (CM %lu)\n", (unsigned long)c);
  Sleep(300);
  c = CM_Get_DevNode_Status(&status, &problem, dev.DevInst, 0);
  SetupDiDestroyDeviceInfoList(set);
  return c != CR_SUCCESS ? -1 : (status & DN_HAS_PROBLEM) ? (int)problem : 0;
}
static int irq_dev_remove(void) {
  HDEVINFO set;
  SP_DEVINFO_DATA dev;
  int n = 0;
  while (n < 4 && irq_dev_find(&set, &dev)) {
    BOOL ok = SetupDiCallClassInstaller(DIF_REMOVE, set, &dev);
    if (!ok) irq_dev_say("removing the interrupt device");
    SetupDiDestroyDeviceInfoList(set);
    if (!ok) return -1;
    ++n;
  }
  return n;
}
/* Asks each way in turn until Windows gives the number.  0 = given. */
static int irq_on(HANDLE h, uint32_t gsi) {
  static const char *const way[] = {"PCI bus 0", "the ISA bus"};
  IT8888_IRQ_INFO f;
  IT8888_IRQ_SET s;
  DWORD r = 0;
  uint32_t b;
  int i, problem;
  if (!irq_dev_make()) return 1;
  for (b = IT8888_IRQ_BUS_PCI; b <= IT8888_IRQ_BUS_ISA; ++b) {
    for (i = 0; i < 50 && !irq_info(h, &f) && !(f.Flags & IT8888_IRQ_F_DEVICE); ++i) Sleep(100);
    if (!(f.Flags & IT8888_IRQ_F_DEVICE)) { puts("IRQ: the interrupt device did not start"); return 1; }
    memset(&s, 0, sizeof(s));
    s.Version = IT8888_IRQ_VERSION; s.Enable = 1; s.Gsi = gsi; s.Bus = b;
    if (!ioctl(h, IOCTL_IT8888_IRQ_SET, &s, sizeof(s), NULL, 0, &r)) return 1;
    printf("asking for interrupt %u through %s\n", gsi, way[b]);
    problem = irq_dev_restart();
    for (i = 0; i < 50 && !irq_info(h, &f); ++i) {
      if ((f.Flags & IT8888_IRQ_F_GIVEN) || f.State >= IT8888_IRQ_STATE_REFUSED) break;
      Sleep(100);
    }
    printf("  problem code %d, state %u, asked %u (status %08X), vector %X level %u\n", problem, f.State,
           (f.Flags & IT8888_IRQ_F_ASKED) ? 1u : 0u, f.AskStatus, f.Vector, f.Level);
    if ((f.Flags & IT8888_IRQ_F_GIVEN) && f.GivenGsi == gsi) { printf("IRQ: GIVEN %u, until the PC restarts\n", gsi); return 0; }
  }
  puts("IRQ: REFUSED by Windows, both ways");
  return 1;
}
static int cmd_irq(HANDLE h, int ac, char **av) {
  static const char *const st[] = {"off", "on", "asked, start not finished", "REFUSED by Windows", "FAILED: the start that asked for it never finished"};
  static const char *const why[] = {"", "the bridges above the card were not found", "no interrupt table above the card",
                                    "the table does not have this slot", "the table names a link device, not a number"};
  IT8888_IRQ_INFO f;
  IT8888_IRQ_FIND d;
  IT8888_IRQ_SET s;
  DWORD r = 0;
  unsigned i, n = 1000, want = 0;
  int generic = 0;
  const char *sub = ac > 2 ? av[2] : "";
  setvbuf(stdout, NULL, _IONBF, 0);
  if (*sub && strcmp(sub, "on") && strcmp(sub, "off") && strcmp(sub, "test")) {
    puts("irq        what the driver has, and the interrupt number of this slot (no card access)\n"
         "irq on     find the number and get it from Windows (administrator), once after every restart of the PC; irq off gives it back\n"
         "irq test [ne2k] [gus] [n=1000] [generic]   real interrupts from the cards, after `setup`\n"
         "  generic: the driver only switches the line off and on and never touches the card, as for DOSBox-X\n"
         "  Needs the board that connects the ISA IRQs to the slot's INTA#. A PicoGUS must be in GUS mode.");
    return 2;
  }
  if (irq_info(h, &f)) { puts("IRQ: this driver has no hardware interrupts (before contract 6)"); return 1; }
  if (!strcmp(sub, "test")) {
    int bad = 0, ok = 0;
    for (i = 3; i < (unsigned)ac; ++i) {
      if (!strcmp(av[i], "ne2k")) want |= 1;
      else if (!strcmp(av[i], "gus")) want |= 2;
      else if (!strcmp(av[i], "generic")) generic = 1;
      else if (!strncmp(av[i], "n=", 2) && u32(av[i] + 2)) n = u32(av[i] + 2);
      else { printf("irq test: %s?\n", av[i]); return 2; }
    }
    if (!(f.Flags & IT8888_IRQ_F_GIVEN)) { puts("IRQ: Windows has given the card no interrupt. Run `irq on` first"); return 1; }
    printf("interrupt %u\n", f.GivenGsi);
    for (i = 0; i < 2; ++i) {
      int c;
      if (want && !(want & (1u << i))) continue;
      c = irq_test_card(h, &irq_cards[i], n, generic);
      if (c == 0) ++ok; else if (c == 1 || want) ++bad;
    }
    printf("\nIRQ TEST: %s\n", bad ? "FAILED" : ok ? "PASSED" : "NO CARD");
    return bad || !ok;
  }
  if (!strcmp(sub, "off")) {
    memset(&s, 0, sizeof(s));
    s.Version = IT8888_IRQ_VERSION;
    if (f.Flags & IT8888_IRQ_F_DEVICE && !ioctl(h, IOCTL_IT8888_IRQ_SET, &s, sizeof(s), NULL, 0, &r)) return 1;
    if (irq_dev_remove() < 0) return 1;
    puts("IRQ: OFF");
    return 0;
  }
  memset(&d, 0, sizeof(d));
  if (!ioctl(h, IOCTL_IT8888_IRQ_FIND, NULL, 0, &d, sizeof(d), &r)) return 1;
  for (i = 0; i < d.Steps && i < IT8888_IRQ_FIND_STEPS; ++i)
    printf("  bridge %u:%u.%u: INT%c# below it\n", d.Step[i].Bus, d.Step[i].Device, d.Step[i].Function, 'A' + (d.Step[i].Pin & 3));
  if (d.Result != IT8888_IRQ_FIND_OK) printf("the slot's interrupt number: not found (%s)\n", d.Result < 5 ? why[d.Result] : "?");
  else printf("the slot's interrupt number: %u\n", d.Gsi);
  if (!strcmp(sub, "on")) {
    if (d.Result != IT8888_IRQ_FIND_OK) { puts("IRQ: NOT CHANGED"); return 1; }
    return irq_on(h, d.Gsi);
  }
  printf("asking Windows for it: %s%s\n", f.State < 5 ? st[f.State] : "?", f.State == IT8888_IRQ_STATE_ON && !(f.Flags & IT8888_IRQ_F_ASKED) ?
         ", from the next start of the device" : "");
  if (!(f.Flags & IT8888_IRQ_F_DEVICE)) puts("the interrupt device is not there (`irq on` makes it)");
  if (f.Flags & IT8888_IRQ_F_GIVEN) printf("IRQ: GIVEN %u%s\n", f.GivenGsi, f.GivenGsi == d.Gsi ? "" : " (not this slot's number: run `irq on` again)");
  else puts("IRQ: NONE");
  return 0;
}
#else
static int cmd_irq(HANDLE h, int ac, char **av) {
  (void)h; (void)ac; (void)av;
  puts("IRQ: not in the simulated card");
  return 1;
}
#endif
/* commands that show the driver's answers as they are; every other one compares with 8xxx values */
static int is_raw_cmd(const char *c) {
  static const char *const raw[] = {"info", "setup", "modem-test", "modem-sound", "scsi-test", "ide-test", "io-test", "pgus-test", "pgus-set", "dumpcfg", "cfgread", "cfgwrite", "window", "in", "out", "init", "alias", "aspm", "alive",
    "bridge-path", "bridge-open", "bridge-iowin", "bridge-reset", "recover", "ddma-precheck", "pci-dumpcfg", "pci-cfgread", "pci-cfgwrite",
    "ddma-arm", "ddma-start", "ddma-poll", "ddma-status", "ddma-finish", "ddma-r8", "ddma-w8", "ddma-clear", "trace", "trace-clear",
    "channels", "irq", "irq-status", "irq-ack", "wait-irq", "panic-reset", "clear-errors", "version", "state", "safety"};
  unsigned i;
  for (i = 0; i < sizeof(raw) / sizeof(raw[0]); ++i) if (!strcmp(c, raw[i])) return 1;
  return !strncmp(c, "dma-", 4) || (c[0] == 'v' && strlen(c) < 9);
}
int main(int ac, char **av) {
  if (ac < 2) {
    usage();
    return 2;
  }
  /* card=<which> before the command (or IT8888_CARD): which ISA8888 */
  if (!strncmp(av[1], "card=", 5)) {
    _putenv_s("IT8888_CARD", av[1] + 5);
    av[1] = av[0];
    ++av; --ac;
    if (ac < 2) { usage(); return 2; }
  }
  if (!strcmp(av[1], "cards")) return cmd_cards();
  int rc = 0;
  HANDLE h = open_dev(&rc);
  if (h == INVALID_HANDLE_VALUE)
    return rc;
  rc = 0;
  char *c = av[1];
  xl_raw = is_raw_cmd(c);
  if (xl_alias != 0x8000u && !xl_raw)
    fprintf(stderr, "card %u: its ports are %04X-%04X; 8xxx below means %Xxxx\n", the_card.number, (unsigned)xl_alias,
            (unsigned)xl_alias + 0xFFFu, (unsigned)xl_alias >> 12);
#define IS(x) strcmp(c, x) == 0
  /* 2026-12-14: with the one-owner driver, say BUSY before any command if
     another program owns it (GET_STATE: no bus cycle); a stage test then never
     starts, so no card-state marker can be left by a refusal. */
  if (IS("version"))
    return cmd_version(h); /* no bus cycle */
  if (IS("state")) {
    return cmd_state(h);   /* the handle closes at exit */
  }
  if (IS("safety"))
    return cmd_safety(h, ac, av);   /* driver checks only, no bus cycle */
  if (IS("aspm") && ac > 2 && strcmp(av[2], "auto") == 0)
    return cmd_aspm_auto(h, ac, av);   /* show works while another program owns the card */
  if (IS("recover"))
    return cmd_recover(h, ac, av);   /* for when drv_busy says stop; another owner gets REFUSED */
  {
    int b = drv_busy(h);
    if (b == 1)
      return 4;   /* nothing sent; the handle closes at exit */
    if (b == 2)
      return 6;   /* Part E: the driver's slow stop is latched */
    if (b == 3)
      return 7;   /* the slot lost its power */
  }
  if (IS("info"))
    rc = cmd_info(h);
  else if (IS("alive"))
    rc = cmd_alive(h);
  else if (IS("aspm"))
    rc = cmd_aspm(h, ac, av);
  else if (IS("bridge-path"))
    rc = cmd_bridge_path(h, ac, av);
  else if (IS("bridge-open"))
    rc = cmd_bridge_open(h, ac, av);
  else if (IS("alias"))
    rc = cmd_alias(h, ac, av);
  else if (IS("channels"))
    rc = cmd_channels(h, ac, av);
  else if (IS("setup"))
    rc = cmd_setup(h, ac, av);
  else if (IS("pgus-test"))
    rc = cmd_pgus_test(h, ac, av);
  else if (IS("pgus-set"))
    rc = cmd_pgus_set(h, ac, av);
  else if (IS("io-test"))
    rc = cmd_io_test(h, ac, av);
  else if (IS("ide-test"))
    rc = cmd_ide_test(h, ac, av);
  else if (IS("scsi-test"))
    rc = cmd_scsi_test(h, ac, av);
  else if (IS("modem-test"))
    rc = cmd_modem_test(h, ac, av);
  else if (IS("modem-sound"))
    rc = cmd_modem_sound(h, ac, av);
  else if (IS("mem-open"))
    rc = cmd_mem_open(h, ac, av);
  else if (IS("mem-scan"))
    rc = cmd_mem_scan(h, ac, av);
  else if (IS("mem-read"))
    rc = cmd_mem_read(h, ac, av);
  else if (IS("mem-write"))
    rc = cmd_mem_write(h, ac, av);
  else if (IS("mem-test"))
    rc = cmd_mem_test(h, ac, av);
  else if (IS("bridge-reset"))
    rc = cmd_bridge_reset(h, ac, av);
  else if (IS("ddma-precheck"))
    rc = cmd_ddma_precheck(h, ac, av);
  else if (IS("ddma-step-test"))
    rc = cmd_ddma_step_test(h, ac, av);
  else if (IS("dma16-test"))
    rc = cmd_dma16_test(h, ac, av);
  else if (IS("sb-step-test"))
    rc = cmd_sb_step_test(h, ac, av);
  else if (IS("pgus-check"))
    rc = cmd_pgus_check(h, ac, av);
  else if (IS("fdc-write-image"))
    rc = cmd_fdc_write_image(h, ac, av);
  else if (IS("fdc-write-test"))
    rc = cmd_fdc_write_test(h, ac, av);
  else if (IS("fdc-image"))
    rc = cmd_fdc_image(h, ac, av);
  else if (IS("fdc-gus-image"))
    rc = cmd_fdc_gus_image(h, ac, av);
  else if (IS("fdc-read"))
    rc = cmd_fdc_read(h, ac, av);
  else if (IS("port-cfg-probe"))
    rc = cmd_port_cfg_probe(h, ac, av);
  else if (IS("io-timing"))
    rc = cmd_io_timing(h, ac, av);
  else if (IS("dumpcfg"))
    rc = cmd_dumpcfg(h); else if (IS("pci-dumpcfg")) rc = cmd_pci_dumpcfg(h, ac, av); else if (IS("pci-cfgread")) rc = cmd_pci_cfgread(h, ac, av); else if (IS("pci-cfgwrite")) rc = cmd_pci_cfgwrite(h, ac, av); else if (IS("bridge-iowin")) rc = cmd_bridge_iowin(h, ac, av);
  else if (IS("init"))
    rc = cmd_init(h);
  else if (IS("cfgread"))
    rc = cmd_cfgread(h, ac, av);
  else if (IS("cfgwrite"))
    rc = cmd_cfgwrite(h, ac, av);
  else if (IS("window"))
    rc = cmd_window(h, ac, av);
  else if (IS("in"))
    rc = cmd_in(h, ac, av);
  else if (IS("out"))
    rc = cmd_out(h, ac, av);
  else if (IS("dma-alloc"))
    rc = cmd_dma_alloc(h, ac, av);
  else if (IS("dma-alloc-low"))
    rc = cmd_dma_alloc_low(h, ac, av);
  else if (IS("dma-info"))
    rc = cmd_dma_info(h); else if (IS("dma-fill")) rc = cmd_dma_fill(h, ac, av); else if (IS("dma-dump")) rc = cmd_dma_dump(h, ac, av); else if (IS("dma-check")) rc = cmd_dma_check(h, ac, av);
  else if (IS("dma-free"))
    rc = cmd_simple(h, IOCTL_IT8888_DMA_FREE);
  else if (IS("vreset"))
    rc = cmd_simple(h, IOCTL_IT8888_8237_RESET);
  else if (IS("vout"))
    rc = cmd_vout(h, ac, av);
  else if (IS("vin"))
    rc = cmd_vin(h, ac, av);
  else if (IS("vsnap"))
    rc = cmd_vsnap(h);
  else if (IS("vprepare"))
    rc = cmd_vprepare(h, ac, av);
  else if (IS("ddma-arm"))
    rc = cmd_ddma_arm(h, ac, av);
  else if (IS("ddma-start"))
    rc = cmd_ddma_status(h, IOCTL_IT8888_DDMA_START);
  else if (IS("ddma-poll"))
    rc = cmd_ddma_status(h, IOCTL_IT8888_DDMA_POLL);
  else if (IS("ddma-finish")) rc = cmd_ddma_finish(h);
  else if (IS("gus-ddma-tone-test")) rc = cmd_gus_ddma_tone_test(h, ac, av);
  else if (IS("gus-ddma-wav-stream")) rc = cmd_gus_ddma_wav_stream(h, ac, av);
  else if (IS("ddma-status"))
    rc = cmd_ddma_status(h, IOCTL_IT8888_DDMA_STATUS); else if (IS("ddma-r8")) rc = cmd_ddma_r8(h, ac, av); else if (IS("ddma-w8")) rc = cmd_ddma_w8(h, ac, av); 
  else if (IS("ddma-clear"))
    rc = cmd_simple(h, IOCTL_IT8888_DDMA_CLEAR);
  else if (IS("irq"))
    rc = cmd_irq(h, ac, av);
  else if (IS("irq-status"))
    rc = cmd_irq_status(h);
  else if (IS("irq-ack"))
    rc = cmd_simple(h, IOCTL_IT8888_IRQ_ACK);
  else if (IS("wait-irq"))
    rc = cmd_wait_irq(h, ac, av);
  else if (IS("trace"))
    rc = cmd_trace(h);
  else if (IS("trace-clear"))
    rc = cmd_simple(h, IOCTL_IT8888_TRACE_CLEAR);
  else if (IS("panic-reset"))
    rc = cmd_simple(h, IOCTL_IT8888_PANIC_RESET);
  else if (IS("clear-errors"))
    { cfg_settle(h); rc = cmd_simple(h, IOCTL_IT8888_CLEAR_ERRORS); }
else if (IS("pgus-fwstring")) rc = cmd_pgus_fwstring(h, ac, av);
else if (IS("pgus-read8")) rc = cmd_pgus_read8(h, ac, av);
else if (IS("pgus-write8")) rc = cmd_pgus_write8(h, ac, av);
else if (IS("gus-dma-kick")) rc = cmd_gus_dma_kick(h, ac, av);else if (IS("ddma-probe-ch-safe")) rc = cmd_ddma_probe_ch_safe_defined(h, ac, av);
else if (IS("gus-dram-dump")) rc = cmd_gus_dram_dump(h, ac, av);
else if (IS("gus-voice-stop")) rc = cmd_gus_voice_stop(h, ac, av);else if (IS("gus-dram-fill-safe")) rc = cmd_gus_dram_fill_safe(h, ac, av);else if (IS("gus-known-good-selftest-safe")) rc = cmd_gus_known_good_selftest_safe(h, ac, av);else if (IS("gus-dma-state-safe")) rc = cmd_gus_dma_state_safe(h, ac, av);  else if (IS("gus-ddma-land-low-safe"))
    rc = cmd_gus_ddma_land_low_safe(h, ac, av);
  else if (IS("gus-ddma-wav-load-low-safe"))
    rc = cmd_gus_ddma_wav_load_low_safe(h, ac, av);
  else if (IS("gus-play-loaded-region-safe"))
    rc = cmd_gus_play_loaded_region_safe(h, ac, av);
  else if (IS("dma-ramp"))
    rc = cmd_dma_ramp(h, ac, av);else {
    usage();
    rc = 2;
  }
  CloseHandle(h);
  return rc;
}






































































