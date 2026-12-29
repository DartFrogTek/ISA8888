; SPDX-License-Identifier: MIT
;
; gus8888.exe, the 16-bit part: enters protected mode through the DPMI host
; (HDPMI32i), loads the 32-bit part that is appended to this file and starts
; it.  What stays in low memory is this segment: the INT 2Fh answer, the
; numbers that `gus8888 /s` shows, and the DPMI host's own data.
;
; The 32-bit part is a flat image linked for address 0.  Its code and data
; selectors have the address of its memory block as base and a 4 GB limit.
; Header: "G8PM", then size in memory, entry point.

        .386
STKPAR  equ 64                          ; the stack, in paragraphs
LOW_ID  equ 0D888h                      ; INT 2Fh AX

code    segment para public use16 'CODE'
        assume cs:code, ds:code, ss:stk

; ---- what the 32-bit part finds here (struct low in gus8888.c) ----
        public lowmem
lowmem  db 'G8LO'
psp     dw 0                            ; +4
envseg  dw 0                            ; +6
old2f   dd 0                            ; +8
keepoff dw offset keep                  ; +12  real mode: stay resident
paras   dw 0                            ; +14  paragraphs to keep
my2f    dw offset new2f, 0              ; +16, +18: where gus16's part of `status` is
qpi     dd 0                            ; +20  QPIEMU's entry
status  db 720 dup (0)                  ; +24  the numbers, and a stack for `keep`

new2f:  cmp ax, LOW_ID
        jne short chain
        mov ax, 3847h                   ; 'G8'
        push cs
        pop es
        xor di, di
        iret
chain:  jmp dword ptr cs:[old2f]

; back in real mode for good
keep:   mov ax, 3100h
        mov dx, cs:[paras]
        int 21h

handle  dw 0
hostpar dw 0
entrypm dd 0
selpsp  dw 0
code32  dw 0
data32  dw 0
selflat dw 0
blklin  dd 0
hdr     dd 0, 0, 0
image   dd 0                            ; file offset of the 32-bit part
exehdr  dw 3 dup (0)

m_file  db 'gus8888.exe cannot be read.', 13, 10, '$'
m_host  db 'No DPMI host for 32-bit programs. Load HDPMI32I -r -x first.', 13, 10, '$'
m_mem   db 'Not enough memory.', 13, 10, '$'

fail:   push cs
        pop ds
        mov ah, 9
        int 21h
        mov ax, 4C01h
        int 21h

start:  mov ax, cs
        mov ds, ax
        mov [psp], es
        mov bx, es:[2Ch]
        mov [envseg], bx
        ; keep the program itself, give the rest back
        mov bx, ss
        mov ax, es
        sub bx, ax
        add bx, STKPAR
        mov [paras], bx
        mov ah, 4Ah
        int 21h

        ; Jemm answers only to a real INT instruction, not to the DPMI
        ; host's simulated one
        push es
        xor di, di
        mov es, di
        mov ax, 1684h
        mov bx, 4354h
        int 2Fh
        or al, al
        jnz short noqpi
        mov word ptr [qpi], di
        mov word ptr [qpi+2], es
noqpi:  pop es

        ; this file: its name is behind the environment
        mov es, [envseg]
        xor di, di
        xor al, al
        cld
nxt:    mov cx, 0FFFFh
        repne scasb
        scasb
        jne short nxt
        add di, 2
        push es
        pop ds
        mov dx, di
        mov ax, 3D00h
        int 21h
        push cs
        pop ds
        mov dx, offset m_file
        jc fail
        mov [handle], ax
        mov bx, ax
        mov cx, 6
        mov dx, offset exehdr
        mov ah, 3Fh
        int 21h
        movzx eax, word ptr [exehdr+4]  ; 512-byte pages
        shl eax, 9
        movzx ecx, word ptr [exehdr+2]
        jcxz short full
        sub eax, 512
        add eax, ecx
full:   mov [image], eax
        mov dx, ax
        shr eax, 16
        mov cx, ax
        mov ax, 4200h
        int 21h
        mov cx, 12
        mov dx, offset hdr
        mov ah, 3Fh
        int 21h
        mov dx, offset m_file
        jc fail
        cmp dword ptr [hdr], 4D503847h  ; 'G8PM'
        jne fail

        mov ax, 1687h
        int 2Fh
        mov dx, offset m_host
        or ax, ax
        jnz fail
        test bl, 1
        jz fail
        mov word ptr [entrypm], di
        mov word ptr [entrypm+2], es
        mov [hostpar], si
        xor ax, ax
        mov es, ax
        mov bx, si
        or bx, bx
        jz short nohost
        mov ah, 48h
        int 21h
        mov dx, offset m_mem
        jc fail
        mov es, ax
nohost: mov ax, 1                       ; a 32-bit client
        call dword ptr [entrypm]
        mov dx, offset m_host
        jc fail

        ; ---- 16-bit protected mode; DS = SS = CS's data ----
        push ds
        pop es
        mov [selpsp], es
        mov bx, word ptr [hdr+6]        ; memory for the 32-bit part
        mov cx, word ptr [hdr+4]
        mov ax, 501h
        int 31h
        jc pmfail
        mov word ptr [blklin], cx
        mov word ptr [blklin+2], bx
        xor ax, ax
        mov cx, 3
        int 31h
        jc pmfail
        mov [code32], ax
        add ax, 8
        mov [data32], ax
        add ax, 8
        mov [selflat], ax
        mov bx, [code32]
        mov cx, 0C0FAh
        call setsel
        mov bx, [data32]
        mov cx, 0C0F2h
        call setsel
        mov bx, [selflat]
        mov dword ptr [entrypm], 0
        push dword ptr [blklin]
        mov dword ptr [blklin], 0
        mov cx, 0C0F2h
        call setsel
        pop dword ptr [blklin]

        ; read the image
        push ds
        mov bx, [handle]
        mov ecx, dword ptr [image]
        mov dx, cx
        shr ecx, 16
        mov ax, 4200h
        int 21h
        xor edx, edx
        mov ds, [data32]
rdloop: mov ecx, 8000h
        mov ah, 3Fh
        int 21h
        jc short rderr
        movzx eax, ax
        add edx, eax
        cmp eax, 8000h
        je short rdloop
        clc
rderr:  pop ds
        jc pmfail
        mov ah, 3Eh
        push edx
        int 21h
        pop edi                         ; zeros behind it
        mov ecx, dword ptr [hdr+4]
        sub ecx, edi
        mov es, [data32]
        xor eax, eax
        cld
        db 67h
        rep stosb

        ; EAX = this segment (linear), EBX = the block, CX = flat selector
        xor eax, eax
        mov ax, cs:[lowseg]
        shl eax, 4
        mov ebx, [blklin]
        mov cx, [selflat]
        mov dx, [data32]
        movzx esi, word ptr [code32]
        push esi
        push dword ptr [hdr+8]
        mov ds, dx
        mov es, dx
        db 66h
        retf

pmfail: push cs
        mov ax, 4C02h
        int 21h

setsel: push cx                         ; BX = selector, CX = rights
        mov cx, word ptr [blklin+2]
        mov dx, word ptr [blklin]
        mov ax, 7
        int 31h
        mov cx, 0FFFFh
        mov dx, cx
        mov ax, 8
        int 31h
        pop cx
        mov ax, 9
        int 31h
        ret

lowseg  dw seg lowmem
code    ends

stk     segment para stack use16 'STACK'
        db STKPAR * 16 dup (?)
stk     ends
        end start
