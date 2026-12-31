/* SPDX-License-Identifier: MIT */
/*
 * pci_path - the PCI bridges between the root bus and the IT8888, and what
 * each one does with the alias block (8000h-8FFFh by default).
 *
 * The IT8888 has no I/O BARs, so the OS gives the bridges above it no I/O
 * window for it.  A subtractive bridge (the IT8893 in legacy mode) passes the
 * alias block anyway; a positive-decode one (the ASMedia ASM1083/1085 as it
 * comes up) passes only its own window, so the window has to be opened, with
 * I/O and bus master on and ISA Enable off (ISA Enable blocks A[9:8] != 0,
 * which is every card port).  Behind an ASM1083 a fast-DEVSEL IT8888 I/O
 * window (58h-6Ch) freezes the PC on the first config cycle after card I/O,
 * so those are written as slow (isa8888_path_slow_decode).
 *
 * Moved from it8888ctl (bridge-path / bridge-open / alias), it8888vdma
 * (it8888_pci.c: the bridge above, ASM1083 detection, slow decode) and it8dos
 * (dos_svc.c: find_parent, bridge window), which each had their own copy.
 *
 * Config reads go through a callback (dword-aligned offset, 1 = read done),
 * so the same walk runs on HalGetBusDataByOffset, the driver's CFGRW IOCTL,
 * CF8/CFC in DOS, or a table in the tests.  No writes: the plan says what to
 * write, the caller writes it.  No allocation, no globals, no 64-bit math;
 * builds as kernel code and as 16-bit DOS code.
 */
#ifndef ISA8888_PCI_PATH_H
#define ISA8888_PCI_PATH_H

#include "types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 1 = *value holds the dword at off (off & 3 == 0); 0 = the read failed. */
typedef int (*isa8888_cfg_read32_fn)(void *ctx, uint8_t bus, uint8_t dev, uint8_t fn,
                                     uint8_t off, uint32_t *value);

#define ISA8888_PATH_MAX        8     /* bridges between a root bus and the IT8888 */
#define ISA8888_PCIE_NONE       0xFFu /* no PCIe capability visible */
#define ISA8888_PCIE_ROOT_PORT  4u
#define ISA8888_PCIE_UPSTREAM   5u
#define ISA8888_PCIE_DOWNSTREAM 6u
#define ISA8888_PCIE_TO_PCI     7u

#define ISA8888_ASM108X_VENDOR  0x1B21u
#define ISA8888_ASM108X_DEVICE  0x1080u
#define ISA8888_ASM108X_ID      0x10801B21ul /* config dword 00h */

typedef struct isa8888_pci_node {
  uint8_t bus, dev, fn;
  uint16_t vendor, device;
  uint8_t revision, progif;
  uint8_t secondary, subordinate;
  uint8_t pcie;                 /* PCIe port type, ISA8888_PCIE_NONE if none */
} isa8888_pci_node;

/* PCIe port type from the capability list (ISA8888_PCIE_NONE without one). */
uint8_t isa8888_path_pcie_type(isa8888_cfg_read32_fn rd, void *ctx, uint8_t bus, uint8_t dev, uint8_t fn);

/* Reads 00h, 08h, 18h and the PCIe type into *n.  1 = read. */
int isa8888_path_read_node(isa8888_cfg_read32_fn rd, void *ctx, uint8_t bus, uint8_t dev, uint8_t fn,
                           isa8888_pci_node *n);

/* The PCI-PCI bridge whose secondary bus is `bus`: scans buses 0..last_bus
   (the driver passes bus - 1: never the IT8888's own bus).  A bus below a
   bridge that does not lead to `bus` is not read: with a second IT8888 in
   the PC, that can be the other card's PCI bus.  1 = found; *n
   has 00h/08h/18h (no PCIe type: one fewer walk of the capability list). */
int isa8888_path_find_parent(isa8888_cfg_read32_fn rd, void *ctx, uint8_t bus, uint8_t last_bus,
                             isa8888_pci_node *n);

/* The bridges from root_bus down to the one whose secondary bus is itbus, by
   a bus scan: every device on root_bus, then on each bridge's secondary bus
   device 0 first (a PCIe link has only device 0) and the others only if
   device 0 is not the way on.  It never probes itbus itself.  1 = found
   (*count bridges, top first; 0 if itbus is root_bus), 0 = not found or a
   read failed. */
int isa8888_path_walk(isa8888_cfg_read32_fn rd, void *ctx, uint8_t root_bus, uint8_t itbus,
                      isa8888_pci_node *nodes, unsigned max, unsigned *count);

int isa8888_path_is_asm108x(uint16_t vendor, uint16_t device);

/* "ASMedia ASM1083/1085 PCIe-to-PCI bridge", "PCIe root port", ... */
const char *isa8888_path_name(const isa8888_pci_node *n);

