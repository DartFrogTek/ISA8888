; SPDX-License-Identifier: MIT
; The start of a hard disk that ISAIDE /FORMAT writes: goes on with the active partition's
; boot sector.  Sectors by number (INT 13h function 42h).
; nasm -fbin mbr.asm -o mbr.bin     (the bytes are in software/core/cards/isa8888_fat16.h)
bits 16
cpu 386
org 0x600
start:
        cli
        xor     ax, ax
        mov     ss, ax
        mov     sp, 0x7C00
        mov     ds, ax
        mov     es, ax
        sti
        cld
        mov     si, sp
        mov     di, 0x600
        mov     cx, 256
        rep     movsw
        jmp     0:go
go:     mov     si, 0x600 + 446
        mov     cx, 4
.next:  cmp     byte [si], 0x80
        je      this
        add     si, 16
        loop    .next
        mov     bx, m_none
fail:   mov     al, [bx]
        or      al, al
        jz      $
        push    bx
        mov     bx, 7
        mov     ah, 14
        int     0x10
        pop     bx
        inc     bx
        jmp     fail
this:  push    dword 0
        push    dword [si + 8]
        push    dword 0x7C00
        push    dword 0x10010
        mov     di, sp
        push    si
        mov     si, di
        mov     ah, 0x42
        push    dx
        int     0x13
        pop     dx
        pop     si
        lea     sp, [di + 16]
        mov     bx, m_read
        jc      fail
        cmp     word [0x7DFE], 0xAA55
        jne     fail
        jmp     0:0x7C00
m_none  db "No active partition", 0
m_read  db "The partition cannot be read", 0
        times 440 - ($ - $$) db 0
