#include "driver.h"

/*
 * The result checks for one-sector PIO reads are in software/core/fdc/fdc.c:
 *
 * isa8888_fdc_promote_short_result: some pass-1 PIO runs collect a perfect
 * 512-byte sector, then only see the trailing C/H/R/N (or H/R/N, or R/N) of
 * the READ DATA result.  If the visible tail matches the requested sector, it
 * becomes a clean 7-byte result so the diagnostic tool writes the sector.
 *
 * isa8888_fdc_result_end_of_cylinder_ok: all 512 bytes, then ST0=40/44,
 * ST1=80 (end of cylinder: no terminal count in non-DMA mode), ST2=00 and a
 * matching C/H/R/N.  The payload was captured correctly.
 */

static
BOOLEAN
FdcPromoteShortSuccessfulReadResult(
    _In_ ULONG Cylinder,
    _In_ ULONG Head,
    _In_ ULONG Sector,
    _Inout_ PDFTFDC_FDC_COMMAND_RESULT FdcResult
    )
{
    uint32_t len = FdcResult->Length;

    if (FdcResult->Length > DFTFDC_MAX_FDC_RESULT_BYTES ||
        !isa8888_fdc_promote_short_result(FdcResult->Bytes, &len, Cylinder, Head, Sector)) {
        return FALSE;
    }
    FdcResult->Length = len;
    return TRUE;
}

NTSTATUS
FdcReadSectorPio(
    _In_ PDEVICE_CONTEXT Ctx,
    _In_ ULONG Cylinder,
    _In_ ULONG Head,
    _In_ ULONG Sector,
    _Out_writes_bytes_(DFTFDC_SECTOR_BYTES) PUCHAR Data,
    _Out_ PDFTFDC_FDC_COMMAND_RESULT FdcResult,
    _Out_opt_ PULONG DataBytesRead,
    _Out_opt_ PUCHAR LastMsr,
    _Out_opt_ PBOOLEAN ResultTailPromoted,
    _Out_opt_ PBOOLEAN EndOfCylinderAccepted
    )
{
    NTSTATUS status;
    NTSTATUS firstDataError;
    ULONG i;
    ULONG bytesRead;
    UCHAR msr;
    UCHAR cmd[ISA8888_FDC_MAX_COMMAND];
    int n;

    RtlZeroMemory(Data, DFTFDC_SECTOR_BYTES);
    RtlZeroMemory(FdcResult, sizeof(*FdcResult));
    if (DataBytesRead != NULL) {
        *DataBytesRead = 0;
    }
    if (LastMsr != NULL) {
        *LastMsr = 0;
    }
    if (ResultTailPromoted != NULL) {
        *ResultTailPromoted = FALSE;
    }
    if (EndOfCylinderAccepted != NULL) {
        *EndOfCylinderAccepted = FALSE;
    }

    KeClearEvent(&Ctx->IrqEvent);

    /* PIO sector reads require SPECIFY ND=1. */
    status = FdcSpecify(Ctx, TRUE);
    if (!NT_SUCCESS(status)) return status;

    /*
     * Pass 1.7 fix:
     * Do not use MT read and do not set EOT to the whole track for a one-sector
     * diagnostic read.  The old code sent 0xC6 and EOT=sectors-per-track, so the
     * FDC legitimately continued streaming later sectors while the driver only
     * consumed 512 bytes.  That made the following bytes look like a truncated
     * result phase.  Use single-track MFM READ DATA (0x46) and EOT=current sector.
     */
    n = isa8888_fdc_cmd_read_sector(cmd, Ctx->Drive, Cylinder, Head, Sector, Ctx->Geometry.GapLength);
    status = FdcWriteCommand(Ctx, cmd, n);   /* EOT = this sector: stop after it */
    if (!NT_SUCCESS(status)) return status;

    firstDataError = STATUS_SUCCESS;
    bytesRead = 0;

    for (i = 0; i < DFTFDC_SECTOR_BYTES; i++) {
        status = FdcReadFifo(Ctx, &Data[i]);
        if (!NT_SUCCESS(status)) {
            firstDataError = status;
            break;
        }
        bytesRead++;
    }

    msr = FdcReadMsr(Ctx);
    if (DataBytesRead != NULL) {
        *DataBytesRead = bytesRead;
    }
    if (LastMsr != NULL) {
        *LastMsr = msr;
    }

    /*
     * Pass 1.11 speed fix: in non-DMA PIO mode the 512 data bytes have already
     * been pulled from the FIFO here.  Waiting up to 5 seconds for an IRQ after
     * every sector made full-disk dumps painfully slow when IRQ delivery was
     * absent or inconsistent.  Drain the result phase directly instead.
     */
    status = FdcDrainResult(Ctx, FdcResult, 250);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    if (!NT_SUCCESS(firstDataError)) {
        return firstDataError;
    }

    if (bytesRead != DFTFDC_SECTOR_BYTES) {
        return STATUS_UNSUCCESSFUL;
    }

    if (FdcPromoteShortSuccessfulReadResult(Cylinder, Head, Sector, FdcResult)) {
        if (ResultTailPromoted != NULL) {
            *ResultTailPromoted = TRUE;
        }
    }

    if (FdcResult->Length < 7) {
        return STATUS_UNSUCCESSFUL;
    }

    if (!isa8888_fdc_result_clean(FdcResult->Bytes, FdcResult->Length)) {
        if (isa8888_fdc_result_end_of_cylinder_ok(FdcResult->Bytes, FdcResult->Length, Cylinder, Head, Sector)) {
            if (EndOfCylinderAccepted != NULL) {
                *EndOfCylinderAccepted = TRUE;
            }
            return STATUS_SUCCESS;
        }
        return STATUS_UNSUCCESSFUL;
    }

    return STATUS_SUCCESS;
}

