#pragma once
#ifndef IT8888_TRACE_MAX_USER
#define IT8888_TRACE_MAX_USER 256u
#endif
#ifndef IT8888VDMA_PUBLIC_H
#define IT8888VDMA_PUBLIC_H

/*
   Shared user/kernel IOCTL contract.

   IMPORTANT:
   - Kernel-mode builds must NOT include the user-mode header winioctl.h.
     It pulls in UM-only typedefs such as DWORD and causes cascades of syntax
     errors when compiled after ntddk.h/wdf.h.
   - In kernel mode, ntddk.h/wdm.h already define CTL_CODE, METHOD_BUFFERED,
     FILE_ANY_ACCESS, etc. it8888.h includes ntddk.h before this header.
   - In user mode, include Windows.h/winioctl.h and stdint.h.
*/

#if defined(_KERNEL_MODE) || defined(_NTDDK_) || defined(_WDMDDK_) || \
    defined(_NTDDK_INCLUDED_) || defined(_WDF_H_)
/* Kernel mode: fixed-width aliases backed by WDK types. */
typedef UINT8 uint8_t;
typedef UINT16 uint16_t;
typedef UINT32 uint32_t;
typedef UINT64 uint64_t;
#else
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <stdint.h>
#include <windows.h>
#include <winioctl.h>
#endif

#define IT8888_DEVICE_DOS_NAME "\\\\.\\IT8888VDMA"
/* Several IT8888 cards in one PC (contract 3): the first card the driver starts
   is \\.\IT8888VDMA, the next ones \\.\IT8888VDMA2 to \\.\IT8888VDMA8.  The
   order can change when a card moves to another slot: IOCTL_IT8888_GET_CARD
   says which card a name is. */
#define IT8888_MAX_CARDS 8u
#define IT8888_NT_DEVICE_NAME L"\\Device\\IT8888VDMA"
#define IT8888_DOS_DEVICE_NAME L"\\DosDevices\\IT8888VDMA"

#define IT8888_VENDOR_ID_DEFAULT 0x1283
#define IT8888_DEVICE_ID_DEFAULT 0x8888

#define FILE_DEVICE_IT8888VDMA 0x8888

/* A control code is a DWORD.  CTL_CODE alone is a negative int for a device type
   from 8000h on, which every call would convert. */
#define IT8888_IOCTL(index, method, access) \
  ((unsigned long)CTL_CODE(FILE_DEVICE_IT8888VDMA, (index), (method), (access)))

