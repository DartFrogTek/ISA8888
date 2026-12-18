#include "driver.h"

NTSTATUS
FdcReadSectorDdma(
    _In_ PDEVICE_CONTEXT Ctx,
    _In_ ULONG Cylinder,
    _In_ ULONG Head,
    _In_ ULONG Sector,
    _Out_writes_bytes_(DFTFDC_SECTOR_BYTES) PUCHAR Data,
    _Out_ PDFTFDC_FDC_COMMAND_RESULT FdcResult
    )
{
    NTSTATUS status;
    UCHAR cmd[ISA8888_FDC_MAX_COMMAND];
    int n;

    if (!Ctx->DmaBufferValid || Ctx->DmaBufferSize < DFTFDC_SECTOR_BYTES) {
        return STATUS_INSUFFICIENT_RESOURCES;
    }

    RtlZeroMemory(Data, DFTFDC_SECTOR_BYTES);
    RtlZeroMemory(Ctx->DmaBuffer, DFTFDC_SECTOR_BYTES);
    RtlZeroMemory(FdcResult, sizeof(*FdcResult));
    KeClearEvent(&Ctx->IrqEvent);

    /*
     * Pass 1.15 DDMA safety: every sector is programmed as a fully fresh ISA
     * DMA channel-2 transfer.  Do not trust state left by a prior command,
     * especially after an FDC error result.  Clear IT8888 DDMA, drain any stale
     * result bytes, then send SPECIFY with ND=0 for real DMA operation.
     */
    It8888ClearDmaChannel2(Ctx);
    FdcFlushResultPhase(Ctx, 25);

    status = FdcSpecify(Ctx, FALSE);
    if (!NT_SUCCESS(status)) return status;

    status = It8888ProgramDmaChannel2(Ctx, TRUE, Ctx->DmaPhysical, DFTFDC_SECTOR_BYTES);
    if (!NT_SUCCESS(status)) {
        return status;
    }

    n = isa8888_fdc_cmd_read_sector(cmd, Ctx->Drive, Cylinder, Head, Sector, Ctx->Geometry.GapLength);
    status = FdcWriteCommand(Ctx, cmd, n);   /* EOT = this sector: one sector only */
    if (!NT_SUCCESS(status)) goto Done;

    /*
     * Do not depend on IRQ routing for bring-up.  The result phase should appear
     * when the FDC completes the READ DATA command.  The IT8888 DDMA engine moves
     * the data bytes; this drains only the 765-compatible 7-byte result packet.
     */
    status = FdcDrainResult(Ctx, FdcResult, 3000);
    if (!NT_SUCCESS(status)) goto Done;

    if (FdcResult->Length < 7) {
        status = STATUS_UNSUCCESSFUL;
        goto Done;
    }

    if (!isa8888_fdc_result_clean(FdcResult->Bytes, FdcResult->Length)) {
        status = STATUS_UNSUCCESSFUL;
        goto Done;
    }

    /*
     * A few pass-1.14 DDMA successes returned payloads that were repeatable and
     * correct-looking while the final CHRN bytes looked advanced/stale.  For now
     * do not fail a clean-status DDMA transfer solely on CHRN mismatch; the
     * higher layer marks it with DFTFDC_READDBG_CHRN_MISMATCH so the tool can log
     * it.  Once TC/result handling is fully characterized, this can be tightened.
     */
    if (!isa8888_fdc_result_chrn_matches(FdcResult->Bytes, FdcResult->Length, Cylinder, Head, Sector)) {
        DftFdcTrace("DDMA CHRN mismatch requested=%lu/%lu/%lu result=%02x/%02x/%02x/%02x\n",
                    Cylinder,
                    Head,
                    Sector,
                    FdcResult->Bytes[3],
                    FdcResult->Bytes[4],
                    FdcResult->Bytes[5],
                    FdcResult->Bytes[6]);
    }

    RtlCopyMemory(Data, Ctx->DmaBuffer, DFTFDC_SECTOR_BYTES);

Done:
    It8888ClearDmaChannel2(Ctx);
    if (!NT_SUCCESS(status)) {
        FdcFlushResultPhase(Ctx, 25);
    }
    return status;
}
