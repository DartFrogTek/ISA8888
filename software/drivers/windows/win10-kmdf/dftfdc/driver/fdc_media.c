#include "driver.h"

/*
 * The geometry table, LBA <-> C/H/S and the other controller logic with no
 * I/O are in software/core/fdc/fdc.c, shared with it8888ctl.  It is compiled
 * here, as part of this file, so the build scripts need no new source file.
 */
#include "../../../../../core/fdc/fdc.c"

static
VOID
FdcGeometryToInfo(
    _In_ const isa8888_fdc_geometry* G,
    _Out_ PDFTFDC_MEDIA_GEOMETRY_INFO Geometry
    )
{
    RtlZeroMemory(Geometry, sizeof(*Geometry));
    Geometry->GeometryId = G->id;
    Geometry->Cylinders = G->cylinders;
    Geometry->Heads = G->heads;
    Geometry->SectorsPerTrack = G->sectors_per_track;
    Geometry->BytesPerSector = G->bytes_per_sector;
    Geometry->TotalSectors = isa8888_fdc_total_sectors(G);
    Geometry->DataRateKbps = G->data_rate_kbps;
    Geometry->GapLength = G->gap;
    Geometry->FormatGapLength = G->format_gap;
    Geometry->RateSelect = G->rate_select;
    Geometry->Reserved = G->double_step;   /* 1: double-step 48-TPI tracks on a 96-TPI drive */
    {
        ULONG i;
        for (i = 0; i + 1 < sizeof(Geometry->Name) && G->name[i] != '\0'; i++) {
            Geometry->Name[i] = G->name[i];
        }
    }
}

NTSTATUS
FdcGetGeometryById(
    _In_ ULONG GeometryId,
    _Out_ PDFTFDC_MEDIA_GEOMETRY_INFO Geometry
    )
{
    const isa8888_fdc_geometry* g = isa8888_fdc_geometry_by_id(GeometryId);

    if (g == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    FdcGeometryToInfo(g, Geometry);
    return STATUS_SUCCESS;
}

NTSTATUS
FdcSetGeometry(
    _In_ PDEVICE_CONTEXT Ctx,
    _In_ ULONG GeometryId
    )
{
    const isa8888_fdc_geometry* g = isa8888_fdc_geometry_by_id(GeometryId);

    if (g == NULL) {
        return STATUS_INVALID_PARAMETER;
    }

    FdcGeometryToInfo(g, &Ctx->Geometry);
    Ctx->CoreGeometry = g;
    DftFdcTrace("Geometry set to %s: C=%lu H=%lu SPT=%lu rate=%lu kbps\n",
                Ctx->Geometry.Name,
                Ctx->Geometry.Cylinders,
                Ctx->Geometry.Heads,
                Ctx->Geometry.SectorsPerTrack,
                Ctx->Geometry.DataRateKbps);

    return STATUS_SUCCESS;
}

NTSTATUS
FdcLbaToChs(
    _In_ const DFTFDC_MEDIA_GEOMETRY_INFO* Geometry,
    _In_ ULONG Lba,
    _Out_ PULONG Cylinder,
    _Out_ PULONG Head,
    _Out_ PULONG Sector
    )
{
    uint32_t c, h, s;
    const isa8888_fdc_geometry* g;

    if (Geometry == NULL || Cylinder == NULL || Head == NULL || Sector == NULL) {
        return STATUS_INVALID_PARAMETER;
    }
    g = isa8888_fdc_geometry_by_id(Geometry->GeometryId);
    if (g == NULL || isa8888_fdc_lba_to_chs(g, Lba, &c, &h, &s) != 0) {
        return STATUS_INVALID_PARAMETER;
    }
    *Cylinder = c;
    *Head = h;
    *Sector = s;
    return STATUS_SUCCESS;
}
