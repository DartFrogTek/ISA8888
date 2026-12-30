/* SPDX-License-Identifier: MIT */
/*
 * rd8888 - a RAM disk as a drive letter: hd8888.c with extended memory (XMS) below it.
 * A game copied to it reads nothing over the ISA bus while it plays (doomgus ram).
 * It touches no card.  What is on it is gone after /u or when the PC restarts.
 *
 *   rd8888 [E:] [kb=24576]    after JEMMEX or HIMEM: the next free drive letter, 8 to 63 MB
 *   rd8888 /s, /set, /u       as hd8888; /set prints "set RD=E:"
 */
#define HD_RAM
#include "hd8888.c"
