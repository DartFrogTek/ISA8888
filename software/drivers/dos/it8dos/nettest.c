/* SPDX-License-Identifier: MIT */
/*
 * nettest - does the network card work on real DOS?  Through its packet driver
 * (ne8888, or any other): an address by DHCP, then pings to the router, short
 * ones, 1000 bytes and full ones, with every byte checked.  One line at the end,
 * PASS or FAIL; exit code 0 or 5.  Real mode.
 *
 *   nettest [n=<pings of each size>]
 *
 * It gives the address back at the end.  Build with -s -zu: the receiver runs on
 * the packet driver's stack.
 */
#include <dos.h>
#include <i86.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef unsigned char u8;
typedef unsigned short u16;
typedef unsigned long u32;
#define FAR __far
#include "pktping.h"

int main(int argc, char **argv) {
  static const u16 sizes[] = { 32, 1000, 1472 };
  volatile u32 FAR *tick = (volatile u32 FAR *)MK_FP(0x40, 0x6C);
  unsigned i, k, n = 50, got = 0, want = 0, bad = 0, refused = 0;
  u32 t, t0;
  const char *why;
  if (argc > 1 && !strncmp(argv[1], "n=", 2))
    n = (unsigned)atoi(argv[1] + 2);
  why = pk_open();
  if (!why) {
    why = pk_start();
    if (why)
      pk_close();
  }
  if (why) {
    printf("FAIL  network card            %s\n", why);
    return 5;
  }
  printf("address %u.%u.%u.%u, router %u.%u.%u.%u\n", pk.ip[0], pk.ip[1], pk.ip[2], pk.ip[3],
         pk.router[0], pk.router[1], pk.router[2], pk.router[3]);
  t0 = *tick;
  for (k = 0; k < sizeof sizes / sizeof sizes[0] && refused < 3u; ++k) {
    pk.bytes = sizes[k];
    pk.replies = pk.bad = pk.sent = pk.refused = 0;
    for (i = 0; i < n; ++i) {
      u16 r = (u16)(pk.replies + pk.bad);
      if (!pk_ping() && ++refused >= 3u)
        break;                        /* the driver has stopped */
      for (t = *tick; (u16)(pk.replies + pk.bad) == r && *tick - t < 18u;) {
      }
    }
    printf("%u bytes: %u sent, %u back, %u of them wrong\n", sizes[k], pk.sent, pk.replies + pk.bad, pk.bad);
    want += n;
    got += pk.replies;
    bad += pk.bad;
  }
  t = (*tick - t0) * 55ul / (want ? want : 1u);
  want = n * (unsigned)(sizeof sizes / sizeof sizes[0]);
  pk_end();
  /* one lost now and then is the network's right */
  i = bad || got + want / 50u < want;
  printf("%s  network card            %u of %u pings of 32 to 1472 bytes came back right, %lu ms each\n", i ? "FAIL" : "PASS", got, want, t);
  return i ? 5 : 0;
}
