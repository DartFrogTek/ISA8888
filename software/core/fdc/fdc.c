/* SPDX-License-Identifier: MIT */
/*
 * Floppy controller logic with no I/O: see include/isa8888/fdc.h.
 *
 * Moved from the dftfdc driver (fdc_media.c, fdc_cmd.c, fdc_rw.c, fdc_dma.c)
 * and it8888ctl's fdc-read, which each had their own copy.  No malloc, no
 * floating point, no 64-bit math: builds as 16-bit DOS code too.
 */
#include "../include/isa8888/fdc.h"

static const isa8888_fdc_geometry isa8888_fdc_geometries[] = {
    /* id, C, H, SPT, bytes, kbps, gap, fmtgap, rate, double step, name, short name */
    { ISA8888_FDC_GEOM_360K,     40, 2,  9, 512, 300, 0x2A, 0x50, 0x01, 1, "5.25_360K",     "360k" },
    { ISA8888_FDC_GEOM_1200K,    80, 2, 15, 512, 500, 0x1B, 0x54, 0x00, 0, "5.25_1200K",    "1200k" },
    { ISA8888_FDC_GEOM_360K_250, 40, 2,  9, 512, 250, 0x2A, 0x50, 0x02, 1, "5.25_360K_250", "360k-250" },
    /* 8 sectors: the format gap is the 360K value; nothing formats yet */
    { ISA8888_FDC_GEOM_320K,     40, 2,  8, 512, 300, 0x2A, 0x50, 0x01, 1, "5.25_320K",     "320k" },
    { ISA8888_FDC_GEOM_320K_250, 40, 2,  8, 512, 250, 0x2A, 0x50, 0x02, 1, "5.25_320K_250", "320k-250" }
};
#define ISA8888_FDC_NGEOM (sizeof(isa8888_fdc_geometries) / sizeof(isa8888_fdc_geometries[0]))

static int isa8888_fdc_streq(const char *a, const char *b)
{
    while (*a && *a == *b) { ++a; ++b; }
    return *a == *b;
}

const isa8888_fdc_geometry *isa8888_fdc_geometry_by_id(uint32_t id)
{
    unsigned i;
    for (i = 0; i < ISA8888_FDC_NGEOM; ++i)
        if (isa8888_fdc_geometries[i].id == id) return &isa8888_fdc_geometries[i];
    return 0;
}

const isa8888_fdc_geometry *isa8888_fdc_geometry_by_name(const char *name)
{
    unsigned i;
    if (!name) return 0;
    for (i = 0; i < ISA8888_FDC_NGEOM; ++i)
        if (isa8888_fdc_streq(name, isa8888_fdc_geometries[i].short_name) ||
            isa8888_fdc_streq(name, isa8888_fdc_geometries[i].name)) return &isa8888_fdc_geometries[i];
    return 0;
}

uint32_t isa8888_fdc_total_sectors(const isa8888_fdc_geometry *g)
{
    return (uint32_t)g->cylinders * g->heads * g->sectors_per_track;
}

const isa8888_fdc_geometry *isa8888_fdc_geometry_match(uint32_t sectors_per_track, uint32_t heads, uint32_t total_sectors)
{
    unsigned i;
    for (i = 0; i < ISA8888_FDC_NGEOM; ++i) {
        const isa8888_fdc_geometry *g = &isa8888_fdc_geometries[i];
        if (g->sectors_per_track == sectors_per_track && g->heads == heads && isa8888_fdc_total_sectors(g) == total_sectors)
            return g;
    }
    return 0;
}

int isa8888_fdc_lba_to_chs(const isa8888_fdc_geometry *g, uint32_t lba,
                           uint32_t *cylinder, uint32_t *head, uint32_t *sector)
{
    uint32_t spc, rem;
    if (!g || !cylinder || !head || !sector) return -1;
    if (lba >= isa8888_fdc_total_sectors(g)) return -1;
    spc = (uint32_t)g->heads * g->sectors_per_track;
    *cylinder = lba / spc;
    rem = lba % spc;
    *head = rem / g->sectors_per_track;
    *sector = rem % g->sectors_per_track + 1u;
    return 0;
}

