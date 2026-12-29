#include "dos_it8888.h"

/* Config values (command bits, default init, DDMA bases, bridge I/O window):
   the portable core (software/core/hw/it8888_cfg.c), compiled into this file
   so build_watcom.bat needs no other path. */
#include "../../../core/hw/it8888_cfg.c"
#include <stdio.h>
#include <string.h>

static u32 cfg_addr(u8 bus, u8 dev, u8 fn, u8 off) {
  return 0x80000000ul | ((u32)bus << 16) | ((u32)dev << 11) | ((u32)fn << 8) |
         ((u32)off & 0xFCu);
}

u32 it8_pci_read(u8 bus, u8 dev, u8 fn, u8 off, u8 width) {
  u32 d;
  u8 shift = (u8)((off & 3u) * 8u);
  it8_out32(0xCF8, cfg_addr(bus, dev, fn, off));
  d = it8_in32(0xCFC);
  if (width == 1)
    return (d >> shift) & 0xFFu;
  if (width == 2)
    return (d >> shift) & 0xFFFFu;
  return d;
}

/* Byte and word writes go to their own lanes of CFCh (mechanism #1 byte
   enables), as the Windows driver's SetBusData does.  The old read-modify-
   write of the whole dword wrote the status half of 04h back too, which
   clears its write-1-to-clear error bits. */
void it8_pci_write(u8 bus, u8 dev, u8 fn, u8 off, u8 width, u32 val) {
  it8_out32(0xCF8, cfg_addr(bus, dev, fn, off));
  if (width == 1)
    it8_out8((u16)(0xCFCu + (off & 3u)), (u8)val);
  else if (width == 2)
    it8_out16((u16)(0xCFCu + (off & 2u)), (u16)val);
  else
    it8_out32(0xCFC, val);
}

unsigned it8_card = 1;

int it8_pci_find(u16 vendor, u16 device, IT8_PCI_DEV *out) { return it8_pci_find_n(vendor, device, 1, out); }

int it8_pci_find_n(u16 vendor, u16 device, unsigned n, IT8_PCI_DEV *out) {
  u16 v, d;
  unsigned int bus, dev, fn;
  for (bus = 0; bus < 256u; ++bus) {
    for (dev = 0; dev < 32u; ++dev) {
      for (fn = 0; fn < 8u; ++fn) {
        v = (u16)it8_pci_read((u8)bus, (u8)dev, (u8)fn, 0x00, 2);
        if (v == 0xFFFFu || v == 0x0000u) {
          if (fn == 0)
            break;
          continue;
        }
        d = (u16)it8_pci_read((u8)bus, (u8)dev, (u8)fn, 0x02, 2);
        if (v == vendor && d == device && --n == 0) {
          if (out) {
            out->bus = (u8)bus;
            out->dev = (u8)dev;
            out->fn = (u8)fn;
            out->vendor = v;
            out->device = d;
            out->revision = (u8)it8_pci_read(bus, dev, fn, 0x08, 1);
          }
          return 1;
        }
        if (fn == 0) {
          u8 hdr = (u8)it8_pci_read((u8)bus, (u8)dev, (u8)fn, 0x0E, 1);
          if ((hdr & 0x80u) == 0)
            break;
        }
      }
    }
  }
  return 0;
}

IT8_STATUS it8_enable_command_bits(IT8_CONTEXT *ctx) {
  u16 cmd, newcmd;
  if (!ctx)
    return IT8_BAD_PARAM;
  cmd = (u16)it8_pci_read(ctx->pci.bus, ctx->pci.dev, ctx->pci.fn,
                          ISA8888_PCI_CFG_COMMAND, 2);
  /* All ones: the device did not answer.  Never write that back (the
     Windows driver's rule; this tool used to write FFFFh). */
  if (!isa8888_cfg_command_enable(cmd, &newcmd))
    return IT8_HW;
  it8_pci_write(ctx->pci.bus, ctx->pci.dev, ctx->pci.fn,
                ISA8888_PCI_CFG_COMMAND, 2, newcmd);
  return IT8_OK;
}

void it8_refresh_ddma_bases(IT8_CONTEXT *ctx) {
  u8 ch;
  u32 v;
  if (!ctx)
    return;
  for (ch = 0; ch < 8; ch += 2) {
    v = it8_pci_read(ctx->pci.bus, ctx->pci.dev, ctx->pci.fn,
                     isa8888_cfg_ddma_reg(ch), 4);
    ctx->DdmaBase[ch] = isa8888_cfg_ddma_base(v, ch);
    ctx->DdmaBase[ch + 1] = isa8888_cfg_ddma_base(v, (u8)(ch + 1));
  }
}

u16 it8_alias = 0x8000u;

IT8_STATUS it8_apply_default_init(IT8_CONTEXT *ctx) {
  isa8888_cfg_write w[ISA8888_CFG_DEFAULT_COUNT];
  int i, n;
  IT8_STATUS e;
  if (!ctx)
    return IT8_BAD_PARAM;
  e = it8_enable_command_bits(ctx);
  if (e != IT8_OK)
    return e;

  /* The same values as the Windows driver (core: isa8888_cfg_default_init),
     DDMA windows in the alias block. */
  n = isa8888_cfg_default_init_at(w, it8_alias);
  for (i = 0; i < n; ++i)
    it8_pci_write(ctx->pci.bus, ctx->pci.dev, ctx->pci.fn, w[i].offset,
                  w[i].width, w[i].value);
  it8_refresh_ddma_bases(ctx);
  return IT8_OK;
}

IT8_STATUS it8_bridge_set_iowin(u8 bus, u8 dev, u8 fn, u32 base, u32 limit) {
  isa8888_iowin plan;
  u16 oldcmd;
  u8 i;
  if (!isa8888_cfg_iowin_valid(base, limit))
    return IT8_BAD_PARAM;

  oldcmd = (u16)it8_pci_read(bus, dev, fn, ISA8888_PCI_CFG_COMMAND, 2);
  /* I/O forwarding off, upper halves, base/limit, I/O forwarding on. */
  (void)isa8888_cfg_bridge_iowin(&plan, base, limit, oldcmd,
                                 ISA8888_IOWIN_ORDER_SAFE);
  for (i = 0; i < plan.count; ++i)
    it8_pci_write(bus, dev, fn, plan.w[i].offset, plan.w[i].width,
                  plan.w[i].value);
  return IT8_OK;
}

void it8_dump_cfg(const IT8_PCI_DEV *d) {
  int i;
  if (!d)
    return;
  printf("PCI %02X:%02X.%u vendor=%04X device=%04X rev=%02X\n", d->bus, d->dev,
         d->fn, d->vendor, d->device, d->revision);
  for (i = 0; i < 256; i += 16) {
    int j;
    printf("%02X: ", i);
    for (j = 0; j < 16; j += 4) {
      printf("%08lX ", it8_pci_read(d->bus, d->dev, d->fn, (u8)(i + j), 4));
    }
    printf("\n");
  }
}

void it8_zero_context(IT8_CONTEXT *ctx) {
  if (ctx)
    memset(ctx, 0, sizeof(*ctx));
}
