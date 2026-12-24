; SPDX-License-Identifier: MIT
; GUSFLOP.COM: sound DMA to a GUS (240h, DMA 1) while a 360K disk in A: is read.
;
; Pass 1 reads all 80 track sides through INT 13h with the GUS idle and keeps a
; checksum of each.  Pass 2 reads them again while a 91 Hz timer interrupt
; uploads 512 bytes at a time to the GUS by DMA and reads 16 of them back.
; Every checksum and every byte must match.  Writes RESULT.TXT.
; Build: nasm -f bin GUSFLOP.ASM -o GUSFLOP.COM    Errorlevel: 0 pass, 1 fail.
; Try it with no card: -dSLOW, and an emulated GUS with a disk image in A:.
        cpu 386
        org 100h
GUS     equ 240h
NSLOT   equ 64                  ; uploads go round 64 x 512 bytes from DRAM 10000h
TRKLEN  equ 9*512

start:  mov dx, m_hello
        call print
        ; a 512-byte DMA buffer inside one 64 KB page
        mov ax, cs
        movzx eax, ax
        shl eax, 4
        add eax, dmabuf
        mov [dmaofs], word dmabuf
        mov bx, ax
        neg bx                  ; bytes to the end of the page
        jz .fits
        cmp bx, 512
        jae .fits
        add [dmaofs], bx
        movzx ebx, bx
        add eax, ebx
.fits:  mov [dmaphys], eax

        call gusreset
        ; is there a GUS: one byte out and back
        mov ebx, 1234h
        mov al, 5Ah
        call poke
        call peek
        cmp al, 5Ah
        je .gus
        mov dx, m_nogus
        call print
        mov ax, 4C01h
        int 21h
.gus:
        mov dx, m_p1
        call print
        mov byte [pass], 1
        call readdisk
        mov dx, m_p2
        call print
        mov byte [pass], 2
        call hook
        call readdisk
        call unhook
        call gusreset
        call report
        mov al, 0
        cmp word [failed], 0
        je .out
        inc al
.out:   mov ah, 4Ch
        int 21h

; ---- the disk: 80 track sides, checksums into sums or against them ----
readdisk:
        xor ax, ax
        xor dl, dl
        int 13h
        xor si, si              ; track side 0..79
.trk:   mov byte [tries], 4
.again: mov ax, si
        shr ax, 1
        mov ch, al              ; cylinder
        mov cl, 1
        mov ax, si
        and al, 1
        mov dh, al              ; head
        xor dl, dl
        mov ax, 0209h
        mov bx, trkbuf
        mov byte [inread], 1
        push si
        int 13h
        pop si
%ifdef SLOW                     ; -dSLOW: for an emulator whose floppy takes no time
        pushf
        call pause
        popf
%endif
        mov byte [inread], 0
        jnc .ok
        inc word [retries]
        dec byte [tries]
        jnz .again
        inc word [diskerr]
        jmp short .next
.ok:    push si
        mov si, trkbuf
        mov cx, TRKLEN/2
        xor eax, eax
        xor edx, edx
.sum:   lodsw
        add edx, eax
        rol edx, 3
        loop .sum
        pop si
        mov bx, si
        shl bx, 2
        cmp byte [pass], 1
        jne .cmp
        mov [sums+bx], edx
        jmp short .next
.cmp:   inc word [tracks]
        cmp [sums+bx], edx
        je .next
        inc word [diskbad]
.next:  mov ah, 1               ; Esc: stop early
        int 16h
        jz .nokey
        xor ah, ah
        int 16h
        cmp al, 27
        jne .nokey
        mov byte [aborted], 1
        ret
.nokey: inc si
        cmp si, 80
        jb .trk
        ret