int isa8888_fdc_chs_valid(const isa8888_fdc_geometry *g, uint32_t cylinder, uint32_t head, uint32_t sector)
{
    return g && cylinder < g->cylinders && head < g->heads && sector >= 1u && sector <= g->sectors_per_track;
}

uint32_t isa8888_fdc_chs_to_lba(const isa8888_fdc_geometry *g, uint32_t cylinder, uint32_t head, uint32_t sector)
{
    return (cylinder * g->heads + head) * g->sectors_per_track + (sector - 1u);
}

uint32_t isa8888_fdc_physical_cylinder(const isa8888_fdc_geometry *g, uint32_t cylinder)
{
    return g->double_step ? cylinder * 2u : cylinder;
}

uint32_t isa8888_fdc_physical_cylinders(const isa8888_fdc_geometry *g)
{
    return g->double_step ? (uint32_t)g->cylinders * 2u : g->cylinders;
}

uint8_t isa8888_fdc_head_drive(uint32_t head, uint32_t drive)
{
    return (uint8_t)(((head & 1u) << 2) | (drive & 0x03u));
}

int isa8888_fdc_cmd_specify(uint8_t out[3], uint8_t srt_hut, uint8_t hlt, int non_dma)
{
    out[0] = ISA8888_FDC_CMD_SPECIFY;
    out[1] = srt_hut;
    out[2] = (uint8_t)(((unsigned)hlt << 1) | (non_dma ? 1u : 0u));
    return 3;
}

int isa8888_fdc_cmd_sense_interrupt(uint8_t out[1])
{
    out[0] = ISA8888_FDC_CMD_SENSE_INTERRUPT;
    return 1;
}

int isa8888_fdc_cmd_recalibrate(uint8_t out[2], uint32_t drive)
{
    out[0] = ISA8888_FDC_CMD_RECALIBRATE;
    out[1] = (uint8_t)(drive & 0x03u);
    return 2;
}

int isa8888_fdc_cmd_seek(uint8_t out[3], uint32_t drive, uint32_t head, uint32_t physical_cylinder)
{
    out[0] = ISA8888_FDC_CMD_SEEK;
    out[1] = isa8888_fdc_head_drive(head, drive);
    out[2] = (uint8_t)physical_cylinder;
    return 3;
}

int isa8888_fdc_cmd_read_id(uint8_t out[2], uint32_t drive, uint32_t head)
{
    out[0] = ISA8888_FDC_CMD_READ_ID;
    out[1] = isa8888_fdc_head_drive(head, drive);
    return 2;
}

int isa8888_fdc_cmd_read_data(uint8_t out[9], uint32_t drive, uint32_t cylinder, uint32_t head,
                              uint32_t first_sector, uint32_t eot, uint8_t gap)
{
    out[0] = ISA8888_FDC_CMD_READ_DATA;
    out[1] = isa8888_fdc_head_drive(head, drive);
    out[2] = (uint8_t)cylinder;
    out[3] = (uint8_t)head;
    out[4] = (uint8_t)first_sector;
    out[5] = ISA8888_FDC_SIZE_CODE_512;
    out[6] = (uint8_t)eot;      /* the last sector to read */
    out[7] = gap;
    out[8] = 0xFF;              /* DTL: unused with N != 0 */
    return 9;
}

int isa8888_fdc_cmd_read_sector(uint8_t out[9], uint32_t drive, uint32_t cylinder, uint32_t head,
                                uint32_t sector, uint8_t gap)
{
    return isa8888_fdc_cmd_read_data(out, drive, cylinder, head, sector, sector, gap);
}

int isa8888_fdc_cmd_write_data(uint8_t out[9], uint32_t drive, uint32_t cylinder, uint32_t head,
                               uint32_t first_sector, uint32_t eot, uint8_t gap)
{
    isa8888_fdc_cmd_read_data(out, drive, cylinder, head, first_sector, eot, gap);
    out[0] = ISA8888_FDC_CMD_WRITE_DATA_1T;
    return 9;
}

int isa8888_fdc_cmd_format_track(uint8_t out[6], uint32_t drive, uint32_t head, uint32_t sectors,
                                 uint8_t gap, uint8_t fill)
{
    out[0] = ISA8888_FDC_CMD_FORMAT_TRACK;
    out[1] = isa8888_fdc_head_drive(head, drive);
    out[2] = ISA8888_FDC_SIZE_CODE_512;
    out[3] = (uint8_t)sectors;
    out[4] = gap;
    out[5] = fill;
    return 6;
}

