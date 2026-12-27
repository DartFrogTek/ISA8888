/* SPDX-License-Identifier: MIT */
/*
 * isa8888_multi - the parts of a multi-I/O card behind the IT8888: serial ports, parallel
 * ports and the game port.  (Its IDE port is isa8888_ide, its floppy controller
 * isa8888_floppy.)  These have had the same registers at the same few addresses since the
 * first PC, whatever chip is on the card (Goldstar Prime 2, Winbond, UMC, SMC), so
 * nothing here asks for the chip.
 *
 * Port I/O by hand: no DMA, and every interrupt stays off.  Nothing leaves the card: the
 * serial bytes go round inside the chip, and the printer gets no strobe.  Registers that
 * are changed get their old values back.  A read follows every write (rule 6).
 * All calls: host ports; -1 = an access failed, nothing more is sent.  No allocation, no
 * globals; builds as 16-bit DOS code.
 */
#ifndef ISA8888_MULTI_H
#define ISA8888_MULTI_H

#include "isa8888_bridge.h"

#ifdef __cplusplus
extern "C" {
#endif

enum isa8888_uart_kind { ISA8888_UART_8250 = 0, ISA8888_UART_16450, ISA8888_UART_16550, ISA8888_UART_16550A };
const char *isa8888_uart_name(int kind);
typedef struct isa8888_uart {
  int kind;
  unsigned lines_bad;      /* modem lines that do not come back in the loop: bits as in the status register */
  unsigned sent, wrong;    /* bytes through the loop: how many, how many lost or changed */
  uint32_t byte_us;        /* one byte at 9600 bit/s; 1042 is right.  0 = no clock to tell */
} isa8888_uart;
/* 0 = a serial port (see u for how well), 1 = none */
int isa8888_uart_test(const isa8888_backend *be, uint16_t port, isa8888_uart *u);

typedef struct isa8888_lpt {
  uint8_t status;          /* what is on the cable, as read */
  unsigned wrong;          /* of 256 data values */
  int bidir;               /* 1 = the data lines can be turned round */
} isa8888_lpt;
/* 0 = a parallel port, 1 = none */
int isa8888_lpt_test(const isa8888_backend *be, uint16_t port, isa8888_lpt *l);

typedef struct isa8888_game {
  uint8_t before, after;   /* the port before and right after the trigger */
  uint32_t us[4];          /* how long each axis took, 0 = it does not come back (nothing connected) */
} isa8888_game;
/* 0 = a joystick answers, 1 = none.  A port without a joystick reads like no port at all. */
int isa8888_game_test(const isa8888_backend *be, uint16_t port, isa8888_game *g);

#ifdef __cplusplus
}
#endif
#endif
