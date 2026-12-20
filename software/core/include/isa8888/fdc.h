/* SPDX-License-Identifier: MIT */
/*
 * Floppy disk controller (765 / 82077 compatible) logic with no I/O:
 * register and command constants, media geometry, LBA <-> C/H/S, the
 * command byte sequences, and the checks on result bytes.
 *
 * The caller owns the port access, waits and IRQs.  A command is built into
 * a byte array here and the caller sends it through the FIFO; result bytes
 * the caller drained are judged here.
 *
 * Used by the dftfdc driver and by it8888ctl's fdc-read.
 */
#ifndef ISA8888_FDC_H
#define ISA8888_FDC_H

#include "types.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ---- registers (offsets from the controller base, 3F0h on a PC) ---- */
#define ISA8888_FDC_PRIMARY_BASE    0x03F0u
#define ISA8888_FDC_SECONDARY_BASE  0x0370u

#define ISA8888_FDC_REG_STATUS_A    0u   /* read, PS/2 only */
#define ISA8888_FDC_REG_STATUS_B    1u   /* read, PS/2 only */
#define ISA8888_FDC_REG_DOR         2u   /* write */
#define ISA8888_FDC_REG_TDR         3u   /* tape drive register */
#define ISA8888_FDC_REG_MSR         4u   /* read */
#define ISA8888_FDC_REG_DSR         4u   /* write */
#define ISA8888_FDC_REG_FIFO        5u   /* read/write */
#define ISA8888_FDC_REG_DIR         7u   /* read */
#define ISA8888_FDC_REG_CCR         7u   /* write */

#define ISA8888_FDC_MSR_D0B         0x01u
#define ISA8888_FDC_MSR_D1B         0x02u
#define ISA8888_FDC_MSR_D2B         0x04u
#define ISA8888_FDC_MSR_D3B         0x08u
#define ISA8888_FDC_MSR_CB          0x10u
#define ISA8888_FDC_MSR_NDM         0x20u
#define ISA8888_FDC_MSR_DIO         0x40u
#define ISA8888_FDC_MSR_RQM         0x80u

#define ISA8888_FDC_DOR_DRIVE_MASK  0x03u
#define ISA8888_FDC_DOR_RESET       0x04u   /* 1 = run, 0 = held in reset */
#define ISA8888_FDC_DOR_DMA_IRQ     0x08u   /* DREQ and IRQ gate */
#define ISA8888_FDC_DOR_MOTOR0      0x10u
#define ISA8888_FDC_DOR_MOTOR1      0x20u
#define ISA8888_FDC_DOR_MOTOR2      0x40u
#define ISA8888_FDC_DOR_MOTOR3      0x80u

#define ISA8888_FDC_CMD_SPECIFY         0x03u
#define ISA8888_FDC_CMD_RECALIBRATE     0x07u
#define ISA8888_FDC_CMD_SENSE_INTERRUPT 0x08u
#define ISA8888_FDC_CMD_SEEK            0x0Fu
#define ISA8888_FDC_CMD_READ_ID         0x4Au   /* MFM + READ ID */
#define ISA8888_FDC_CMD_READ_DATA       0x46u   /* MFM + READ DATA, single track */
#define ISA8888_FDC_CMD_READ_DATA_MT    0xC6u   /* MT + MFM + READ DATA */
#define ISA8888_FDC_CMD_WRITE_DATA      0xC5u   /* MT + MFM + WRITE DATA */
#define ISA8888_FDC_CMD_WRITE_DATA_1T   0x45u   /* MFM + WRITE DATA, single track */
#define ISA8888_FDC_CMD_FORMAT_TRACK    0x4Du   /* MFM + FORMAT TRACK */
#define ISA8888_FDC_CMD_SENSE_DRIVE     0x04u   /* SENSE DRIVE STATUS: one result byte, ST3 */
#define ISA8888_FDC_ST3_WRITE_PROTECT   0x40u
#define ISA8888_FDC_ST1_NOT_WRITABLE    0x02u
#define ISA8888_FDC_FORMAT_FILL         0xF6u   /* the data byte FORMAT writes (DOS FORMAT's) */

#define ISA8888_FDC_SIZE_CODE_512       2u      /* N: 128 << 2 = 512 bytes */
#define ISA8888_FDC_SECTOR_BYTES        512u

