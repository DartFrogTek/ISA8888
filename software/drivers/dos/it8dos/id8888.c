/* SPDX-License-Identifier: MIT */
/*
 * id8888 - a CompactFlash card or hard disk on an IDE port behind an ISA8888 (a Sound
 * Blaster's, for one) as a drive letter: hd8888.c with another disk below it.
 *
 *   it8dos setup              once per boot, first after the PC was switched on (not `setup scsi`)
 *   id8888                    the disk is the next free drive letter
 *   id8888 /s                 what it did so far
 *   id8888 /u                 take it out of memory again
 *
 * The IDE part of a Plug and Play card is off until somebody switches it on.  This does it,
 * by the same way as `it8888ctl ide-test`: the search for cards resets a Sound Blaster, so
 * id8888 goes first, before the sound driver.
 */
#define HD_IDE
#include "hd8888.c"
