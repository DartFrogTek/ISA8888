#include "driver.h"

static
VOID
FdcSmallDelayMs(
    _In_ ULONG Ms
    )
{
    LARGE_INTEGER delay;
    delay.QuadPart = -((LONGLONG)Ms) * 10000ll;
    KeDelayExecutionThread(KernelMode, FALSE, &delay);
}

NTSTATUS
FdcSpecify(
    _In_ PDEVICE_CONTEXT Ctx,
    _In_ BOOLEAN NonDmaMode
    )
{
    UCHAR cmd[3];
    int n;

    /* Conservative defaults: SRT=6ms-ish, HUT=16ms-ish, HLT=16ms-ish. */
    n = isa8888_fdc_cmd_specify(cmd, 0xDF, 0x02, NonDmaMode ? 1 : 0);
    return FdcWriteCommand(Ctx, cmd, n);
}

NTSTATUS
FdcSenseInterrupt(
    _In_ PDEVICE_CONTEXT Ctx,
    _Out_ PUCHAR St0,
    _Out_ PUCHAR Pcn
    )
{
    NTSTATUS status;
    UCHAR cmd[1];
    int n;

    n = isa8888_fdc_cmd_sense_interrupt(cmd);
    status = FdcWriteCommand(Ctx, cmd, n);
    if (!NT_SUCCESS(status)) return status;
    status = FdcReadFifo(Ctx, St0);
    if (!NT_SUCCESS(status)) return status;
    status = FdcReadFifo(Ctx, Pcn);
    if (!NT_SUCCESS(status)) return status;

    return STATUS_SUCCESS;
}

NTSTATUS
FdcReset(
    _In_ PDEVICE_CONTEXT Ctx
    )
{
    NTSTATUS status;
    ULONG i;

    DftFdcTrace("FDC reset, rate=%lu kbps\n", Ctx->Geometry.DataRateKbps);

    FdcWriteDor(Ctx, 0x00);
    Ctx->CurrentCylinderValid = FALSE;
    FdcSmallDelayMs(20);
    KeClearEvent(&Ctx->IrqEvent);
    FdcWriteCcr(Ctx, Ctx->Geometry.RateSelect);
    FdcWritePort(Ctx, FDC_REG_DSR, Ctx->Geometry.RateSelect);
    FdcWriteDor(Ctx, FDC_DOR_RESET | FDC_DOR_DMA_IRQ | (Ctx->Drive & FDC_DOR_DRIVE_MASK));

    /* Reset normally raises an interrupt. Some bridge setups may not route it yet. */
    (VOID)FdcWaitForIrq(Ctx, 1000);

    for (i = 0; i < 4; i++) {
        UCHAR st0 = 0, pcn = 0;
        status = FdcSenseInterrupt(Ctx, &st0, &pcn);
        if (!NT_SUCCESS(status)) {
            break;
        }
        DftFdcTrace("Sense after reset[%lu]: ST0=%02x PCN=%02x\n", i, st0, pcn);
    }

    status = FdcSpecify(Ctx, Ctx->TransferMode == DFTFDC_TRANSFER_PIO ? TRUE : FALSE);
    return status;
}

NTSTATUS
FdcMotorOn(
    _In_ PDEVICE_CONTEXT Ctx
    )
{
    UCHAR motorBit;
    UCHAR dor;

    motorBit = (UCHAR)(FDC_DOR_MOTOR0 << (Ctx->Drive & 0x03));
    dor = isa8888_fdc_dor(Ctx->Drive, 1, 1);

    /*
     * Pass 1.11 speed fix: do not pay the 500 ms spin-up delay on every
     * sector.  Keep the motor running across a dump and only delay when the
     * motor bit transitions from off to on.
     */
    if ((Ctx->LastDor & motorBit) != 0) {
        FdcWriteDor(Ctx, dor);
        return STATUS_SUCCESS;
    }

    FdcWriteDor(Ctx, dor);
    FdcSmallDelayMs(500);
    return STATUS_SUCCESS;
}

VOID
FdcMotorOff(
    _In_ PDEVICE_CONTEXT Ctx
    )
{
    FdcWriteDor(Ctx, isa8888_fdc_dor(Ctx->Drive, 0, 1));
}

