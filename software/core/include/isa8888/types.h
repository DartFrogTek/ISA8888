/* SPDX-License-Identifier: MIT */
/*
 * Fixed-width integer types for core code.
 *
 * Normally this is <stdint.h>.  A build that already has uint8_t..uint32_t
 * from somewhere else (the Windows driver gets them from public.h, typedef'd
 * over the WDK's UINT8..UINT32) defines ISA8888_HAVE_STDINT_TYPES first, so
 * the types are not declared twice.
 */
#ifndef ISA8888_TYPES_H
#define ISA8888_TYPES_H

#ifndef ISA8888_HAVE_STDINT_TYPES
#include <stdint.h>
#endif

#endif
