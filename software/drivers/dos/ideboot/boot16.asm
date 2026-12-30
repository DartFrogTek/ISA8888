; SPDX-License-Identifier: MIT
; Boot sector of a FAT16 partition that ISAIDE /FORMAT writes: loads FreeDOS's KERNEL.SYS
; from the root directory to 0060:0000 and starts it with the drive in BL, as FreeDOS's own
; boot sector does.  Without that file it says so.  Sectors by number (INT 13h function 42h).
; nasm -fbin boot16.asm -o boot16.bin   (the bytes from 62 on are in core/cards/isa8888_fat16.h)
bits 16
cpu 386
SEG_ equ 0x1FE0                 ; moved up here: the kernel is loaded over 7C00h
%define per     [bp + 13]
%define resv    [bp + 14]
%define nfat    [bp + 16]
%define rootn   [bp + 17]
%define perfat  [bp + 22]
%define hidden  [bp + 28]
%define drv     [bp + 36]
%define fat1    [bp - 4]        ; sector of the first file table
%define data1   [bp - 8]        ; ... of cluster 2
%define have    [bp - 12]       ; the sector in the buffer at SEG_:200h
org 0
        jmp     short start
        nop
        times 62 - ($ - $$) db 0
start:
        cli
        cld
        xor     ax, ax
        mov     ds, ax
        mov     si, 0x7C00
        mov     ax, SEG_
        mov     es, ax
        xor     di, di
        mov     cx, 256
        rep     movsw
        jmp     SEG_:go
go:     mov     ds, ax
        mov     ss, ax
        xor     bp, bp
        mov     sp, -32
        sti
        mov     drv, dl
        movzx   eax, word resv
        add     eax, hidden
        mov     fat1, eax
        movzx   ebx, byte nfat
        movzx   ecx, word perfat
        imul    ebx, ecx
        add     eax, ebx                ; the root directory
        mov     dx, rootn
        shr     dx, 4
        movzx   ebx, dx
        add     ebx, eax
        mov     data1, ebx
.dir:   mov     bx, 0x200
        call    read
        mov     di, bx
.ent:   mov     si, name
        mov     cx, 11
        push    di
        repe    cmpsb
        pop     di
        je      .found
        add     di, 32
        cmp     di, 0x400
        jb      .ent
        inc     eax
        dec     dx
        jnz     .dir
        mov     si, m_none
        jmp     say
.found: mov     si, [di + 26]           ; its first cluster
        or      dword have, -1
        mov     di, 0x60                ; where the next sector goes
.clus:  movzx   eax, si
        dec     ax
        dec     ax
        movzx   ecx, byte per
        mul     ecx
        add     eax, data1
.sec:   push    es
        mov     es, di
        xor     bx, bx
        call    read
        pop     es
        add     di, 32
        cmp     di, SEG_ - 32
        ja      bad
        inc     eax
        loop    .sec
        movzx   eax, si                 ; the next cluster
        shr     eax, 8
        add     eax, fat1
        mov     bx, 0x200
        cmp     eax, have
        je      .same
        mov     have, eax
        call    read
.same:  and     si, 0xFF
        add     si, si
        mov     si, [bx + si]
        cmp     si, 0xFFF8
        jb      .clus
        mov     bl, drv
        mov     dl, bl
        jmp     0x60:0

; sector EAX to ES:BX; every register comes back
read:   pushad
        push    dword 0
        push    eax
        push    es
        push    bx
        push    dword 0x10010
        mov     si, sp
        mov     ah, 0x42
        mov     dl, drv
        int     0x13
        jc      bad
        add     sp, 16
        popad
        ret
bad:    mov     si, m_read
say:    lodsb
        or      al, al
        jz      $
        mov     bx, 7
        mov     ah, 14
        int     0x10
        jmp     say
name    db "KERNEL  SYS"
m_none  db "No KERNEL.SYS on this disk", 0
m_read  db "Disk error", 0
        times 510 - ($ - $$) db 0
        dw      0xAA55