NTSTATUS
FdcRecalibrate(
    _In_ PDEVICE_CONTEXT Ctx,
    _Out_opt_ PDFTFDC_FDC_COMMAND_RESULT Result
    )
{
    NTSTATUS status;
    UCHAR st0 = 0;
    UCHAR pcn = 0;
    UCHAR cmd[2];
    int n;

    if (Result != NULL) {
        RtlZeroMemory(Result, sizeof(*Result));
    }

    KeClearEvent(&Ctx->IrqEvent);
    status = FdcMotorOn(Ctx);
    if (!NT_SUCCESS(status)) goto Done;

    n = isa8888_fdc_cmd_recalibrate(cmd, Ctx->Drive);
    status = FdcWriteCommand(Ctx, cmd, n);
    if (!NT_SUCCESS(status)) goto Done;

    status = FdcWaitForIrq(Ctx, 3000);
    if (!NT_SUCCESS(status)) {
        /*
         * IRQ routing may not be working yet through the bridge. For seek-like
         * commands the FDC still latches completion status, so fall through and
         * poll SENSE INTERRUPT before declaring failure.
         */
        DftFdcTrace("Recalibrate IRQ wait failed %!STATUS!, trying SENSE anyway\n", status);
    }

    status = FdcSenseInterrupt(Ctx, &st0, &pcn);
    if (!NT_SUCCESS(status)) goto Done;

    if (Result != NULL) {
        RtlZeroMemory(Result, sizeof(*Result));
        Result->Length = 2;
        Result->Bytes[0] = st0;
        Result->Bytes[1] = pcn;
    }

    if (!isa8888_fdc_st0_ok(st0) || pcn != 0) {
        status = STATUS_UNSUCCESSFUL;
    } else {
        Ctx->CurrentCylinder = 0;
        Ctx->CurrentCylinderValid = TRUE;
    }

Done:
    return status;
}

NTSTATUS
FdcSeek(
    _In_ PDEVICE_CONTEXT Ctx,
    _In_ ULONG Cylinder,
    _In_ ULONG Head,
    _Out_opt_ PDFTFDC_FDC_COMMAND_RESULT Result
    )
{
    NTSTATUS status;
    UCHAR st0 = 0;
    UCHAR pcn = 0;
    UCHAR cmd[3];
    int n;

    if (Result != NULL) {
        RtlZeroMemory(Result, sizeof(*Result));
    }

    /* Cylinder is physical: double-stepped geometries reach twice as far. */
    if (Ctx->CoreGeometry == NULL ||
        Cylinder >= isa8888_fdc_physical_cylinders(Ctx->CoreGeometry) ||
        Head >= Ctx->CoreGeometry->heads) {
        return STATUS_INVALID_PARAMETER;
    }

    KeClearEvent(&Ctx->IrqEvent);
    status = FdcMotorOn(Ctx);
    if (!NT_SUCCESS(status)) goto Done;

    n = isa8888_fdc_cmd_seek(cmd, Ctx->Drive, Head, Cylinder);
    status = FdcWriteCommand(Ctx, cmd, n);
    if (!NT_SUCCESS(status)) goto Done;

    status = FdcWaitForIrq(Ctx, 3000);
    if (!NT_SUCCESS(status)) {
        DftFdcTrace("Seek IRQ wait failed %!STATUS!, trying SENSE anyway\n", status);
    }

    status = FdcSenseInterrupt(Ctx, &st0, &pcn);
    if (!NT_SUCCESS(status)) goto Done;

    if (Result != NULL) {
        RtlZeroMemory(Result, sizeof(*Result));
        Result->Length = 2;
        Result->Bytes[0] = st0;
        Result->Bytes[1] = pcn;
    }

    if (!isa8888_fdc_st0_ok(st0) || pcn != (UCHAR)Cylinder) {
        status = STATUS_UNSUCCESSFUL;
    } else {
        Ctx->CurrentCylinder = Cylinder;
        Ctx->CurrentCylinderValid = TRUE;
    }

Done:
    return status;
}

NTSTATUS
FdcReadId(
    _In_ PDEVICE_CONTEXT Ctx,
    _In_ ULONG Head,
    _Out_ PDFTFDC_FDC_COMMAND_RESULT Result
    )
{
    NTSTATUS status;
    UCHAR cmd[2];
    int n;

    if (Head >= Ctx->Geometry.Heads) {
        return STATUS_INVALID_PARAMETER;
    }

    RtlZeroMemory(Result, sizeof(*Result));
    KeClearEvent(&Ctx->IrqEvent);

    status = FdcMotorOn(Ctx);
    if (!NT_SUCCESS(status)) goto Done;

    n = isa8888_fdc_cmd_read_id(cmd, Ctx->Drive, Head);
    status = FdcWriteCommand(Ctx, cmd, n);
    if (!NT_SUCCESS(status)) goto Done;

    status = FdcWaitForIrq(Ctx, 3000);
    if (!NT_SUCCESS(status)) {
        DftFdcTrace("ReadId IRQ wait failed %!STATUS!, trying result drain anyway\n", status);
    }

    status = FdcDrainResult(Ctx, Result, 1000);
    if (!NT_SUCCESS(status)) goto Done;

    if (Result->Length < 7) {
        status = STATUS_UNSUCCESSFUL;
    }

Done:
    return status;
}