/* 1 = the bridge forwards downstream I/O it has no window for: prog-if 01h,
   or an ASM108x with 40h bit 6 (legacy mode).  cfg40 = config byte 40h. */
int isa8888_path_subtractive(const isa8888_pci_node *n, uint8_t cfg40);

/* The bridge's I/O window from config dwords 1Ch and 30h.  Returns 1 if it is
   open (base <= limit). */
int isa8888_path_io_window(uint32_t cfg1c, uint32_t cfg30, uint32_t *base, uint32_t *limit);

/* The bridge's memory window (not the prefetchable one) from config dword
   20h.  Returns 1 if it is open (base <= limit). */
int isa8888_path_mem_window(uint32_t cfg20, uint32_t *base, uint32_t *limit);
/* 1 = the bridge passes memory at base..limit down: window over all of it and
   memory on in its command register (cfg04). */
int isa8888_path_passes_mem(uint32_t cfg04, uint32_t cfg20, uint32_t base, uint32_t limit);
/* The longest part of C0000h-DFFFFh, in 16 KB steps, that is inside the root
   bus's ranges (so the PC passes it on, and it is not RAM or a BIOS copy) and
   that no device uses.  1 = found. */
int isa8888_path_low_mem(const uint32_t *range_base, const uint32_t *range_end, unsigned range_count,
                         const uint32_t *used_base, const uint32_t *used_end, unsigned used_count,
                         uint32_t *first, uint32_t *last);

/* Where the first MB of the ISA bus can go on the PCI side: the lowest 16 MB
   boundary whose first MB is inside one of the root bus's memory ranges and
   touches none of the used ones.  Nothing at or above F8000000h: chipset
   registers there are not always reported.  `prefer` (0 = none) wins if it
   fits.  0 = none. */
#define ISA8888_MEM_HOST_END 0xF8000000ul
uint32_t isa8888_path_free_mem(const uint32_t *range_base, const uint32_t *range_end, unsigned range_count,
                               const uint32_t *used_base, const uint32_t *used_end, unsigned used_count,
                               uint32_t prefer);

/* What a bridge needs so that base..limit reaches the IT8888 (bridge-open,
   it8dos gussetup).  Nothing to do = flags 0. */
#define ISA8888_PLAN_OPEN_WINDOW    1u /* write the I/O window (isa8888_cfg_bridge_iowin) */
#define ISA8888_PLAN_COMMAND        2u /* write `command` to 04h (I/O + bus master on) */
#define ISA8888_PLAN_BRIDGE_CONTROL 4u /* write `bridge_control` to 3Eh (ISA Enable off) */
typedef struct isa8888_bridge_plan {
  unsigned flags;
  int subtractive;              /* passes the block without a window */
  int window_open, covers;      /* its current window, and whether it holds base..limit */
  uint32_t win_base, win_limit;
  uint16_t old_command, command;
  uint16_t old_bridge_control, bridge_control;
} isa8888_bridge_plan;

/* cfg04/cfg1c/cfg30/cfg3c = config dwords 04h, 1Ch, 30h, 3Ch; cfg40 = byte
   40h.  COMMAND is planned on top of the command the window write leaves
   (the window write turns I/O on). */
void isa8888_path_bridge_plan(const isa8888_pci_node *n, uint32_t cfg04, uint32_t cfg1c, uint32_t cfg30,
                              uint32_t cfg3c, uint8_t cfg40, uint32_t base, uint32_t limit,
                              isa8888_bridge_plan *p);

/* The alias block for a root bus with these I/O ranges: 8000h if one holds
   8000-8FFF, else the first 4 KB block at or above 1000h inside a range.
   0 = none fits. */
uint32_t isa8888_path_pick_alias(const uint32_t *range_base, const uint32_t *range_end, unsigned count);

/* Several IT8888 cards: the first 4 KB block that no other card uses.
   used[] = the other cards' alias blocks.  8000h up to F000h, then 1000h up
   to 7000h.  range_count = 0: the root bus's ranges are unknown, any block
   will do.  `prefer` (0 = none) wins if it is free and inside a range.
   0 = none left. */
uint32_t isa8888_path_free_alias(const uint32_t *range_base, const uint32_t *range_end, unsigned range_count,
                                 const uint32_t *used, unsigned used_count, uint32_t prefer);

/* 1 = one of the ranges holds lo..hi. */
int isa8888_path_ranges_hold(const uint32_t *range_base, const uint32_t *range_end, unsigned count,
                             uint32_t lo, uint32_t hi);

/* Behind an ASM108x: the value to write to an IT8888 I/O or memory window
   register (58h-7Fh, bit 31 enable, bits 30:29 DEVSEL 0 subtractive 1 slow 2 medium
   3 fast) with fast decode turned into slow.  Any other register, width or
   value comes back unchanged; *changed (may be NULL) says which. */
uint32_t isa8888_path_slow_decode(unsigned offset, unsigned width, uint32_t value, int *changed);

#ifdef __cplusplus
}
#endif

#endif
