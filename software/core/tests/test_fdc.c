/* SPDX-License-Identifier: MIT */
/* Host tests for core/fdc: geometry, C/H/S, command bytes, result checks. */
#include <stdio.h>
#include <string.h>
#include "../include/isa8888/fdc.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("  FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static int bytes_eq(const uint8_t *a, const uint8_t *b, int n) { return memcmp(a, b, (size_t)n) == 0; }

static void test_geometry(void)
{
    const isa8888_fdc_geometry *g360 = isa8888_fdc_geometry_by_id(ISA8888_FDC_GEOM_360K);
    const isa8888_fdc_geometry *g12 = isa8888_fdc_geometry_by_id(ISA8888_FDC_GEOM_1200K);
    const isa8888_fdc_geometry *g250 = isa8888_fdc_geometry_by_name("360k-250");
    printf("geometry\n");
    CHECK(g360 && g12 && g250);
    if (!g360 || !g12 || !g250) return;
    CHECK(isa8888_fdc_geometry_by_id(0) == 0 && isa8888_fdc_geometry_by_id(99) == 0);
    CHECK(isa8888_fdc_geometry_by_name("360k") == g360 && isa8888_fdc_geometry_by_name("5.25_1200K") == g12);
    CHECK(isa8888_fdc_geometry_by_name("1200") == 0 && isa8888_fdc_geometry_by_name(0) == 0);
    CHECK(isa8888_fdc_total_sectors(g360) == 720 && isa8888_fdc_total_sectors(g12) == 2400);
    CHECK(g360->rate_select == 0x01 && g250->rate_select == 0x02 && g12->rate_select == 0x00);
    CHECK(g360->gap == 0x2A && g12->gap == 0x1B);
    CHECK(isa8888_fdc_physical_cylinders(g360) == 80 && isa8888_fdc_physical_cylinders(g12) == 80);
    CHECK(isa8888_fdc_physical_cylinder(g360, 39) == 78 && isa8888_fdc_physical_cylinder(g12, 39) == 39);
    CHECK(isa8888_fdc_geometry_match(9, 2, 720) == g360 && isa8888_fdc_geometry_match(15, 2, 2400) == g12);
    CHECK(isa8888_fdc_geometry_match(8, 2, 640) == isa8888_fdc_geometry_by_name("320k"));
    CHECK(isa8888_fdc_geometry_match(9, 1, 360) == 0 && isa8888_fdc_geometry_match(18, 2, 2880) == 0);
    CHECK(isa8888_fdc_geometry_by_name("320k-250")->rate_select == 0x02 && isa8888_fdc_total_sectors(isa8888_fdc_geometry_by_name("320k")) == 640);
}

static void test_chs(void)
{
    unsigned id;
    printf("lba and c/h/s\n");
    for (id = 1; id <= 5; ++id) {
        const isa8888_fdc_geometry *g = isa8888_fdc_geometry_by_id(id);
        uint32_t lba, c, h, s, total = isa8888_fdc_total_sectors(g), bad = 0;
        for (lba = 0; lba < total; ++lba) {
            if (isa8888_fdc_lba_to_chs(g, lba, &c, &h, &s) != 0) { bad++; continue; }
            if (!isa8888_fdc_chs_valid(g, c, h, s) || isa8888_fdc_chs_to_lba(g, c, h, s) != lba) bad++;
        }
        CHECK(bad == 0);
        CHECK(isa8888_fdc_lba_to_chs(g, total, &c, &h, &s) == -1);
        CHECK(isa8888_fdc_lba_to_chs(g, 0, 0, &h, &s) == -1);
        CHECK(!isa8888_fdc_chs_valid(g, 0, 0, 0) && !isa8888_fdc_chs_valid(g, 0, 2, 1) &&
              !isa8888_fdc_chs_valid(g, g->cylinders, 0, 1) && !isa8888_fdc_chs_valid(g, 0, 0, g->sectors_per_track + 1u));
    }
    {
        const isa8888_fdc_geometry *g = isa8888_fdc_geometry_by_id(ISA8888_FDC_GEOM_360K);
        uint32_t c, h, s;
        CHECK(isa8888_fdc_lba_to_chs(g, 0, &c, &h, &s) == 0 && c == 0 && h == 0 && s == 1);
        CHECK(isa8888_fdc_lba_to_chs(g, 9, &c, &h, &s) == 0 && c == 0 && h == 1 && s == 1);
        CHECK(isa8888_fdc_lba_to_chs(g, 719, &c, &h, &s) == 0 && c == 39 && h == 1 && s == 9);
    }
}

