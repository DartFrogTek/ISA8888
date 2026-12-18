#pragma once

/*
 * The controller constants live in software/core (include/isa8888/fdc.h),
 * shared with it8888ctl.  These names are the driver's own spelling of them.
 *
 * Kernel mode has no <stdint.h> here: give core the fixed-width types from
 * the WDK's, as the it8888vdma driver does in its public.h.
 */
#ifndef ISA8888_HAVE_STDINT_TYPES
#define ISA8888_HAVE_STDINT_TYPES 1
typedef UINT8 uint8_t;
typedef UINT16 uint16_t;
typedef UINT32 uint32_t;
#endif
#include "../../../../../core/include/isa8888/fdc.h"

#define FDC_PRIMARY_BASE        ISA8888_FDC_PRIMARY_BASE
#define FDC_SECONDARY_BASE      ISA8888_FDC_SECONDARY_BASE

#define FDC_REG_STATUS_A        ISA8888_FDC_REG_STATUS_A
#define FDC_REG_STATUS_B        ISA8888_FDC_REG_STATUS_B
#define FDC_REG_DOR             ISA8888_FDC_REG_DOR
#define FDC_REG_TDR             ISA8888_FDC_REG_TDR
#define FDC_REG_MSR             ISA8888_FDC_REG_MSR
#define FDC_REG_DSR             ISA8888_FDC_REG_DSR
#define FDC_REG_FIFO            ISA8888_FDC_REG_FIFO
#define FDC_REG_DIR             ISA8888_FDC_REG_DIR
#define FDC_REG_CCR             ISA8888_FDC_REG_CCR

#define FDC_MSR_D0B             ISA8888_FDC_MSR_D0B
#define FDC_MSR_D1B             ISA8888_FDC_MSR_D1B
#define FDC_MSR_D2B             ISA8888_FDC_MSR_D2B
#define FDC_MSR_D3B             ISA8888_FDC_MSR_D3B
#define FDC_MSR_CB              ISA8888_FDC_MSR_CB
#define FDC_MSR_NDM             ISA8888_FDC_MSR_NDM
#define FDC_MSR_DIO             ISA8888_FDC_MSR_DIO
#define FDC_MSR_RQM             ISA8888_FDC_MSR_RQM

#define FDC_DOR_DRIVE_MASK      ISA8888_FDC_DOR_DRIVE_MASK
#define FDC_DOR_RESET           ISA8888_FDC_DOR_RESET
#define FDC_DOR_DMA_IRQ         ISA8888_FDC_DOR_DMA_IRQ
#define FDC_DOR_MOTOR0          ISA8888_FDC_DOR_MOTOR0
#define FDC_DOR_MOTOR1          ISA8888_FDC_DOR_MOTOR1
#define FDC_DOR_MOTOR2          ISA8888_FDC_DOR_MOTOR2
#define FDC_DOR_MOTOR3          ISA8888_FDC_DOR_MOTOR3

#define FDC_SECTOR_SIZE_CODE_512    ISA8888_FDC_SIZE_CODE_512
#define FDC_ST0_INTERRUPT_CODE_MASK ISA8888_FDC_ST0_IC_MASK
#define FDC_ST0_SEEK_END            ISA8888_FDC_ST0_SEEK_END
#define FDC_ST0_EQUIPMENT_CHECK     ISA8888_FDC_ST0_EQUIPMENT_CHECK
#define FDC_ST0_NOT_READY           ISA8888_FDC_ST0_NOT_READY
#define FDC_ST0_HEAD_ADDRESS        ISA8888_FDC_ST0_HEAD
#define FDC_ST0_DRIVE_MASK          ISA8888_FDC_ST0_DRIVE_MASK
