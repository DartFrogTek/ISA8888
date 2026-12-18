/* Shadow 8237 for the DOS tool: the portable core, compiled into this file
   (software/core/hw/vdma8237.c) so build_watcom.bat needs no other path.
   Moving to the core also fixed the 16-bit decode here: channels 5 and 7
   address/count writes used to be dropped. */
#include "dos_it8888.h"

#include "../../../core/hw/vdma8237.c"

u8 vdma8237_direction(IT8_CONTEXT *ctx, u8 ch) {
  if (!ctx)
    return IT8888_DIR_VERIFY;
  return isa8888_vdma_direction(&ctx->vdma, ch);
}

u32 vdma8237_legacy_addr(IT8_CONTEXT *ctx, u8 ch) {
  if (!ctx)
    return 0;
  return isa8888_vdma_legacy_addr(&ctx->vdma, ch);
}

u32 vdma8237_byte_count(IT8_CONTEXT *ctx, u8 ch) {
  if (!ctx)
    return 0;
  return isa8888_vdma_byte_count(&ctx->vdma, ch);
}

void vdma8237_reset(IT8_CONTEXT *ctx) {
  if (ctx)
    isa8888_vdma_reset(&ctx->vdma);
}

IT8_STATUS vdma8237_out(IT8_CONTEXT *ctx, u16 port, u8 value) {
  if (!ctx)
    return IT8_BAD_PARAM;
  return isa8888_vdma_out(&ctx->vdma, port, value) == ISA8888_VDMA_BAD_PORT ? IT8_BAD_PARAM : IT8_OK;
}

IT8_STATUS vdma8237_in(IT8_CONTEXT *ctx, u16 port, u8 *value) {
  if (!ctx || !value)
    return IT8_BAD_PARAM;
  *value = isa8888_vdma_in(&ctx->vdma, port);
  return IT8_OK;
}
