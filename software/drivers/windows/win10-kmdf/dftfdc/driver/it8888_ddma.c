#include "driver.h"

/*
 * Experimental IT8888 DDMA channel-2 programming for a classic ISA FDC.
 *
 * The IT8888 DDMA channel registers are exposed as a 16-byte I/O window per
 * channel.  Cfg_44h bits <15:4> assign the Channel 2 DDMA register base
 * address A[15:4], bit <3> enables non-legacy A[31:24] extended addressing,
 * and bit <0> enables the channel.  The 16-byte register block behaves like a
 * normalized 8237 channel programming interface:
 *   +0/+1  transfer base address low/mid
 *   +2/+3  page/high-page
 *   +4/+5  base count
 *   +8     command/status
 *   +B     mode
 *   +D     master clear
 *   +F     single-channel mask, converted internally to the real channel
 *
 * Keep the base inside the already-opened 0x8000-0x8fff upstream PCI I/O
 * window so the diagnostic path avoids low legacy host I/O conflicts.
 */
#define IT8888_CFG_DDMA_CH2_CH3       0x44u
#define IT8888_DDMA_CH2_IOBASE        0x88A0u
#define DMA8237_CHANNEL_2             0x02u

/* Register offsets, mode byte, window config word and the write order come
   from software/core (hw/ddma.c, compiled into this file), shared with
   it8888vdma and the DOS tool.  This driver arms with the pre-mask, master
   clear and command before the address, and
   masks with 04h. */
#include "../../../../../core/hw/ddma.c"

static
VOID
DdmaWrite8(
    _In_ USHORT Offset,
    _In_ UCHAR Value
    )
{
    FdcWriteAbsolutePort((USHORT)(IT8888_DDMA_CH2_IOBASE + Offset), Value);
}

static
UCHAR
DdmaRead8(
    _In_ USHORT Offset
    )
{
    return FdcReadAbsolutePort((USHORT)(IT8888_DDMA_CH2_IOBASE + Offset));
}

static
VOID
DdmaWritePlan(
    _In_ const isa8888_ddma_plan* Plan
    )
{
    UCHAR i;
    for (i = 0; i < Plan->count; ++i) {
        DdmaWrite8(Plan->w[i].offset, Plan->w[i].value);
    }
}

NTSTATUS
It8888ProgramDmaChannel2(
    _In_ PDEVICE_CONTEXT Ctx,
    _In_ BOOLEAN DeviceToMemory,
    _In_ PHYSICAL_ADDRESS BufferPhysical,
    _In_ ULONG Length
    )
{
    NTSTATUS status;
    USHORT cfg;
    ULONG addr;
    UCHAR mode;
    isa8888_ddma_arm arm;
    isa8888_ddma_plan plan;

    if (Length == 0 || Length > ISA8888_DDMA_MAX_COUNT) {
        return STATUS_INVALID_PARAMETER;
    }

    if ((BufferPhysical.QuadPart + Length - 1) > 0xFFFFFFFFull) {
        /* IT8888 DDMA slave register block only exposes A[31:0]. */
        return STATUS_INVALID_PARAMETER;
    }

    addr = (ULONG)BufferPhysical.QuadPart;

    /*
     * Assign and enable the IT8888 channel-2 DDMA register window.  Enable the
     * extended A[31:24] byte whenever the bounce buffer is not below 16MB.
     */
    cfg = isa8888_ddma_window_cfg(IT8888_DDMA_CH2_IOBASE, addr);

    status = It8888WritePciConfig(Ctx, IT8888_CFG_DDMA_CH2_CH3, &cfg, sizeof(cfg));
    if (!NT_SUCCESS(status)) {
        return status;
    }

    /* mask 04h, master clear, command 00h, address, count, mode, then unmask
       after all address/count/mode fields are in place. */
    mode = isa8888_ddma_mode(DMA8237_CHANNEL_2,
                             DeviceToMemory ? ISA8888_DDMA_DIR_ISA_TO_RAM : ISA8888_DDMA_DIR_RAM_TO_ISA,
                             0);
    arm.address = addr;
    arm.count = Length;
    arm.command = ISA8888_DDMA_COMMAND_NORMAL;
    arm.mode = mode;
    arm.flags = ISA8888_DDMA_ARM_PRE_MASK | ISA8888_DDMA_ARM_MASTER_CLEAR |
                ISA8888_DDMA_ARM_COMMAND_FIRST | ISA8888_DDMA_ARM_UNMASK;
    arm.mask_value = ISA8888_DDMA_MASK_SET_LEGACY;
    isa8888_ddma_plan_arm(&plan, &arm);
    DdmaWritePlan(&plan);

    DftFdcTrace("DDMA ch2 program base=%04x pa=%08lx len=%lu mode=%02x cfg=%04x stat=%02x\n",
                IT8888_DDMA_CH2_IOBASE,
                addr,
                Length,
                mode,
                cfg,
                DdmaRead8(ISA8888_DDMA_REG_COMMAND));

    return STATUS_SUCCESS;
}

VOID
It8888ClearDmaChannel2(
    _In_ PDEVICE_CONTEXT Ctx
    )
{
    USHORT cfg;
    isa8888_ddma_plan plan;

    isa8888_ddma_plan_finish(&plan, ISA8888_DDMA_MASK_SET_LEGACY);
    DdmaWritePlan(&plan);

    cfg = 0;
    (VOID)It8888WritePciConfig(Ctx, IT8888_CFG_DDMA_CH2_CH3, &cfg, sizeof(cfg));
}