#define IOCTL_IT8888_GET_INFO \
  IT8888_IOCTL(0x800, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_IT8888_CFG_READ \
  IT8888_IOCTL(0x801, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_IT8888_CFG_WRITE \
  IT8888_IOCTL(0x802, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_IT8888_PORT_READ \
  IT8888_IOCTL(0x803, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_IT8888_PORT_WRITE \
  IT8888_IOCTL(0x804, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_IT8888_INIT_DEFAULT \
  IT8888_IOCTL(0x805, METHOD_BUFFERED, FILE_ANY_ACCESS)
#ifndef IT8888_DMA_ALLOC_FLAG_BELOW_16M
#define IT8888_DMA_ALLOC_FLAG_BELOW_16M 0x00000001u
#endif

#define IOCTL_IT8888_DMA_ALLOC \
  IT8888_IOCTL(0x806, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_IT8888_DMA_FREE \
  IT8888_IOCTL(0x807, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_IT8888_DMA_INFO \
  IT8888_IOCTL(0x808, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_IT8888_DMA_FILL \
    IT8888_IOCTL(0x80A, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_IT8888_DMA_DUMP \
    IT8888_IOCTL(0x80B, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_IT8888_DMA_WRITE \
    IT8888_IOCTL(0x80D, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_IT8888_DMA_CHECK \
    IT8888_IOCTL(0x80C, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_IT8888_DDMA_R8 \
    IT8888_IOCTL(0x810, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_IT8888_DDMA_W8 \
    IT8888_IOCTL(0x811, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_IT8888_DDMA_PROBE \
    IT8888_IOCTL(0x812, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_IT8888_PCI_CFGRW \
    IT8888_IOCTL(0x8F1, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_IT8888_BRIDGE_IOWIN \
    IT8888_IOCTL(0x8F2, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_IT8888_PCI_DUMPCFG \
    IT8888_IOCTL(0x8F0, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_IT8888_DEBUG_DUMP \
  IT8888_IOCTL(0x809, METHOD_BUFFERED, FILE_ANY_ACCESS)

#define IOCTL_IT8888_8237_RESET \
  IT8888_IOCTL(0x820, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_IT8888_8237_OUT \
  IT8888_IOCTL(0x821, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_IT8888_8237_IN \
  IT8888_IOCTL(0x822, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_IT8888_8237_SNAPSHOT \
  IT8888_IOCTL(0x823, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_IT8888_8237_PREPARE \
  IT8888_IOCTL(0x824, METHOD_BUFFERED, FILE_ANY_ACCESS)

#define IOCTL_IT8888_DDMA_ARM \
  IT8888_IOCTL(0x840, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_IT8888_DDMA_START \
  IT8888_IOCTL(0x841, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_IT8888_DDMA_POLL \
  IT8888_IOCTL(0x842, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_IT8888_DDMA_STATUS \
  IT8888_IOCTL(0x843, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_IT8888_DDMA_CLEAR \
  IT8888_IOCTL(0x844, METHOD_BUFFERED, FILE_ANY_ACCESS)
/* Pass 2026-12-01: tear a completed channel down with posted writes only. */
#define IOCTL_IT8888_DDMA_FINISH \
  IT8888_IOCTL(0x845, METHOD_BUFFERED, FILE_ANY_ACCESS)

#define IOCTL_IT8888_IRQ_STATUS \
  IT8888_IOCTL(0x860, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_IT8888_IRQ_ACK \
  IT8888_IOCTL(0x861, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_IT8888_WAIT_IRQ \
  IT8888_IOCTL(0x862, METHOD_BUFFERED, FILE_ANY_ACCESS)
/* IRQ_FIND, IRQ_SET, IRQ_ARM, IRQ_DISARM, IRQ_INFO (0x863-0x867): below */

#define IOCTL_IT8888_TRACE_GET \
  IT8888_IOCTL(0x880, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_IT8888_TRACE_CLEAR \
  IT8888_IOCTL(0x881, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_IT8888_PANIC_RESET \
  IT8888_IOCTL(0x882, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_IT8888_CLEAR_ERRORS \
  IT8888_IOCTL(0x883, METHOD_BUFFERED, FILE_ANY_ACCESS)
/* Added 2026-12-11: a list of port reads/writes in one call (the DOSBox-X
   bridge's GUS uploads).  Same port allowlist and port access as
   PORT_READ/PORT_WRITE.  Input: IT8888_PORT_BATCH_HEADER then Count ops,
   exact length.  Output (optional unless an op reads): one uint32_t per op,
   the value read (writes: the value written).  All ops are checked before
   any runs; a bad op fails the whole call with nothing done.  Drivers
   older than this answer STATUS_INVALID_DEVICE_REQUEST (Win32
   ERROR_INVALID_FUNCTION); a batch with Count 0 is a harmless probe. */
#define IOCTL_IT8888_PORT_BATCH \
  IT8888_IOCTL(0x830, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IT8888_BATCH_VERSION 1u
#define IT8888_BATCH_MAX_OPS 4096u
#define IT8888_BATCH_MAX_DELAY_US 500u          /* per op, after it */
#define IT8888_BATCH_MAX_TOTAL_DELAY_US 50000u  /* all delays in one call */
#define IT8888_BATCH_OP_WRITE 0x01u             /* else a read */

#define IT8888_DDMA_FLAG_DRY_RUN 0x00000001u
#define IT8888_DDMA_FLAG_MASTER_CLEAR 0x00000040u
#define IT8888_DDMA_FLAG_UNMASK 0x00000080u
#define IT8888_DDMA_FLAG_SOFT_REQUEST 0x00000100u
#define IT8888_DDMA_FLAG_NO_CFG_INIT 0x00000200u
#define IT8888_DDMA_FLAG_POLL_AFTER 0x00000400u
#ifndef IT8888_DDMA_FLAG_ALLOW_32BIT
#define IT8888_DDMA_FLAG_ALLOW_32BIT      0x00001000u
#endif
/* 2026-12-12 (build only, unproven): program the 8237 mode register with
   auto-initialize (bit 4).  At terminal count the channel reloads its base
   address/count and stays live, so a looping RAM->ISA stream needs no re-arm.
   Drivers without IT8888_FEATURE_DDMA_AUTOINIT ignore this bit. */
#ifndef IT8888_DDMA_FLAG_AUTOINIT
#define IT8888_DDMA_FLAG_AUTOINIT         0x00004000u
#endif
#ifndef IT8888_DDMA_FLAG_NO_READBACK_ARM
#define IT8888_DDMA_FLAG_NO_READBACK_ARM  0x00002000u
#endif


#define IT8888_DIR_VERIFY 0u
#define IT8888_DIR_ISA_TO_RAM 1u
#define IT8888_DIR_RAM_TO_ISA 2u

#define IT8888_DMA_DUMP_MAX 256

#ifndef IT8888_DMA_WRITE_MAX
#define IT8888_DMA_WRITE_MAX 65536
#endif
#define IT8888_TRACE_RING_SIZE 512

#pragma pack(push, 1)

typedef struct IT8888_PCI_CFG_RW {
    uint8_t Bus;
    uint8_t Device;
    uint8_t Function;
    uint8_t Offset;
    uint8_t Width;
    uint8_t Write;
    uint8_t Reserved[2];
    uint32_t Value;
    uint32_t Bytes;
    uint32_t Status;
} IT8888_PCI_CFG_RW, *PIT8888_PCI_CFG_RW;

typedef struct IT8888_BRIDGE_IOWIN {
    uint8_t Bus;
    uint8_t Device;
    uint8_t Function;
    uint8_t Reserved;
    uint32_t Base;
    uint32_t Limit;
    uint16_t OldCommand;
    uint16_t NewCommand;
    uint8_t OldIoBase;
    uint8_t OldIoLimit;
    uint8_t NewIoBase;
    uint8_t NewIoLimit;
    uint16_t OldIoBaseUpper;
    uint16_t OldIoLimitUpper;
    uint16_t NewIoBaseUpper;
    uint16_t NewIoLimitUpper;
    uint32_t Status;
} IT8888_BRIDGE_IOWIN, *PIT8888_BRIDGE_IOWIN;
typedef struct IT8888_PCI_CFG_DUMP {
    uint8_t Bus;
    uint8_t Device;
    uint8_t Function;
    uint8_t Reserved;
    uint32_t BytesRead;
    uint32_t Status;
    uint8_t Data[256];
} IT8888_PCI_CFG_DUMP, *PIT8888_PCI_CFG_DUMP;
typedef struct IT8888_INFO
{
  uint16_t VendorId;
  uint16_t DeviceId;
  uint8_t RevisionId;
  uint8_t Bus;
  uint8_t Device;
  uint8_t Function;
  uint8_t Started;
  uint32_t PciCommandStatus;
  uint32_t Cfg40;
  uint32_t Cfg44;
  uint32_t Cfg48;
  uint32_t Cfg4C;
  uint32_t Cfg50;
  uint32_t Cfg54;
  uint16_t DdmaBase[8];
  uint64_t DmaLogicalAddress;
  uint32_t DmaSize;
  uint32_t IrqCount;
  uint32_t LastPciStatus;
} IT8888_INFO, *PIT8888_INFO;

/* IT8888_CFG_ACCESS.Reserved / IT8888_PCI_CFG_RW.Reserved[0]: do not do the
   throw-away config read first (drivers from 2026-12-12 do one before every
   config access, because the first config cycle after I/O is lost; older
   drivers ignore this byte).  For diagnostics only. */
#define IT8888_CFG_FLAG_RAW 0x01u
/* CFG_WRITE only, contract 5: behind an ASM1083 write a fast window as it is,
   not as slow.  For the recovery test (testbed/recover.ps1 -Test): the next
   card access through it makes the config read after that time out. */
#define IT8888_CFG_FLAG_KEEP_SPEED 0x02u

/* IOCTL_IT8888_GET_FEATURES (added 2026-12-12): out = one uint32_t of
   IT8888_FEATURE_* bits, so a tool can tell which driver build is loaded.
   Older drivers fail it (ERROR_INVALID_FUNCTION): none of these. */
#define IOCTL_IT8888_GET_FEATURES \
  IT8888_IOCTL(0x890, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IT8888_FEATURE_CFG_SETTLE      0x00000001u /* It8888PciRead/Write do a throw-away config read first */
#define IT8888_FEATURE_DDMA_CFG_SETTLE 0x00000002u /* a throw-away config read before every DDMA-window burst */
#define IT8888_FEATURE_DDMA_MASK_FIX   0x00000004u /* finish masks with +F = 01h (else the old 04h) */
#define IT8888_FEATURE_DDMA_AUTOINIT   0x00000008u /* DDMA_ARM honours IT8888_DDMA_FLAG_AUTOINIT */
/* 2026-12-14 (source only, unproven until the person builds and runs the test
   plan in FIX_PLACEMENT_AUDIT.md).  Each one is a compile switch in the driver
   (IT8888_SAFE_* in it8888.h) and reports its bit only when built in. */
#define IT8888_FEATURE_SINGLE_OWNER    0x00000010u /* one handle owns the hardware IOCTLs at a time; others get ERROR_SHARING_VIOLATION (observers may use the hardware-free IOCTLs) */
#define IT8888_FEATURE_CLOSE_SAFE      0x00000020u /* a handle closed with a channel armed: no hardware access, the DMA buffer is kept, the event is latched in GET_STATE */
#define IT8888_FEATURE_CHANNEL_ALLOW   0x00000040u /* DDMA unmask/START only on channels in the allow mask (GET_STATE.ChannelAllowMask) */
#define IT8888_FEATURE_VDMA16_FIX      0x00000080u /* shadow 8237: channels 5/7 address/count and D0h-DEh control ports decoded */
#define IT8888_FEATURE_DPC_ONESHOT     0x00000100u /* the interrupt DPC auto-finishes single-cycle arms only (not AUTOINIT) */
#define IT8888_FEATURE_WAITIRQ_PARALLEL 0x00000200u /* WAIT_IRQ does not hold up other IOCTLs (true from 0.7.3 on: before, it did) */
#define IT8888_FEATURE_NO_FREE_ARMED   0x00000400u /* DMA_FREE / DMA_ALLOC refused while a channel is armed (the card would DMA from freed memory) */
#define IT8888_FEATURE_RULE6_WATCH     0x00000800u /* rule 6 checked in the driver (card write -> card read -> gap -> config/DDMA); counts, refuses only in IT8888_RULE6_REFUSE (GET_SAFETY/SET_SAFETY) */
#define IT8888_FEATURE_SLOW_LATCH      0x00001000u /* every IT8888 port/config access timed; the arm/finish settle read is a gate; IT8888_SLOW_LATCH mode latches a stop for every handle */
#define IT8888_FEATURE_ALIAS           0x00002000u /* IOCTL_IT8888_ALIAS: the high alias block is settable (default 8000h) */
#define IT8888_FEATURE_ASPM_AUTO       0x00004000u /* IOCTL_IT8888_GET_ASPM / SET_ASPM: automatic ASPM on the root port (off by default) */
#define IT8888_FEATURE_CARDS           0x00008000u /* several cards: IOCTL_IT8888_GET_CARD, and every card has its own state, device name and alias block */
#define IT8888_FEATURE_SET_CHANNELS    0x00010000u /* IOCTL_IT8888_SET_CHANNELS: the DMA channel allow mask is settable without a driver restart */

#define IT8888_FEATURE_ISA_MEMORY      0x00020000u /* IOCTL_IT8888_MEM_MAP / MEM_READ / MEM_WRITE: memory on the ISA bus */

#define IT8888_FEATURE_POWER_WATCH     0x00040000u /* after sleep or a Fast Startup the hardware IOCTLs fail (ERROR_DEVICE_NOT_CONNECTED, 1167): IT8888_STATE_POWER_LOST */
#define IT8888_FEATURE_RECOVER         0x00080000u /* IOCTL_IT8888_RECOVER, and IT8888_CFG_FLAG_KEEP_SPEED */

#define IT8888_FEATURE_HW_IRQ          0x00100000u /* IOCTL_IT8888_IRQ_FIND / SET / ARM / DISARM / INFO: a real interrupt from the ISA cards */
#define IT8888_FEATURE_IRQ_GENERIC     0x00200000u /* IT8888_IRQ_GENERIC and IOCTL_IT8888_IRQ_RESUME */

#define IT8888_FEATURE_MEM_LOW         0x00400000u /* IT8888_MEM_LOW in MEM_MAP: ISA memory at its own address, for 8-bit cards */

/* A real hardware interrupt from the ISA cards (contract 6, 2026-12-25), for an
   ISA8888 with the small board that pulls the slot's INTA# from the ISA IRQs.
   IRQ_FIND: which interrupt number the slot's INTA# has in this PC, from the
     firmware's tables (ACPI _PRT).  No bus cycle to the card.  Any handle.
   IRQ_SET: ask Windows for that interrupt, or stop asking.  Kept in the registry
     and done at the next start of the device ROOT\IT8888IRQ, which has to be
     there (`it8888ctl irq on` makes it): ERROR_FILE_NOT_FOUND or similar if
     not.  When Windows refuses, or stops while that device starts, the driver
     does not ask again by itself.
   IRQ_ARM: connect it for one card.  StatusPort & StatusMask is not 0 while the
     card wants attention.  The handler counts, acknowledges (ACK_STATUS writes
     the status bits back; then the Ack writes) and wakes WAIT_IRQ.  Quiet
     switches the card's interrupt off: used by DISARM, at a close, and by the
     handler itself when the line stays active.  Ports as in PORT_WRITE.  The
     card must be quiet before the call.  Not while a DMA channel is armed.
     ERROR_NOT_SUPPORTED (50): Windows gave the device no interrupt.
     ERROR_BUSY (170): armed already, or DMA.  Others: as PORT_READ.
     Result is not OK, and nothing is connected:
       CARD: the card does not answer or already asks (Status).
       LINE: something else holds the line active (Lines, the PIC's IRQ bits),
         which would hang the PC.  FORCE leaves this check out.
       MODE: Windows did not set the line up as level triggered, active low.
   IRQ_ARM with IT8888_IRQ_GENERIC (contract 7): for a caller that brings its own
     card driver, such as an emulator.  The handler knows nothing of the card
     and never touches it: Windows switches the line off, WAIT_IRQ wakes, and
     the line stays off until IRQ_RESUME.  So the caller's driver has the card
     to itself in between.  Only Flags is used, ports and counts are 0.  DMA may
     run at the same time.  The line must not be shared with another device:
     the connect fails then.  Results: OK or MODE.
   IRQ_RESUME: the card has been served, switch the line on again.  A card that
     still asks interrupts again at once.  Any handle, no bus cycle.
     ERROR_NOT_READY (21): not armed that way.
     Nobody calls it for IT8888_IRQ_RESUME_MS: the line comes on by itself for
     a moment (StillActive counts that), WAIT_IRQ stays signalled.
   IRQ_DISARM: card off, interrupt disconnected.
   IRQ_INFO: driver state only, any handle. */
#define IOCTL_IT8888_IRQ_FIND \
  IT8888_IOCTL(0x863, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_IT8888_IRQ_SET \
  IT8888_IOCTL(0x864, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_IT8888_IRQ_ARM \
  IT8888_IOCTL(0x865, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_IT8888_IRQ_DISARM \
  IT8888_IOCTL(0x866, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_IT8888_IRQ_INFO \
  IT8888_IOCTL(0x867, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_IT8888_IRQ_RESUME \
  IT8888_IOCTL(0x868, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IT8888_IRQ_VERSION 2u
#define IT8888_IRQ_GSI_MAX 1023u
#define IT8888_IRQ_FIND_STEPS 8u
#define IT8888_IRQ_FIND_OK       0u
#define IT8888_IRQ_FIND_NO_PATH  1u /* the bridges above the card were not found */
#define IT8888_IRQ_FIND_NO_TABLE 2u /* no interrupt table above the card */
#define IT8888_IRQ_FIND_NO_ENTRY 3u /* the table does not have this slot */
#define IT8888_IRQ_FIND_LINK     4u /* the table names a link device, not a number */
typedef struct IT8888_IRQ_FIND
{
  uint32_t Version;       /* IT8888_IRQ_VERSION */
  uint32_t Result;        /* IT8888_IRQ_FIND_* */
  uint32_t Gsi;           /* the number, 0 = not found */
  uint32_t Steps;         /* bridges passed, the one above the card first */
  struct { uint8_t Bus, Device, Function, Pin; } Step[IT8888_IRQ_FIND_STEPS]; /* Pin: below it, 0 = INTA# */
} IT8888_IRQ_FIND, *PIT8888_IRQ_FIND;

#define IT8888_IRQ_STATE_OFF     0u
#define IT8888_IRQ_STATE_ON      1u /* ask for it at every start */
#define IT8888_IRQ_STATE_TRYING  2u /* asked, and the start is not finished */
#define IT8888_IRQ_STATE_REFUSED 3u /* Windows started the device without it */
#define IT8888_IRQ_STATE_FAILED  4u /* the start that asked for it never finished */
#define IT8888_IRQ_BUS_PCI 0u
#define IT8888_IRQ_BUS_ISA 1u
typedef struct IT8888_IRQ_SET
{
  uint32_t Version;
  uint32_t Enable;        /* 1 = on, 0 = off */
  uint32_t Gsi;           /* on: the number from IRQ_FIND */
  uint32_t Bus;           /* IT8888_IRQ_BUS_*: whose interrupt controller to ask */
} IT8888_IRQ_SET, *PIT8888_IRQ_SET;

#define IT8888_IRQ_OPS 6u
#define IT8888_IRQ_ACK_STATUS 0x00000001u
#define IT8888_IRQ_FORCE      0x00000002u
#define IT8888_IRQ_GENERIC    0x00000004u /* alone: see IRQ_ARM */
#define IT8888_IRQ_RESUME_MS  2000u
#define IT8888_IRQ_ARM_OK   0u
#define IT8888_IRQ_ARM_CARD 1u
#define IT8888_IRQ_ARM_LINE 2u
#define IT8888_IRQ_ARM_MODE 3u
typedef struct IT8888_IRQ_OP
{
  uint16_t Port;
  uint8_t  Value;
  uint8_t  Reserved;
} IT8888_IRQ_OP;
typedef struct IT8888_IRQ_ARM
{
  uint32_t Version;
  uint32_t Flags;         /* IT8888_IRQ_ACK_STATUS and IT8888_IRQ_FORCE, or IT8888_IRQ_GENERIC */
  uint16_t StatusPort;
  uint8_t  StatusMask;
  uint8_t  AckCount;
  uint8_t  QuietCount;    /* at least 1 */
  uint8_t  Reserved[3];
  IT8888_IRQ_OP Ack[IT8888_IRQ_OPS];
  IT8888_IRQ_OP Quiet[IT8888_IRQ_OPS];
  uint32_t Result;        /* out: IT8888_IRQ_ARM_* */
  uint32_t Status;        /* out */
  uint32_t Lines;         /* out */
} IT8888_IRQ_ARM, *PIT8888_IRQ_ARM;

#define IT8888_IRQ_F_ASKED 0x00000001u /* this start asked for the interrupt */
#define IT8888_IRQ_F_GIVEN 0x00000002u /* and Windows gave one: GivenGsi */
#define IT8888_IRQ_F_ARMED 0x00000004u
#define IT8888_IRQ_F_DEVICE 0x00000008u /* ROOT\IT8888IRQ is there */
#define IT8888_IRQ_QUIET_STUCK 1u /* the card did not let go: the handler switched its interrupt off */
#define IT8888_IRQ_QUIET_STORM 2u /* something else held the line */
#define IT8888_IRQ_QUIET_MASKED 3u /* and still did with the card off: the line was switched off */
typedef struct IT8888_IRQ_INFO
{
  uint32_t Version;
  uint32_t State;         /* IT8888_IRQ_STATE_*, as in the registry now */
  uint32_t Gsi;           /* the number to ask for */
  uint32_t Flags;
  uint32_t GivenGsi;
  uint32_t Count;         /* since the last ARM: interrupts from the card */
  uint32_t NotOurs;       /*   calls for another device on the line */
  uint32_t StillActive;   /*   acknowledged, and the card still asked; GENERIC: no IRQ_RESUME in time */
  uint32_t Quieted;       /*   IT8888_IRQ_QUIET_* */
  uint32_t Bus;           /* as in IRQ_SET */
  uint32_t AskStatus;     /* NTSTATUS of adding it to the requirements */
  uint32_t Vector, Level; /* as Windows gave it */
  uint32_t Entry;         /* the line's I/O APIC entry at the last ARM, bits 0-31; 0 = not known */
  uint64_t LastQpc;       /* QueryPerformanceCounter at the last one */
} IT8888_IRQ_INFO, *PIT8888_IRQ_INFO;

/* IOCTL_IT8888_RECOVER (contract 5, 2026-12-24): back to a clean card without
   switching the PC off.  Resets the PCIe link of the slot from its root port,
   gives the bridge its registers back, resets the PCI and ISA bus behind it and
   reads the IT8888 once; no answer: twice more with longer resets.  3 to 20
   seconds.  Works while the slow stop, POWER_LOST or an abandoned DMA arm is
   recorded, and clears them when the IT8888 answers.  It is then at power-on
   values and every ISA card has been reset: run the card setup again.
   The owner only.  Without GO: only says whether it is possible (no bus cycle).
   After a failure the slow stop stays latched: power off.
   Proven only as far as docs/isa8888/asm1083.md says. */
#define IOCTL_IT8888_RECOVER \
  IT8888_IOCTL(0x89D, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IT8888_RECOVER_VERSION 1u
#define IT8888_RECOVER_GO          0x00000001u
#define IT8888_RECOVER_OK          0u /* with GO: the IT8888 answers again; without: possible */
#define IT8888_RECOVER_UNSUPPORTED 1u /* no PCIe root port right above the bridge, or the bridge was not healthy when the driver started; nothing was sent */
#define IT8888_RECOVER_NO_BRIDGE   2u /* the bridge did not come back */
#define IT8888_RECOVER_NO_CARD     3u /* the IT8888 did not come back */
#define IT8888_RECOVER_NOT_RESET   4u /* a reset had no effect; Step 1: nothing has changed */
typedef struct IT8888_RECOVER
{
  uint32_t Version;       /* IT8888_RECOVER_VERSION */
  uint32_t Flags;         /* in: IT8888_RECOVER_GO */
  uint32_t Result;        /* IT8888_RECOVER_OK ... */
  uint32_t Step;          /* the last step (core recover.h, ISA8888_REC_*) */
  uint32_t Rounds;        /* tries used, up to 3 */
  uint32_t BridgeId;      /* config 00h as last read */
  uint32_t CardId;
  uint32_t TimeMs;
  uint32_t Count;         /* recoveries that worked since the driver started */
  uint32_t Reserved[3];
} IT8888_RECOVER, *PIT8888_RECOVER;

/* IOCTL_IT8888_ALIAS (added 2026-12-18): the 4 KB block of host I/O the
   bridges forward to the IT8888 (the "high alias": card port + alias, and the
   IT8888's DDMA registers at alias + 380h-3FFh after INIT_DEFAULT).  8000h by
   default.  A server's PCIe roots each own a slice of the I/O space (DL380
   Gen10: the slot's root owns A000-BFFF only), so the alias must be a block
   the slot's root owns: `it8888ctl init` picks it from the root's I/O ranges.
   In: Base = new alias (4 KB aligned, 1000h-F000h), or 0 to only read it.
   Out: Base = the alias now.  Touches no hardware; the port allowlist and
   INIT_DEFAULT follow it.  Refused (STATUS_DEVICE_BUSY) while a channel is
   armed.  Run INIT_DEFAULT after a change.  Lasts until the driver restarts.
   Older drivers fail it (ERROR_INVALID_FUNCTION): their alias is 8000h.
   Contract 3, several cards: each card has its own block.  A card starts with
   the first free one (8000h, 9000h, ...), and a block that another card has is
   refused (ERROR_INVALID_ADDRESS, 487). */
#define IOCTL_IT8888_ALIAS \
  IT8888_IOCTL(0x895, METHOD_BUFFERED, FILE_ANY_ACCESS)
typedef struct IT8888_ALIAS
{
  uint32_t Base;
  uint32_t Reserved;
} IT8888_ALIAS, *PIT8888_ALIAS;

/* IOCTL_IT8888_GET_CARD (contract 3, 2026-12-23): which card this device name
   is.  Driver state only, no bus cycle, any handle.  Where a card is plugged in
   is told by its root port: the bus numbers below it move when another card
   comes or goes.
   Port and config access stay inside the card's own block and its own PCI bus:
   PCI_CFGRW / PCI_DUMPCFG on another card's PCI bus, and BRIDGE_IOWIN over
   another card's alias block, are refused (ERROR_INVALID_ADDRESS, 487). */
#define IOCTL_IT8888_GET_CARD \
  IT8888_IOCTL(0x898, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IT8888_CARD_VERSION 1u
#define IT8888_CARD_F_LOCATION  0x00000001u /* Bus/Device/Function are valid */
#define IT8888_CARD_F_BRIDGE    0x00000002u /* the bridge above is known */
#define IT8888_CARD_F_ROOT_PORT 0x00000004u /* the PCIe root port is known */
typedef struct IT8888_CARD
{
  uint32_t Version;       /* IT8888_CARD_VERSION */
  uint32_t Flags;         /* IT8888_CARD_F_* */
  uint32_t Index;         /* 1 = \\.\IT8888VDMA, 2 = \\.\IT8888VDMA2, ... */
  uint32_t Count;         /* cards the driver runs now */
  uint8_t  Bus, Device, Function;                 /* the IT8888 */
  uint8_t  BridgeBus, BridgeDevice, BridgeFunction; /* the PCI bridge above it */
  uint8_t  RootBus, RootDevice, RootFunction;     /* the PCIe root port (the slot) */
  uint8_t  Reserved0;
  uint16_t BridgeVendorId, BridgeDeviceId;        /* 1B21:1080 ASM1083/1085, 1283:8893 IT8893 */
  uint16_t Reserved1;
  uint32_t Alias;            /* as IOCTL_IT8888_ALIAS */
  uint32_t ChannelAllowMask; /* as IOCTL_IT8888_GET_STATE */
  uint32_t Reserved[4];
} IT8888_CARD, *PIT8888_CARD;

/* IOCTL_IT8888_SET_CHANNELS (contract 3, 2026-12-23): change this card's DMA
   channel allow mask (bit n = channel n) without a driver restart.  Driver
   state only, no bus cycle; the owner only.  Bit 4 (the cascade) and bits
   above 7 are refused.  STATUS_DEVICE_BUSY while a channel is armed or
   abandoned.  Allow only channels whose DREQ line a fitted card drives.
   PERSIST also writes "ChannelAllowMask" in the device's registry key, which
   the driver reads when it starts; without it the change lasts until then. */
#define IOCTL_IT8888_SET_CHANNELS \
  IT8888_IOCTL(0x899, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IT8888_CHANNELS_PERSIST 0x00000001u
typedef struct IT8888_CHANNELS
{
  uint32_t Mask;          /* in: the new mask; out: the mask now */
  uint32_t Flags;         /* IT8888_CHANNELS_PERSIST */
  uint32_t OldMask;       /* out */
  uint32_t Reserved;
} IT8888_CHANNELS, *PIT8888_CHANNELS;

/* ISA memory (contract 4, 2026-12-23): cards with memory or a BIOS, such as a
   VGA card or a PicoMEM.  The IT8888 answers a 1 MB PCI block at a 16 MB
   boundary (its window 70h) and leaves A31:24 out on the ISA side, so block +
   D0000h is ISA D0000h.  `it8888ctl mem-open` picks the block and opens the
   bridges and the window, once per boot before any card access; MEM_MAP tells
   the driver where it is.  Lasts until the driver restarts.
   MEM_MAP: HostBase = the block, 0 = only read back; UNMAP forgets it.
     ERROR_INVALID_ADDRESS (487) when no bridge above this IT8888 has the
     block inside its open memory window.  MAP itself makes no card access.
   MEM_READ: in = IT8888_MEM_ACCESS, out = Count bytes.
   MEM_WRITE: in = IT8888_MEM_ACCESS and Count bytes right after it.
     Each Width bytes are one bus access, in order; the IT8888 splits it for
     an 8-bit card.  ERROR_NOT_READY (21) before MEM_MAP. */
#define IOCTL_IT8888_MEM_MAP \
  IT8888_IOCTL(0x89A, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_IT8888_MEM_READ \
  IT8888_IOCTL(0x89B, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_IT8888_MEM_WRITE \
  IT8888_IOCTL(0x89C, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IT8888_MEM_VERSION 1u
#define IT8888_MEM_FIRST   0x000A0000u  /* the ISA addresses the driver lets through */
#define IT8888_MEM_LAST    0x000FFFFFu
#define IT8888_MEM_MAX     4096u        /* bytes in one call: about 5 ms of ISA bus */
#define IT8888_MEM_UNMAP   0x00000001u
/* Contract 8 (2026-12-30), IT8888_FEATURE_MEM_LOW: MEM_MAP with this flag,
   HostBase 0 and First..Last = a part of C0000h-DFFFFh in 16 KB steps maps the
   ISA addresses themselves, for 8-bit cards (SMEMR#/SMEMW# work only for PCI
   addresses below 1 MB).  Reading back, the flag is set, HostBase is 0 and
   First..Last is all that MEM_READ and MEM_WRITE let through.  The caller must
   know that the PC passes that part to its slots (`it8888ctl mem-open low`).
     ERROR_INVALID_ADDRESS when no bridge above this IT8888 has it open, or
     another card has a low part.  ERROR_BUSY when the DMA buffer is below
     1 MB: the bridges would not pass the card's DMA up to it. */
#define IT8888_MEM_LOW     0x00000002u
typedef struct IT8888_MEM_MAP
{
  uint32_t Version;       /* IT8888_MEM_VERSION */
  uint32_t Flags;         /* in: IT8888_MEM_UNMAP or IT8888_MEM_LOW; out: IT8888_MEM_LOW */
  uint32_t HostBase;      /* in/out; out 0 = not mapped */
  uint32_t First, Last;   /* out: IT8888_MEM_FIRST / LAST; in and out with IT8888_MEM_LOW: the part */
  uint32_t Reads, Writes; /* out: bytes since the driver started */
  uint32_t Reserved;
} IT8888_MEM_MAP, *PIT8888_MEM_MAP;
typedef struct IT8888_MEM_ACCESS
{
  uint32_t Address;       /* ISA address, a multiple of Width */
  uint32_t Count;         /* bytes, a multiple of Width, up to IT8888_MEM_MAX */
  uint8_t  Width;         /* 1, 2 or 4 */
  uint8_t  Reserved[3];
} IT8888_MEM_ACCESS, *PIT8888_MEM_ACCESS;

/* IOCTL_IT8888_GET_STATE (added 2026-12-14): cached driver state, NO hardware
   access (no config or port cycle), so any handle may call it at any time,
   including a status-only "observer" (e.g. a tray app) while another program
   owns the card.  Older drivers fail it (ERROR_INVALID_FUNCTION). */
#define IOCTL_IT8888_GET_STATE \
  IT8888_IOCTL(0x891, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IT8888_STATE_VERSION 1u
#define IT8888_STATE_OWNED             0x00000001u /* a handle owns the hardware IOCTLs now */
#define IT8888_STATE_CALLER_IS_OWNER   0x00000002u /* ... and it is the caller */
#define IT8888_STATE_ARMED             0x00000004u /* Ddma.Armed */
#define IT8888_STATE_ABANDONED         0x00000008u /* an owner closed (exit, kill or crash) with a channel armed; cleared by DDMA_FINISH, DDMA_CLEAR or PANIC_RESET */
#define IT8888_STATE_SLOW_LATCHED      0x00000010u /* IT8888_FEATURE_SLOW_LATCH: a slow access latched the stop: every hardware IOCTL fails (ERROR_SEM_TIMEOUT, 121) until SET_SAFETY clears it or the driver restarts */
#define IT8888_STATE_RULE6_PENDING     0x00000020u /* IT8888_FEATURE_RULE6_WATCH: a card write not yet followed by a card read */
#define IT8888_STATE_POWER_LOST        0x00000040u /* IT8888_FEATURE_POWER_WATCH: the PC slept or started with Fast Startup; the card setup is gone */
typedef struct IT8888_STATE
{
  uint32_t Version;            /* IT8888_STATE_VERSION */
  uint32_t Features;           /* as GET_FEATURES */
  uint32_t Flags;              /* IT8888_STATE_* */
  uint32_t OwnerProcessId;     /* 0 when not owned */
  uint32_t ChannelAllowMask;   /* bit n = channel n may be unmasked/started */
  uint8_t  ArmedChannel;       /* valid with ARMED */
  uint8_t  AbandonedChannel;   /* valid with ABANDONED */
  uint16_t Reserved0;
  uint32_t ArmedFlags;         /* IT8888_DDMA_FLAG_* of the live arm */
  uint32_t AbandonedFlags;     /* IT8888_DDMA_FLAG_* of the abandoned arm */
  uint32_t AbandonedProcessId; /* the process that closed with the arm live */
  uint32_t AbandonCount;       /* since the driver started */
  uint32_t RefusedNotOwner;    /* hardware IOCTLs refused because another handle owns them */
  uint32_t RefusedChannel;     /* unmask/START refused by the channel allow mask */
  uint32_t RefusedFreeArmed;   /* DMA_FREE/ALLOC refused while armed */
  uint32_t PowerLostCount;     /* contract 5: times the slot lost power since the driver started */
  uint32_t RefusedPowerLost;   /* contract 5: hardware IOCTLs refused with POWER_LOST */
  uint32_t RecoverCount;       /* contract 5: recoveries that worked */
  uint32_t Reserved[1];
} IT8888_STATE, *PIT8888_STATE;

/* IOCTL_IT8888_GET_SAFETY / IOCTL_IT8888_SET_SAFETY (added 2026-12-14,
   FIX_PLACEMENT_AUDIT.md Part E; source only until built and tested).
   Both touch no hardware.  GET: any handle.  SET: the owner only (it claims
   ownership like a hardware IOCTL), and works while the stop is latched.
   SET takes the struct with Flags = IT8888_SAFETY_SET_* (only those fields
   are applied) and returns the result as GET does.  The settings are global
   and last until changed or the driver restarts.  Older drivers fail both
   (ERROR_INVALID_FUNCTION).
   Errors the two features add to the hardware IOCTLs:
     STATUS_RETRY      -> ERROR_RETRY (1237): rule 6 refused the IOCTL (mode
                          REFUSE); nothing was sent to the bus.
     STATUS_IO_TIMEOUT -> ERROR_SEM_TIMEOUT (121): the slow stop is latched
                          (mode LATCH), or this arm/finish's settle read was
                          slow; nothing more was sent. */
#define IOCTL_IT8888_GET_SAFETY \
  IT8888_IOCTL(0x892, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_IT8888_SET_SAFETY \
  IT8888_IOCTL(0x893, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IT8888_SAFETY_VERSION 1u
#define IT8888_RULE6_OFF    0u
#define IT8888_RULE6_COUNT  1u /* default: count violations, refuse nothing */
#define IT8888_RULE6_REFUSE 2u
#define IT8888_SLOW_RECORD  0u /* default: time and count, refuse nothing */
#define IT8888_SLOW_LATCH   1u
#define IT8888_RULE6_GAP_US_DEFAULT  10000u
#define IT8888_RULE6_GAP_US_MAX     100000u
#define IT8888_SLOW_US_DEFAULT       20000u
#define IT8888_SLOW_US_MIN            1000u
#define IT8888_SLOW_US_MAX          100000u
/* Flags in (SET) */
#define IT8888_SAFETY_SET_RULE6_MODE  0x00000001u
#define IT8888_SAFETY_SET_RULE6_GAP   0x00000002u
#define IT8888_SAFETY_SET_SLOW_MODE   0x00000004u
#define IT8888_SAFETY_SET_SLOW_US     0x00000008u
#define IT8888_SAFETY_CLEAR_LATCH     0x00000010u
#define IT8888_SAFETY_CLEAR_COUNTS    0x00000020u
#define IT8888_SAFETY_SET_CFGLOCK     0x00000040u /* mode in Reserved[0]: IT8888_CFGLOCK_MODE_* */
/* Flags out */
#define IT8888_SAFETY_F_LATCHED       0x00000001u
#define IT8888_SAFETY_F_RULE6_PENDING 0x00000002u
#define IT8888_SAFETY_F_CFG_LOCKED    0x00000004u
/* ASM1083 config lock (added 2026-12-17, docs/isa8888/asm1083.md).  Behind an
   ASMedia ASM1083/1085, a config cycle on the IT8888's bus after card I/O
   freezes the PC.  From the first port access on, the driver sends none:
   IT8888 config reads come from a copy taken just before that access, a write
   that changes nothing succeeds, every other config access on that bus fails
   with ERROR_BAD_COMMAND (22).  Until the driver restarts or bridge-reset.
   GET_SAFETY out: Reserved[0] = IT8888_CFGLOCK_* | (mode << 8),
   Reserved[1] = reads served from the copy, Reserved[2] = accesses refused,
   Reserved[3] = no-change writes skipped.  Drivers before this leave
   Reserved[0] zero (IT8888_CFGLOCK_PRESENT clear).
   SET_SAFETY in: IT8888_SAFETY_SET_CFGLOCK with the mode in Reserved[0].
   ON locks behind any bridge; OFF never locks and opens a closed lock.
   Slow decode (added later on 2026-12-17): the freeze follows a cycle through
   an I/O window (58h-6Ch) set to fast DEVSEL decode.  Behind an ASM1083/1085
   the driver writes every enabled fast window as slow (bits 30:29 = 01), on
   every config write path.  A driver with IT8888_CFGLOCK_SLOW_DECODE does
   that, and its AUTO mode (default) no longer locks; Reserved[0] bits 31:16
   count the windows it changed. */
#define IT8888_CFGLOCK_PRESENT    0x00000001u
#define IT8888_CFGLOCK_ASM108X    0x00000002u /* the bridge above the IT8888 is 1B21:1080 */
#define IT8888_CFGLOCK_LOCKED     0x00000004u
#define IT8888_CFGLOCK_COPY_VALID 0x00000008u
#define IT8888_CFGLOCK_SLOW_DECODE 0x00000010u /* fast I/O windows are written as slow behind an ASM1083/1085 */
#define IT8888_CFGLOCK_MODE_AUTO  0u
#define IT8888_CFGLOCK_MODE_OFF   1u
#define IT8888_CFGLOCK_MODE_ON    2u
/* Access kinds (MaxKind, SlowLastKind) */
#define IT8888_ACC_PORT_READ   1u
#define IT8888_ACC_PORT_WRITE  2u
#define IT8888_ACC_CFG_READ    3u
#define IT8888_ACC_CFG_WRITE   4u
#define IT8888_ACC_MEM_READ    5u /* ISA memory; "where" is the segment (A000h = A0000h) */
#define IT8888_ACC_MEM_WRITE   6u
typedef struct IT8888_SAFETY
{
  uint32_t Version;            /* IT8888_SAFETY_VERSION */
  uint32_t Flags;              /* in: IT8888_SAFETY_SET_*; out: IT8888_SAFETY_F_* */
  uint32_t Rule6Mode;          /* IT8888_RULE6_* */
  uint32_t Rule6GapUs;         /* card read -> guarded IOCTL, at least */
  uint32_t SlowMode;           /* IT8888_SLOW_* */
  uint32_t SlowUs;             /* one access at or over this is slow */
  /* out only (zero them on SET) */
  uint32_t Rule6Checks;        /* guarded IOCTLs checked */
  uint32_t Rule6NoRead;        /* ... with a card write not followed by a card read */
  uint32_t Rule6ShortGap;      /* ... with the read less than Rule6GapUs before */
  uint32_t Rule6Refused;       /* ... refused (mode REFUSE) */
  uint32_t Rule6FinishPending; /* DDMA_FINISH with a write pending (rule 2: allowed) */
  uint16_t Rule6LastPort;      /* the card write of the last violation */
  uint16_t Rule6LastFunction;  /* (IOCTL code >> 2) & 0xFFF of the last violation */
  uint32_t Accesses;           /* timed accesses */
  uint32_t MaxUs;              /* the slowest */
  uint16_t MaxWhere;           /* its port or config offset */
  uint8_t  MaxKind;            /* IT8888_ACC_* */
  uint8_t  Reserved0;
  uint32_t SlowCount;          /* accesses at or over SlowUs */
  uint32_t SlowLastUs;
  uint16_t SlowLastWhere;
  uint8_t  SlowLastKind;
  uint8_t  Reserved1;
  uint32_t GateStops;          /* arm/finish settle reads that were slow (stopped in LATCH, counted in RECORD) */
  uint32_t SlowRefused;        /* hardware IOCTLs refused while latched */
  uint32_t LatchCount;         /* times latched since the driver started */
  uint32_t Reserved[4];
} IT8888_SAFETY, *PIT8888_SAFETY;

/* IOCTL_IT8888_GET_ASPM / IOCTL_IT8888_SET_ASPM (contract 2, 2026-12-23;
   experiment, not run on hardware yet).  Automatic ASPM: the driver turns PCIe
   ASPM off on the root port above the card while the card is in use, and puts
   the value it found back when the card has been quiet for a while.
   GET: driver state only, no bus cycle, any handle.  SET: the owner only.
   SET takes the struct with Flags = IT8888_ASPM_SET_MODE (Mode, BusyMs, IdleMs
   and Options are applied together) and / or IT8888_ASPM_CLEAR_COUNTS, and
   returns the result as GET does.  The setting outlives the handle and lasts
   until it is changed or the driver restarts; the default is LEAVE.
     BusyMs  in use this long before ASPM goes off; 0 = before the first access
     IdleMs  quiet this long before it comes back on.  Windows rounds a timer
             up to its clock tick, usually 15.6 ms.
   A live DMA channel counts as use.  No switch while a channel is live or
   abandoned or the slow stop is latched, nor after a card write until a card
   read and the rule 6 gap have passed (OPT_IGNORE_WRITE drops that last one).
   ERROR_NOT_SUPPORTED (50): no root port, no ASPM on its link (ASM1083/1085),
   or ASPM is off now and was off when the driver started. */
#define IOCTL_IT8888_GET_ASPM \
  IT8888_IOCTL(0x896, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_IT8888_SET_ASPM \
  IT8888_IOCTL(0x897, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IT8888_ASPM_VERSION 1u
#define IT8888_ASPM_MODE_LEAVE 0u /* the driver does not touch ASPM */
#define IT8888_ASPM_MODE_AUTO  1u
/* Flags in (SET) */
#define IT8888_ASPM_SET_MODE     0x00000001u
#define IT8888_ASPM_CLEAR_COUNTS 0x00000002u
/* Flags out */
#define IT8888_ASPM_F_ROOT_PORT  0x00000001u /* Bus/Device/Function/CapOffset are valid */
#define IT8888_ASPM_F_HELD_OFF   0x00000002u /* the driver holds ASPM off now */
#define IT8888_ASPM_F_IN_USE     0x00000004u /* the card is in use (not quiet for IdleMs yet) */
#define IT8888_ASPM_F_FAILED     0x00000008u /* a switch did not take: automatic mode stopped itself */
/* Options */
#define IT8888_ASPM_OPT_IGNORE_WRITE 0x00000001u /* switch also right after a card write */
typedef struct IT8888_ASPM
{
  uint32_t Version;       /* IT8888_ASPM_VERSION */
  uint32_t Flags;
  uint32_t Mode;          /* IT8888_ASPM_MODE_* */
  uint32_t BusyMs;        /* 0-600000 */
  uint32_t IdleMs;        /* 1-600000 */
  uint32_t Options;       /* IT8888_ASPM_OPT_* */
  /* out only (zero them on SET) */
  uint8_t  Bus, Device, Function;  /* the root port */
  uint8_t  CapOffset;     /* its PCIe capability */
  uint8_t  BaseBits;      /* the ASPM bits put back: 1 = L0s, 2 = L1, 3 = both */
  uint8_t  SupportBits;   /* what its link supports, 0 = none */
  uint16_t Reserved0;
  uint32_t Offs, Ons;     /* times turned off, put back */
  uint32_t Fails;         /* switches that did not take */
  uint32_t WaitDma;       /* a due switch held back: DMA live */
  uint32_t WaitWrite;     /* ... card write without a card read after it */
  uint32_t WaitGap;       /* ... less than the rule 6 gap after that read */
  uint32_t WaitStop;      /* ... slow stop, or an abandoned channel */
  uint32_t LastSwitchUs;  /* what the last switch cost, config reads included */
  uint32_t MaxSwitchUs;
  uint32_t Reserved[4];
} IT8888_ASPM, *PIT8888_ASPM;

/* IOCTL contract version (added with contract 1, 2026-12-15).  No bus cycle:
   any handle may call it at any time, even while the slow stop is latched.

   IT8888_CONTRACT_VERSION counts changes to this file that matter to a
   caller: a new IOCTL, a new flag or struct field, a changed meaning.  Bump
   it with every such change, and note it in docs/dev/ioctl_contract.md.
   IT8888_CONTRACT_OLDEST is the oldest contract a caller can have been built
   against and still work with this driver.  Raise it only for a change that
   breaks older callers (an IOCTL removed, a struct changed in place).

   A caller built against contract C works with a driver that reports
   (Contract V, ContractOldest O) when O <= C <= V: IT8888_CONTRACT_OK().
   Drivers from before contract 1 fail this IOCTL (ERROR_INVALID_FUNCTION).

   IT8888_VERSION never grows (callers pass exactly its size); new fields
   take the Reserved words. */
#define IT8888_CONTRACT_VERSION 8u
#define IT8888_CONTRACT_OLDEST  1u
#define IOCTL_IT8888_GET_VERSION \
  IT8888_IOCTL(0x894, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IT8888_VERSION_STRUCT 1u
typedef struct IT8888_VERSION
{
  uint32_t StructVersion;  /* IT8888_VERSION_STRUCT */
  uint32_t Contract;       /* IT8888_CONTRACT_VERSION the driver was built with */
  uint32_t ContractOldest; /* IT8888_CONTRACT_OLDEST the driver was built with */
  uint16_t Driver[4];      /* driver version: major, minor, patch, build (as DriverVer in the INF) */
  uint32_t Features;       /* as IOCTL_IT8888_GET_FEATURES */
  uint32_t Reserved[4];
} IT8888_VERSION, *PIT8888_VERSION;
#define IT8888_CONTRACT_OK(caller, v) \
  ((v)->ContractOldest <= (caller) && (caller) <= (v)->Contract)
typedef struct IT8888_CFG_ACCESS
{
  uint16_t Offset;
  uint8_t Width;
  uint8_t Reserved;
  uint32_t Value;
} IT8888_CFG_ACCESS, *PIT8888_CFG_ACCESS;

typedef struct IT8888_PORT_ACCESS
{
  uint16_t Port;
  uint8_t Width;
  uint8_t Reserved;
  uint32_t Value;
} IT8888_PORT_ACCESS, *PIT8888_PORT_ACCESS;

typedef struct IT8888_DMA_ALLOC_REQUEST
{
  uint32_t Size;
  uint32_t Reserved;
} IT8888_DMA_ALLOC_REQUEST, *PIT8888_DMA_ALLOC_REQUEST;

typedef struct IT8888_DMA_INFO
{
  uint32_t BufferId;
  uint32_t Size;
  uint64_t LogicalAddress;
  uint64_t KernelVaForDebug;
} IT8888_DMA_INFO, *PIT8888_DMA_INFO;

typedef struct IT8888_DMA_MEMOP {
    uint32_t Offset;
    uint32_t Count;
    uint8_t Value;
    uint8_t Reserved[3];
} IT8888_DMA_MEMOP, *PIT8888_DMA_MEMOP;

typedef struct IT8888_DMA_WRITE {
    uint32_t Offset;
    uint32_t Count;
    uint8_t Data[IT8888_DMA_WRITE_MAX];
} IT8888_DMA_WRITE, *PIT8888_DMA_WRITE;
typedef struct IT8888_DMA_DUMP {
    uint32_t Offset;
    uint32_t Count;
    uint8_t Data[IT8888_DMA_DUMP_MAX];
} IT8888_DMA_DUMP, *PIT8888_DMA_DUMP;

typedef struct IT8888_DMA_CHECK {
    uint32_t Offset;
    uint32_t Count;
    uint8_t Expected;
    uint8_t Reserved[3];
    uint32_t MismatchCount;
    uint32_t FirstMismatchOffset;
    uint8_t FirstActual;
    uint8_t Reserved2[3];
} IT8888_DMA_CHECK, *PIT8888_DMA_CHECK;
typedef struct IT8888_8237_PORT_OP
{
  uint16_t Port;
  uint8_t Value;
  uint8_t Reserved;
} IT8888_8237_PORT_OP, *PIT8888_8237_PORT_OP;

typedef struct IT8888_8237_CHANNEL_SNAPSHOT
{
  uint16_t BaseAddr;
  uint16_t CurAddr;
  uint16_t BaseCount;
  uint16_t CurCount;
  uint8_t Page;
  uint8_t Mode;
  uint8_t Masked;
  uint8_t TerminalCount;
  uint32_t LegacyAddress;
  uint32_t ByteCount;
  uint8_t Direction;
  uint8_t Is16Bit;
  uint16_t Reserved;
} IT8888_8237_CHANNEL_SNAPSHOT, *PIT8888_8237_CHANNEL_SNAPSHOT;

typedef struct IT8888_8237_SNAPSHOT
{
  IT8888_8237_CHANNEL_SNAPSHOT Ch[8];
  uint8_t Command0;
  uint8_t Command1;
  uint8_t Status0;
  uint8_t Status1;
  uint8_t Mask0;
  uint8_t Mask1;
  uint8_t FlipFlop0;
  uint8_t FlipFlop1;
} IT8888_8237_SNAPSHOT, *PIT8888_8237_SNAPSHOT;

typedef struct IT8888_8237_PREPARE
{
  uint8_t Channel;
  uint8_t Direction;
  uint8_t Is16Bit;
  uint8_t Masked;
  uint32_t LegacyAddress;
  uint32_t ByteCount;
  uint8_t Mode;
  uint8_t Reserved[3];
} IT8888_8237_PREPARE, *PIT8888_8237_PREPARE;

typedef struct IT8888_DDMA_FINISH_RESULT
{
  uint8_t  WasArmed;          /* 1 if a channel was armed when finish ran */
  uint8_t  Channel;
  uint16_t Base;              /* DDMA slave base that was masked/cleared */
  uint32_t CfgCmdStatus;      /* PCI cmd/status dword read AFTER the clear; 0xFFFFFFFF = device still not responding */
  uint32_t AutoFinishCount;   /* times the IRQ DPC finished a channel on its own */
  uint32_t ReadRetries;       /* config reads that returned FF before one succeeded (0 = first try) */
  uint32_t Cfg54Before;       /* retry/discard overflow status as found (bits 6 / 14) */
} IT8888_DDMA_FINISH_RESULT, *PIT8888_DDMA_FINISH_RESULT;

typedef struct IT8888_DDMA_REQUEST
{
  uint8_t Channel;
  uint8_t Direction;
  uint16_t Reserved0;
  uint32_t BufferOffset;
  uint32_t Count;
  uint32_t Flags;
} IT8888_DDMA_REQUEST, *PIT8888_DDMA_REQUEST;

typedef struct IT8888_DDMA_REG8 {
    uint8_t Channel;
    uint8_t Offset;
    uint8_t Value;
    uint8_t Reserved;
    uint16_t Base;
    uint16_t Port;
} IT8888_DDMA_REG8, *PIT8888_DDMA_REG8;

typedef struct IT8888_DDMA_PROBE {
    uint8_t Channel;
    uint8_t Count;
    uint8_t Reserved[2];
    uint16_t Base;
    uint16_t FirstPort;
    uint8_t Values[16];
} IT8888_DDMA_PROBE, *PIT8888_DDMA_PROBE;
typedef struct IT8888_DDMA_STATUS
{
  uint8_t Armed;
  uint8_t Channel;
  uint8_t Direction;
  uint8_t StatusReg;
  uint8_t ModeReg;
  uint8_t LastCommand;
  uint16_t Base;
  uint32_t Count;
  uint32_t Flags;
  uint64_t LogicalAddress;
  uint32_t CompletionCount;
  uint32_t ErrorCount;
  uint32_t LastPciStatus;
} IT8888_DDMA_STATUS, *PIT8888_DDMA_STATUS;

typedef struct IT8888_IRQ_STATUS
{
  uint32_t IrqCount;
  uint32_t Pending;
  uint32_t LastVector;
  uint32_t LastStatus;
} IT8888_IRQ_STATUS, *PIT8888_IRQ_STATUS;

typedef struct IT8888_WAIT_IRQ_REQUEST
{
  uint32_t TimeoutMs;
  uint32_t Reserved;
} IT8888_WAIT_IRQ_REQUEST, *PIT8888_WAIT_IRQ_REQUEST;

typedef struct IT8888_TRACE_ENTRY
{
  uint64_t Sequence;
  uint32_t Type;
  uint32_t A;
  uint64_t B;
  uint64_t C;
  uint64_t Qpc;
} IT8888_TRACE_ENTRY, *PIT8888_TRACE_ENTRY;

typedef struct IT8888_TRACE_PACKET
{
  uint32_t Count;
  uint32_t Dropped;
  IT8888_TRACE_ENTRY Entries[IT8888_TRACE_MAX_USER];
} IT8888_TRACE_PACKET, *PIT8888_TRACE_PACKET;

typedef struct IT8888_PORT_BATCH_HEADER
{
  uint32_t Version;   /* IT8888_BATCH_VERSION */
  uint32_t Count;     /* ops that follow, <= IT8888_BATCH_MAX_OPS */
  uint32_t Flags;     /* 0 */
  uint32_t Reserved;  /* 0 */
} IT8888_PORT_BATCH_HEADER, *PIT8888_PORT_BATCH_HEADER;

typedef struct IT8888_PORT_BATCH_OP
{
  uint16_t Port;
  uint8_t Width;      /* 1, 2 or 4 */
  uint8_t Flags;      /* IT8888_BATCH_OP_WRITE or 0 (read) */
  uint16_t DelayUs;   /* busy wait after the op, <= IT8888_BATCH_MAX_DELAY_US */
  uint16_t Reserved;  /* 0 */
  uint32_t Value;     /* written value (writes) */
} IT8888_PORT_BATCH_OP, *PIT8888_PORT_BATCH_OP;

#pragma pack(pop)

#define IT8888_TRACE_INFO 0u
#define IT8888_TRACE_CFG_READ 1u
#define IT8888_TRACE_CFG_WRITE 2u
#define IT8888_TRACE_IO_READ 3u
#define IT8888_TRACE_IO_WRITE 4u
#define IT8888_TRACE_DMA 5u
#define IT8888_TRACE_VDMA 6u
#define IT8888_TRACE_DDMA 7u
#define IT8888_TRACE_IRQ 8u
#define IT8888_TRACE_ERROR 9u

/* Backward-compatible aliases used by the driver implementation. */
#define IT8888_TRACE_PORT_READ IT8888_TRACE_IO_READ
#define IT8888_TRACE_PORT_WRITE IT8888_TRACE_IO_WRITE

#endif /* IT8888VDMA_PUBLIC_H */