#define ISA8888_FDC_ST0_IC_MASK         0xC0u   /* interrupt code: 00 = normal end */
#define ISA8888_FDC_ST0_SEEK_END        0x20u
#define ISA8888_FDC_ST0_EQUIPMENT_CHECK 0x10u
#define ISA8888_FDC_ST0_NOT_READY       0x08u
#define ISA8888_FDC_ST0_HEAD            0x04u
#define ISA8888_FDC_ST0_DRIVE_MASK      0x03u
#define ISA8888_FDC_ST1_END_OF_CYLINDER 0x80u

/* ---- media geometry ---- */
#define ISA8888_FDC_GEOM_360K       1u   /* 5.25" DD in a 1.2 MB drive: 300 kbps, double-stepped */
#define ISA8888_FDC_GEOM_1200K      2u   /* 5.25" HD: 500 kbps */
#define ISA8888_FDC_GEOM_360K_250   3u   /* 5.25" DD in a 360 KB (300 RPM) drive: 250 kbps, double-stepped */
#define ISA8888_FDC_GEOM_320K       4u   /* 5.25" DD, 8 sectors (DOS 1.1/2.0), in a 1.2 MB drive */
#define ISA8888_FDC_GEOM_320K_250   5u   /* the same in a 360 KB drive */

typedef struct isa8888_fdc_geometry {
    uint32_t id;               /* ISA8888_FDC_GEOM_* */
    uint16_t cylinders;        /* logical cylinders (as written in the sector IDs) */
    uint8_t  heads;
    uint8_t  sectors_per_track;
    uint16_t bytes_per_sector;
    uint16_t data_rate_kbps;
    uint8_t  gap;              /* GPL for READ/WRITE DATA */
    uint8_t  format_gap;       /* GPL for FORMAT TRACK */
    uint8_t  rate_select;      /* CCR/DSR value */
    uint8_t  double_step;      /* 1: logical cylinder c is physical 2c (48-TPI media, 96-TPI drive) */
    const char *name;          /* "5.25_360K" ... */
    const char *short_name;    /* "360k" ... (it8888ctl geom=) */
} isa8888_fdc_geometry;

/* NULL if unknown. */
const isa8888_fdc_geometry *isa8888_fdc_geometry_by_id(uint32_t id);
/* Matches short_name or name, case-sensitive.  NULL if unknown. */
const isa8888_fdc_geometry *isa8888_fdc_geometry_by_name(const char *name);
uint32_t isa8888_fdc_total_sectors(const isa8888_fdc_geometry *g);
/* The first geometry with this layout (a DOS boot sector's BPB says sectors
   per track, heads and total sectors).  The 1.2 MB drive rates come first,
   so 9/2/720 gives "360k", not "360k-250".  NULL if none matches. */
const isa8888_fdc_geometry *isa8888_fdc_geometry_match(uint32_t sectors_per_track, uint32_t heads, uint32_t total_sectors);

/* 0 on success, -1 if out of range.  Sector numbers are 1-based. */
int isa8888_fdc_lba_to_chs(const isa8888_fdc_geometry *g, uint32_t lba,
                           uint32_t *cylinder, uint32_t *head, uint32_t *sector);
int isa8888_fdc_chs_valid(const isa8888_fdc_geometry *g, uint32_t cylinder, uint32_t head, uint32_t sector);
uint32_t isa8888_fdc_chs_to_lba(const isa8888_fdc_geometry *g, uint32_t cylinder, uint32_t head, uint32_t sector);
/* The cylinder to SEEK to for a logical cylinder, and the first one past the end. */
uint32_t isa8888_fdc_physical_cylinder(const isa8888_fdc_geometry *g, uint32_t cylinder);
uint32_t isa8888_fdc_physical_cylinders(const isa8888_fdc_geometry *g);

