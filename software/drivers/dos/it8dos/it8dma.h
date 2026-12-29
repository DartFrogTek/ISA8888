/* it8dma.h: the memory for the sound card's DMA, kept before anything else takes it.
 * SPDX-License-Identifier: MIT
 *
 * The ISA8888 reaches the first 16 MB only.  HDPMI takes 1/64 of the PC's memory for itself when it
 * loads, from the bottom, so on a PC with 1 GB or more nothing is left there for gus8888, which can
 * only load after it.  "it8dos dma" runs before HDPMI: it takes 128 KB from the XMS driver (JEMMEX),
 * locks them and leaves this name at their end.  gus8888 looks for it in the XMS driver's list.
 * A 64 KB piece that starts at a 64 KB boundary never reaches the last KB of the block. */
#ifndef IT8DMA_H
#define IT8DMA_H
#define IT8DMA_KB 128u
#define IT8DMA_NAME "IT8DMA01" /* 8 bytes */
#define IT8DMA_NAME_AT (IT8DMA_KB * 1024ul - 16ul)
#define IT8DMA_LIMIT_KB 16384ul
#endif