NTSTATUS
FdcReadSector(
    _In_ PDEVICE_CONTEXT Ctx,
    _In_ ULONG Lba,
    _In_ ULONG UseChs,
    _In_ ULONG Cylinder,
    _In_ ULONG Head,
    _In_ ULONG Sector,
    _Out_ PDFTFDC_READ_SECTOR_RESULT Result
    )
{
    NTSTATUS status;
    DFTFDC_FDC_COMMAND_RESULT fdcResult;
    ULONG dataBytesRead;
    UCHAR lastMsr;
    ULONG debugFlags;
    ULONG physicalCylinder;
    BOOLEAN resultTailPromoted;
    BOOLEAN endOfCylinderAccepted;
    BOOLEAN doubleStepSeek;
    BOOLEAN fullDataAccepted;

    RtlZeroMemory(Result, sizeof(*Result));
    RtlZeroMemory(&fdcResult, sizeof(fdcResult));
    dataBytesRead = 0;
    lastMsr = 0;
    debugFlags = 0;
    physicalCylinder = Cylinder;
    resultTailPromoted = FALSE;
    endOfCylinderAccepted = FALSE;
    doubleStepSeek = FALSE;
    fullDataAccepted = FALSE;

    if (Ctx->CoreGeometry == NULL) {
        status = STATUS_INVALID_PARAMETER;
        Result->Status = (ULONG)status;
        return status;
    }

    if (!UseChs) {
        status = FdcLbaToChs(&Ctx->Geometry, Lba, &Cylinder, &Head, &Sector);
        if (!NT_SUCCESS(status)) {
            Result->Status = (ULONG)status;
            return status;
        }
    } else {
        if (!isa8888_fdc_chs_valid(Ctx->CoreGeometry, Cylinder, Head, Sector)) {
            status = STATUS_INVALID_PARAMETER;
            Result->Status = (ULONG)status;
            return status;
        }
        Lba = isa8888_fdc_chs_to_lba(Ctx->CoreGeometry, Cylinder, Head, Sector);
    }

    physicalCylinder = Cylinder;

    Result->GeometryId = Ctx->Geometry.GeometryId;
    Result->Lba = Lba;
    Result->Cylinder = Cylinder;
    Result->Head = Head;
    Result->Sector = Sector;

    /*
     * 360K/DD media written in a 48-TPI drive must be double-stepped when read
     * by a 1.2M/96-TPI FD-55GFR-style drive: logical C1 is physical cylinder 2,
     * logical C2 is physical cylinder 4, etc.  The READ DATA command must still
     * use the logical cylinder from the sector ID field.
     */
    if (Ctx->CoreGeometry->double_step) {
        physicalCylinder = isa8888_fdc_physical_cylinder(Ctx->CoreGeometry, Cylinder);
        doubleStepSeek = TRUE;
    }

    if (!Ctx->CurrentCylinderValid || Ctx->CurrentCylinder != physicalCylinder) {
        status = FdcSeek(Ctx, physicalCylinder, Head, NULL);
        if (!NT_SUCCESS(status)) {
            Result->Status = (ULONG)status;
            return status;
        }
    }

    if (Ctx->TransferMode == DFTFDC_TRANSFER_IT8888_DDMA) {
        debugFlags |= DFTFDC_READDBG_DDMA_PATH;
        status = FdcReadSectorDdma(Ctx, Cylinder, Head, Sector, Result->Data, &fdcResult);
        if (NT_SUCCESS(status)) {
            dataBytesRead = DFTFDC_SECTOR_BYTES;
        }
        lastMsr = FdcReadMsr(Ctx);
    } else {
        status = FdcReadSectorPio(Ctx,
                                  Cylinder,
                                  Head,
                                  Sector,
                                  Result->Data,
                                  &fdcResult,
                                  &dataBytesRead,
                                  &lastMsr,
                                  &resultTailPromoted,
                                  &endOfCylinderAccepted);
    }

    if (doubleStepSeek) {
        debugFlags |= DFTFDC_READDBG_DOUBLE_STEP_SEEK;
    }

    if (fdcResult.Length >= 7 &&
        fdcResult.Bytes[0] == 0 &&
        fdcResult.Bytes[1] == 0 &&
        fdcResult.Bytes[2] == 0 &&
        !isa8888_fdc_result_chrn_matches(fdcResult.Bytes, fdcResult.Length, Cylinder, Head, Sector)) {
        debugFlags |= DFTFDC_READDBG_CHRN_MISMATCH;
    }

    /*
     * Pass-1.10 diagnostic policy: if a full 512-byte sector was captured,
     * preserve it as a successful read even when the 765 result phase is short
     * or reports a terminal-count/EOC warning.  Tiny 7-byte transfers are still
     * failures and will remain .partial result packets.
     */
    if (!NT_SUCCESS(status) && dataBytesRead == DFTFDC_SECTOR_BYTES) {
        status = STATUS_SUCCESS;
        fullDataAccepted = TRUE;
    }

    if (dataBytesRead != DFTFDC_SECTOR_BYTES) {
        debugFlags |= DFTFDC_READDBG_SHORT_DATA;
    }
    if (resultTailPromoted) {
        debugFlags |= DFTFDC_READDBG_TAIL_ACCEPTED;
    }
    if (endOfCylinderAccepted) {
        debugFlags |= DFTFDC_READDBG_EOC_ACCEPTED;
    }
    if (fullDataAccepted) {
        debugFlags |= DFTFDC_READDBG_FULL_DATA_ACCEPTED;
    }
    if (fdcResult.Length < 7) {
        debugFlags |= DFTFDC_READDBG_RESULT_SHORT;
    }
    if (!endOfCylinderAccepted &&
        fdcResult.Length >= 7 &&
        !isa8888_fdc_result_clean(fdcResult.Bytes, fdcResult.Length)) {
        debugFlags |= DFTFDC_READDBG_BAD_FDC_STATUS;
    }
    if (status == STATUS_IO_TIMEOUT) {
        debugFlags |= DFTFDC_READDBG_PIO_TIMEOUT;
    }

    Result->Status = (ULONG)status;
    Result->DataBytesRead = dataBytesRead;
    Result->LastMsr = lastMsr;
    Result->DebugFlags = debugFlags;
    Result->ResultLength = fdcResult.Length;
    RtlCopyMemory(Result->Result, fdcResult.Bytes, min(fdcResult.Length, DFTFDC_MAX_FDC_RESULT_BYTES));

    return status;
}