/* ---- command bytes: each writes into out[] and returns the count ---- */
#define ISA8888_FDC_MAX_COMMAND 9
/* Head/drive byte used by most commands: HD in bit 2, drive in bits 0-1. */
uint8_t isa8888_fdc_head_drive(uint32_t head, uint32_t drive);
/* SPECIFY: srt_hut as is; byte 2 = (hlt << 1) | ND. */
int isa8888_fdc_cmd_specify(uint8_t out[3], uint8_t srt_hut, uint8_t hlt, int non_dma);
int isa8888_fdc_cmd_sense_interrupt(uint8_t out[1]);
int isa8888_fdc_cmd_recalibrate(uint8_t out[2], uint32_t drive);
int isa8888_fdc_cmd_seek(uint8_t out[3], uint32_t drive, uint32_t head, uint32_t physical_cylinder);
int isa8888_fdc_cmd_read_id(uint8_t out[2], uint32_t drive, uint32_t head);
/* READ DATA (46h, single track, MFM) of 512-byte sectors first..eot of one
   track side; DTL = FFh. */
int isa8888_fdc_cmd_read_data(uint8_t out[9], uint32_t drive, uint32_t cylinder, uint32_t head,
                              uint32_t first_sector, uint32_t eot, uint8_t gap);
/* READ DATA of one 512-byte sector: EOT = sector, so the controller stops
   after it (no multi-track, no read past the sector). */
int isa8888_fdc_cmd_read_sector(uint8_t out[9], uint32_t drive, uint32_t cylinder, uint32_t head,
                                uint32_t sector, uint8_t gap);
/* WRITE DATA (45h, single track, MFM) of 512-byte sectors first..eot. */
int isa8888_fdc_cmd_write_data(uint8_t out[9], uint32_t drive, uint32_t cylinder, uint32_t head,
                               uint32_t first_sector, uint32_t eot, uint8_t gap);
/* FORMAT TRACK (4Dh, MFM): N = 2, `sectors` sectors, gap = the geometry's
   format_gap, data byte `fill`.  The controller then takes sectors * 4 ID
   bytes (C H R N) over DMA: isa8888_fdc_format_ids builds them. */
int isa8888_fdc_cmd_format_track(uint8_t out[6], uint32_t drive, uint32_t head, uint32_t sectors,
                                 uint8_t gap, uint8_t fill);
/* The ID table for FORMAT TRACK: sectors 1..sectors, in order (no interleave). */
uint32_t isa8888_fdc_format_ids(uint8_t *out, uint32_t cylinder, uint32_t head, uint32_t sectors);
int isa8888_fdc_cmd_sense_drive(uint8_t out[2], uint32_t drive, uint32_t head);
/* DOR value: running (reset released), DMA/IRQ gate as given, the drive
   selected, and its motor on or off. */
uint8_t isa8888_fdc_dor(uint32_t drive, int motor_on, int dma_irq_gate);

/* ---- result bytes ---- */
/* ST0 interrupt code 00 (normal termination). */
int isa8888_fdc_st0_ok(uint8_t st0);
/* After SEEK/RECALIBRATE + SENSE INTERRUPT: normal end with seek end set,
   no equipment check or not ready (ST0 & F8h == 20h). */
int isa8888_fdc_seek_done(uint8_t st0);
/* A 7-byte READ result with ST0 code 00 and ST1 = ST2 = 0. */
int isa8888_fdc_result_clean(const uint8_t *res, uint32_t len);
/* The C/H/R/N of a 7-byte result match the request (N = 2). */
int isa8888_fdc_result_chrn_matches(const uint8_t *res, uint32_t len,
                                    uint32_t cylinder, uint32_t head, uint32_t sector);
/* PIO reads sometimes drain only the tail of the result (C H R N, H R N or
   R N) after a full 512-byte sector.  If the visible tail matches the
   request, rewrite res[] as a clean 7-byte result and return 1 (*len = 7).
   res must have room for 7 bytes.  Returns 0 and changes nothing otherwise. */
int isa8888_fdc_promote_short_result(uint8_t *res, uint32_t *len,
                                     uint32_t cylinder, uint32_t head, uint32_t sector);
/* A one-sector PIO read that ended with ST0 40h/44h, ST1 80h (end of
   cylinder, no terminal count), ST2 0 and a matching C/H/R/N: the data is good. */
int isa8888_fdc_result_end_of_cylinder_ok(const uint8_t *res, uint32_t len,
                                          uint32_t cylinder, uint32_t head, uint32_t sector);

#ifdef __cplusplus
}
#endif

#endif
