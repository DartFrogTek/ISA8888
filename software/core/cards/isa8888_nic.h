/* SPDX-License-Identifier: MIT */
/*
 * isa8888_nic - an NE2000 as a network card: send, receive, what it listens to.
 * For drivers of our own (the DOS packet driver ne8888).  In DOSBox-X the guest
 * brings its own driver and the bridge passes the ports on.
 *
 * Port I/O only.  A read goes between any two writes and every call ends with a
 * read (rule 6).  A 16-bit card moves words, one in an 8-bit slot bytes, and
 * has 8 KB of buffer RAM there.  No allocation, no globals; builds as 16-bit
 * DOS code.  Nothing here knows of interrupts: one call at a time.
 *
 * All calls: -1 = an access failed, nothing more is sent from then on.
 */
#ifndef ISA8888_NIC_H
#define ISA8888_NIC_H

#include "isa8888_bridge.h"
#include "isa8888_ne2k.h"

#ifdef __cplusplus
extern "C" {
#endif

#define ISA8888_NIC_ISR     7u        /* its status port, from the base */
#define ISA8888_NIC_WANTS   0x15u     /* there: received, received with an error, no room left */
#define ISA8888_NIC_MAX     1514u     /* a frame without its checksum */
#define ISA8888_NIC_MIN     60u

/* what to receive, numbered as in the packet driver specification */
#define ISA8888_NIC_OFF     1u
#define ISA8888_NIC_OWN     2u
#define ISA8888_NIC_BCAST   3u
#define ISA8888_NIC_MCAST   4u        /* and the multicast addresses of isa8888_nic_multicast() */
#define ISA8888_NIC_ALLMC   5u
#define ISA8888_NIC_ALL     6u

typedef struct isa8888_nic {
  const isa8888_backend *be;
  uint16_t base;
  /* The status port is the ISR on register page 0 only.  Between these two it
     is not: whoever else reads it has to stay out.  Both may be NULL. */
  void (*lock)(void *ctx);
  void (*unlock)(void *ctx);
  void *lock_ctx;

  uint8_t mac[6];
  uint8_t slot8;
  uint8_t mode;
  uint8_t mar[8];
  uint8_t rx_first, rx_stop;          /* the receive ring, in pages of 256 bytes */
  uint8_t rx_at;                      /* the next packet */
  uint8_t rx_after;                   /* the one behind it */
  uint16_t rx_len;                    /* its length, 0 = not looked at yet */
  uint8_t tx_slots, tx_slot, tx_busy;
  uint8_t full;                       /* the ring was, and is being emptied */
  uint8_t wrote, broken;
  /* counts */
  uint32_t rx, tx, rx_errors, tx_errors, overruns, resyncs;
} isa8888_nic;

/* After isa8888_ne2k_probe() said yes: starts the card, with its interrupt off.
   mode: ISA8888_NIC_... */
int isa8888_nic_open(isa8888_nic *n, const isa8888_backend *be, uint16_t base, const isa8888_ne2k *found, unsigned mode);
/* Stops it: nothing is received and no interrupt comes. */
int isa8888_nic_close(isa8888_nic *n);

/* The interrupt when something was received. */
int isa8888_nic_irq(isa8888_nic *n, int on);
/* The card holds its interrupt up until isa8888_nic_irq(): to find the line. */
int isa8888_nic_raise(isa8888_nic *n);

int isa8888_nic_mode(isa8888_nic *n, unsigned mode);
int isa8888_nic_address(isa8888_nic *n, const uint8_t mac[6]);
int isa8888_nic_multicast(isa8888_nic *n, const uint8_t *list, unsigned count);

/* The next packet: 1 = here, *len bytes; 0 = none.  Any number of reads (from
   an even offset) and one isa8888_nic_rx_done() follow. */
int isa8888_nic_rx(isa8888_nic *n, unsigned *len);
int isa8888_nic_rx_read(isa8888_nic *n, unsigned off, uint8_t *to, unsigned count);
int isa8888_nic_rx_done(isa8888_nic *n);

/* len up to ISA8888_NIC_MAX; a short one is filled up with zeros.  Returns when
   the card has it: 0; 1 = the card did not get rid of the one before. */
int isa8888_nic_send(isa8888_nic *n, const uint8_t *data, unsigned len);

#ifdef __cplusplus
}
#endif
#endif