; ---- the timer: 91 Hz, the old handler every fifth time ----
hook:   mov ax, 3508h
        int 21h
        mov [old8], bx
        mov [old8+2], es
        push cs
        pop es
        mov dx, tick
        mov ax, 2508h
        int 21h
        cli
        in al, 21h
        mov [oldmask], al
        or al, 20h              ; IRQ 5
        out 21h, al
        mov al, 36h
        out 43h, al
        mov ax, 13107
        out 40h, al
        mov al, ah
        out 40h, al
        sti
        ret
unhook: ; the last upload first
        mov cx, 200
.w:     cmp byte [busy], 0
        je .done
        mov byte [last], 1
        push cx
        mov ah, 2Ch             ; a DOS call: time passes, the timer runs
        int 21h
        pop cx
        hlt
        loop .w
.done:  cli
        mov al, 36h
        out 43h, al
        xor al, al
        out 40h, al
        out 40h, al
        mov al, [oldmask]
        out 21h, al
        sti
        push ds
        lds dx, [old8]
        mov ax, 2508h
        int 21h
        pop ds
        ret

tick:   pushad
        push ds
        push es
        push cs
        pop ds
        push cs
        pop es
        cld
        call upload
        dec byte [chain]
        jnz .eoi
        mov byte [chain], 5
        pushf
        call far [old8]
        jmp short .x
.eoi:   mov al, 20h
        out 20h, al
.x:     pop es
        pop ds
        popad
        iret

; The upload before: at its end?  Check it, start the next.
upload: cmp byte [busy], 0
        je .new
        mov al, 41h
        call gsel
        in al, dx               ; bit 6: terminal count
        test al, 40h
        jnz .tc
        inc word [late]
        cmp word [late], 100
        jb .ret
        mov word [late], 0
        inc word [notc]
        mov byte [busy], 0
        ret
.tc:    mov word [late], 0
        mov byte [busy], 0
        ; 16 of its 512 bytes, others each time
        mov si, [seq]
        and si, 31
.chk:   mov di, si
        call gdest
        movzx eax, si
        add ebx, eax
        call peek
        mov cl, al
        call pattern
        cmp al, cl
        je .good
        inc word [bytebad]
.good:  add si, 32
        cmp si, 512
        jb .chk
        inc word [checked]
.new:   cmp byte [last], 0
        jne .ret
        inc word [seq]
        mov di, 0
        mov bx, [dmaofs]
.fill:  call pattern
        mov [bx+di], al
        inc di
        cmp di, 512
        jb .fill
        ; 8237 channel 1: single, memory to card
        mov al, 5
        out 0Ah, al
        out 0Ch, al
        mov al, 49h
        out 0Bh, al
        mov eax, [dmaphys]
        out 02h, al
        mov al, ah
        out 02h, al
        shr eax, 16
        out 83h, al
        mov al, 0FFh            ; 511
        out 03h, al
        mov al, 1
        out 03h, al
        out 0Ah, al
        call gdest
        shr ebx, 4
        mov al, 42h
        call gsel
        dec dx
        mov ax, bx
        out dx, ax
        mov al, 41h
        call gsel
        cmp byte [inread], 0
        je .notin
        inc word [during]
.notin: inc word [ups]
        mov byte [busy], 1
        mov al, 21h             ; go, with an IRQ at the end (masked: bit 6 is read)
        out dx, al
.ret:   ret

; al = byte di of upload seq
pattern:
        push bx
        mov ax, [seq]
        mov bl, 31
        mul bl
        mov bx, ax
        mov ax, di
        add bl, ah
        mov bh, 7
        mul bh
        add al, bl
        pop bx
        ret
; ebx = where upload seq goes in the card's memory
gdest:  movzx ebx, word [seq]
        and bx, NSLOT-1
        shl ebx, 9
        add ebx, 10000h
        ret

; ---- GF1 ----
gsel:   mov dx, GUS+103h        ; register al, then dx = 345h
        out dx, al
        inc dx
        inc dx
        ret
dram:   push ax                 ; DRAM address ebx, then dx = 347h
        mov al, 43h
        call gsel
        dec dx
        mov ax, bx
        out dx, ax
        mov al, 44h
        call gsel
        push ebx
        shr ebx, 16
        mov al, bl
        pop ebx
        out dx, al
        inc dx
        inc dx
        pop ax
        ret