uint32_t isa8888_fdc_format_ids(uint8_t *out, uint32_t cylinder, uint32_t head, uint32_t sectors)
{
    uint32_t s;
    for (s = 0; s < sectors; ++s) {
        out[s * 4u] = (uint8_t)cylinder;
        out[s * 4u + 1u] = (uint8_t)head;
        out[s * 4u + 2u] = (uint8_t)(s + 1u);
        out[s * 4u + 3u] = ISA8888_FDC_SIZE_CODE_512;
    }
    return sectors * 4u;
}

int isa8888_fdc_cmd_sense_drive(uint8_t out[2], uint32_t drive, uint32_t head)
{
    out[0] = ISA8888_FDC_CMD_SENSE_DRIVE;
    out[1] = isa8888_fdc_head_drive(head, drive);
    return 2;
}

uint8_t isa8888_fdc_dor(uint32_t drive, int motor_on, int dma_irq_gate)
{
    uint8_t v = (uint8_t)(ISA8888_FDC_DOR_RESET | (drive & ISA8888_FDC_DOR_DRIVE_MASK));
    if (dma_irq_gate) v |= ISA8888_FDC_DOR_DMA_IRQ;
    if (motor_on) v |= (uint8_t)(ISA8888_FDC_DOR_MOTOR0 << (drive & 0x03u));
    return v;
}

int isa8888_fdc_st0_ok(uint8_t st0)
{
    return (st0 & ISA8888_FDC_ST0_IC_MASK) == 0;
}

int isa8888_fdc_seek_done(uint8_t st0)
{
    return (st0 & 0xF8u) == ISA8888_FDC_ST0_SEEK_END;
}

int isa8888_fdc_result_clean(const uint8_t *res, uint32_t len)
{
    return len >= 7u && isa8888_fdc_st0_ok(res[0]) && res[1] == 0 && res[2] == 0;
}

int isa8888_fdc_result_chrn_matches(const uint8_t *res, uint32_t len,
                                    uint32_t cylinder, uint32_t head, uint32_t sector)
{
    return len >= 7u && res[3] == (uint8_t)cylinder && res[4] == (uint8_t)head &&
           res[5] == (uint8_t)sector && res[6] == ISA8888_FDC_SIZE_CODE_512;
}

int isa8888_fdc_promote_short_result(uint8_t *res, uint32_t *len,
                                     uint32_t cylinder, uint32_t head, uint32_t sector)
{
    uint8_t c, h, r, n;
    uint32_t off;
    if (*len >= 7u) return 0;
    if (*len >= 4u) {
        off = *len - 4u;
        c = res[off]; h = res[off + 1u]; r = res[off + 2u]; n = res[off + 3u];
        if (c != (uint8_t)cylinder || h != (uint8_t)head) return 0;
    } else if (*len == 3u) {
        c = (uint8_t)cylinder; h = res[0]; r = res[1]; n = res[2];
        if (h != (uint8_t)head) return 0;
    } else if (*len == 2u) {
        c = (uint8_t)cylinder; h = (uint8_t)head; r = res[0]; n = res[1];
    } else {
        return 0;
    }
    if (r != (uint8_t)sector || n != ISA8888_FDC_SIZE_CODE_512) return 0;
    *len = 7u;
    res[0] = 0; res[1] = 0; res[2] = 0;
    res[3] = c; res[4] = h; res[5] = r; res[6] = n;
    return 1;
}

int isa8888_fdc_result_end_of_cylinder_ok(const uint8_t *res, uint32_t len,
                                          uint32_t cylinder, uint32_t head, uint32_t sector)
{
    if (len < 7u) return 0;
    /* ST0 is 40h on head 0 and 44h with the head bit set. */
    if ((res[0] & ~(uint32_t)ISA8888_FDC_ST0_HEAD) != 0x40u || res[1] != ISA8888_FDC_ST1_END_OF_CYLINDER || res[2] != 0)
        return 0;
    return isa8888_fdc_result_chrn_matches(res, len, cylinder, head, sector);
}