static void test_commands(void)
{
    uint8_t b[ISA8888_FDC_MAX_COMMAND];
    static const uint8_t spec_drv[3] = {0x03, 0xDF, 0x04}, spec_drv_pio[3] = {0x03, 0xDF, 0x05}, spec_ctl[3] = {0x03, 0xDF, 0x20};
    static const uint8_t seek[3] = {0x0F, 0x05, 0x4E}, recal[2] = {0x07, 0x01}, rid[2] = {0x4A, 0x04};
    static const uint8_t rd[9] = {0x46, 0x04, 0x27, 0x01, 0x09, 0x02, 0x09, 0x2A, 0xFF};
    printf("command bytes\n");
    CHECK(isa8888_fdc_cmd_specify(b, 0xDF, 0x02, 0) == 3 && bytes_eq(b, spec_drv, 3));
    CHECK(isa8888_fdc_cmd_specify(b, 0xDF, 0x02, 1) == 3 && bytes_eq(b, spec_drv_pio, 3));
    CHECK(isa8888_fdc_cmd_specify(b, 0xDF, 0x10, 0) == 3 && bytes_eq(b, spec_ctl, 3));
    CHECK(isa8888_fdc_cmd_sense_interrupt(b) == 1 && b[0] == 0x08);
    CHECK(isa8888_fdc_cmd_recalibrate(b, 5) == 2 && bytes_eq(b, recal, 2));
    CHECK(isa8888_fdc_cmd_seek(b, 1, 1, 78) == 3 && bytes_eq(b, seek, 3));
    CHECK(isa8888_fdc_cmd_read_id(b, 0, 1) == 2 && bytes_eq(b, rid, 2));
    CHECK(isa8888_fdc_cmd_read_sector(b, 0, 39, 1, 9, 0x2A) == 9 && bytes_eq(b, rd, 9));
    {
        static const uint8_t trk[9] = {0x46, 0x00, 0x4F, 0x00, 0x01, 0x02, 0x0F, 0x1B, 0xFF};
        CHECK(isa8888_fdc_cmd_read_data(b, 0, 79, 0, 1, 15, 0x1B) == 9 && bytes_eq(b, trk, 9));
    }
    CHECK(isa8888_fdc_dor(0, 1, 1) == 0x1C && isa8888_fdc_dor(0, 0, 1) == 0x0C && isa8888_fdc_dor(1, 1, 1) == 0x2D);
    CHECK(isa8888_fdc_dor(3, 1, 0) == 0x87);
}

static void test_results(void)
{
    uint8_t r[16];
    uint32_t n;
    static const uint8_t clean[7] = {0x00, 0x00, 0x00, 0x05, 0x01, 0x03, 0x02};
    printf("result bytes\n");
    CHECK(isa8888_fdc_seek_done(0x20) && isa8888_fdc_seek_done(0x25) && !isa8888_fdc_seek_done(0x28) && !isa8888_fdc_seek_done(0x70));
    CHECK(isa8888_fdc_st0_ok(0x24) && !isa8888_fdc_st0_ok(0x40));
    CHECK(isa8888_fdc_result_clean(clean, 7) && !isa8888_fdc_result_clean(clean, 6));
    CHECK(isa8888_fdc_result_chrn_matches(clean, 7, 5, 1, 3) && !isa8888_fdc_result_chrn_matches(clean, 7, 5, 1, 4));

    /* short tails */
    memcpy(r, "\x05\x01\x03\x02", 4); n = 4;
    CHECK(isa8888_fdc_promote_short_result(r, &n, 5, 1, 3) == 1 && n == 7 && bytes_eq(r, clean, 7));
    memcpy(r, "\xAA\x05\x01\x03\x02", 5); n = 5;
    CHECK(isa8888_fdc_promote_short_result(r, &n, 5, 1, 3) == 1 && n == 7 && bytes_eq(r, clean, 7));
    memcpy(r, "\x01\x03\x02", 3); n = 3;
    CHECK(isa8888_fdc_promote_short_result(r, &n, 5, 1, 3) == 1 && n == 7 && bytes_eq(r, clean, 7));
    memcpy(r, "\x03\x02", 2); n = 2;
    CHECK(isa8888_fdc_promote_short_result(r, &n, 5, 1, 3) == 1 && n == 7 && bytes_eq(r, clean, 7));
    memcpy(r, "\x03\x03", 2); n = 2;
    CHECK(isa8888_fdc_promote_short_result(r, &n, 5, 1, 3) == 0 && n == 2 && r[1] == 0x03);
    memcpy(r, "\x02", 1); n = 1;
    CHECK(isa8888_fdc_promote_short_result(r, &n, 5, 1, 3) == 0 && n == 1);
    memcpy(r, clean, 7); r[0] = 0x40; n = 7;
    CHECK(isa8888_fdc_promote_short_result(r, &n, 5, 1, 3) == 0 && r[0] == 0x40);

    /* end of cylinder */
    memcpy(r, clean, 7); r[0] = 0x44; r[1] = 0x80;
    CHECK(isa8888_fdc_result_end_of_cylinder_ok(r, 7, 5, 1, 3));
    r[0] = 0x40; CHECK(isa8888_fdc_result_end_of_cylinder_ok(r, 7, 5, 1, 3));
    r[0] = 0x41; CHECK(!isa8888_fdc_result_end_of_cylinder_ok(r, 7, 5, 1, 3));
    r[0] = 0x40; r[1] = 0x81; CHECK(!isa8888_fdc_result_end_of_cylinder_ok(r, 7, 5, 1, 3));
    r[1] = 0x80; r[5] = 4; CHECK(!isa8888_fdc_result_end_of_cylinder_ok(r, 7, 5, 1, 3));
}

int main(void)
{
    test_geometry();
    test_chs();
    test_commands();
    test_results();
    if (fails) { printf("fdc: %d failed\n", fails); return 1; }
    printf("fdc: all passed\n");
    return 0;
}