poke:   call dram
        out dx, al
        ret
peek:   call dram
        in al, dx
        ret
gusreset:
        mov al, 4Ch
        call gsel
        xor al, al
        out dx, al
        call pause
        mov al, 4Ch
        call gsel
        mov al, 1
        out dx, al
        call pause
        mov al, 41h
        call gsel
        xor al, al
        out dx, al
        in al, dx
        ret
pause:  push es                 ; two BIOS ticks
        push 40h
        pop es
        mov bx, [es:6Ch]
.p:     mov ax, [es:6Ch]
        sub ax, bx
        cmp ax, 2
        jb .p
        pop es
        ret

; ---- report: screen and RESULT.TXT ----
report: mov ax, [diskerr]
        add ax, [diskbad]
        add ax, [notc]
        add ax, [bytebad]
        jnz .bad
        cmp word [tracks], 80
        jne .bad
        cmp word [during], 20   ; else it tested nothing
        jb .bad
        jmp short .put
.bad:   mov word [failed], 1
.put:   mov di, text
        mov si, m_pass
        cmp word [failed], 0
        je .v
        mov si, m_fail
.v:     call cat
        mov bx, table
.row:   mov si, [bx]
        test si, si
        jz .end
        call cat
        mov si, [bx+2]
        mov ax, [si]
        call num
        add bx, 4
        jmp short .row
.end:   mov si, m_crlf
        call cat
        mov byte [di], '$'
        mov dx, text
        call print
        xor cx, cx
        mov dx, fname
        mov ah, 3Ch
        int 21h
        jc .nofile
        mov bx, ax
        mov cx, di
        mov dx, text
        sub cx, dx
        mov ah, 40h
        int 21h
        mov ah, 3Eh
        int 21h
.nofile:ret
cat:    lodsb
        cmp al, '$'
        je .c
        stosb
        jmp short cat
.c:     ret
num:    push bx
        mov bx, 10
        xor cx, cx
.d:     xor dx, dx
        div bx
        push dx
        inc cx
        test ax, ax
        jnz .d
.o:     pop ax
        add al, '0'
        stosb
        loop .o
        pop bx
        ret
print:  mov ah, 9
        int 21h
        ret

m_hello db 'GUSFLOP: sound DMA to the GUS while A: is read. About a minute, Esc stops.',13,10,'$'
m_nogus db 'No GUS at 240h.',13,10,'$'
m_p1    db 'Pass 1: the disk alone...',13,10,'$'
m_p2    db 'Pass 2: the disk again, with uploads...',13,10,'$'
m_pass  db 'GUSFLOP: PASS$'
m_fail  db 'GUSFLOP: FAIL$'
m_crlf  db 13,10,'$'
m1      db ', track sides compared $'
m2      db ', different $'
m3      db ', unreadable $'
m4      db ', read retries $'
m5      db ', uploads $'
m6      db ', started during a read $'
m7      db ', checked $'
m8      db ', wrong bytes $'
m9      db ', no terminal count $'
fname   db 'RESULT.TXT',0
table   dw m1,tracks,m2,diskbad,m3,diskerr,m4,retries,m5,ups,m6,during,m7,checked,m8,bytebad,m9,notc,0

tracks  dw 0
diskbad dw 0
diskerr dw 0
retries dw 0
ups     dw 0
during  dw 0
checked dw 0
bytebad dw 0
notc    dw 0
failed  dw 0
late    dw 0
seq     dw 0
pass    db 0
tries   db 0
inread  db 0
busy    db 0
last    db 0
aborted db 0
chain   db 5

        section .bss
old8    resw 2
oldmask resb 1
dmaofs  resw 1
dmaphys resd 1
sums    resd 80
text    resb 400
dmabuf  resb 1024
trkbuf  resb TRKLEN
