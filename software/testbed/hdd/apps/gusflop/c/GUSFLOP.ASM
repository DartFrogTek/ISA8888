; SPDX-License-Identifier: MIT
; GUSFLOP.COM: sound DMA to a GUS (240h, DMA 1) while a 360K disk in A: is read.
;
; Pass 1 reads all 80 track sides through INT 13h with the GUS idle and keeps a
; checksum of each.  Pass 2 reads them again while a 91 Hz timer interrupt
; uploads 512 bytes at a time to the GUS by DMA and reads 16 of them back.
; Every checksum and every byte must match.  Writes RESULT.TXT.
; GUSFLOP <mTCP config file>: also network traffic in pass 2, through a packet
; driver at INT 60h.  From the same timer interrupt it sends the gateway a ping
; with 1000 bytes ten times a second and compares every byte that comes back.
; The address and gateway come from the file (IPADDR and GATEWAY, as DHCP.EXE
; writes them).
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

        cmp byte [80h], 1       ; a file name on the command line?
        jbe .nonet
        call netinit
        jnc .nonet
        call nogo               ; dx = why not
        call netoff
        mov ax, 4C01h
        int 21h
.nonet: call gusreset
        ; is there a GUS: one byte out and back
        mov ebx, 1234h
        mov al, 5Ah
        call poke
        call peek
        cmp al, 5Ah
        je .gus
        mov dx, m_nogus
        call nogo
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
        call netoff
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
        cmp byte [neton], 0
        je .nonet
        call nettick
.nonet: dec byte [chain]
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

; ---- the network ----
PING    equ 1000                ; data bytes in each ping

; Reads the config file, finds the packet driver, learns the gateway's address.
; CF = 1: dx = message.
netinit:
        mov bx, 81h             ; the file name, zero at its end
.sp:    cmp byte [bx], ' '
        jne .nm
        inc bx
        jmp short .sp
.nm:    mov si, bx
.nz:    lodsb
        cmp al, ' '
        ja .nz
        mov byte [si-1], 0
        mov dx, bx
        mov ax, 3D00h
        int 21h
        mov dx, m_nocfg
        jc .fail
        mov bx, ax
        mov dx, trkbuf
        mov cx, TRKLEN-1
        mov ah, 3Fh
        int 21h
        mov si, trkbuf
        add si, ax
        mov byte [si], 0
        mov ah, 3Eh
        int 21h
        mov bx, k_ip
        mov di, myip
        call getaddr
        mov dx, m_noip
        jc .fail
        mov bx, k_gw
        mov di, gwip
        call getaddr
        mov dx, m_noip
        jc .fail
        push es                 ; the packet driver
        mov ax, 3560h
        int 21h
        lea di, [bx+3]
        mov si, k_drv
        mov cx, 8
        repe cmpsb
        pop es
        mov dx, m_nodrv
        jne .fail
        mov ax, 0201h           ; access_type: Ethernet, every packet
        mov bx, 0FFFFh
        xor dl, dl
        xor cx, cx
        mov si, k_drv
        mov di, netrecv
        int 60h
        mov dx, m_nodrv
        jc .fail
        mov [handle], ax
        mov byte [opened], 1
        mov bx, ax
        mov ah, 6
        mov di, mymac
        mov cx, 6
        int 60h
        push cs
        pop ds
        mov cx, 20              ; who has the gateway's address?  About 10 s
.arp:   push cx
        call sendarp
        call pause
        call pause
        call pause
        call pause
        pop cx
        cmp byte [gwok], 0
        jne .ok
        loop .arp
        mov dx, m_noarp
.fail:  stc
        ret
.ok:    mov byte [neton], 1
        clc
        ret

netoff: cmp byte [opened], 0
        je .r
        mov byte [neton], 0
        mov byte [opened], 0
        mov bx, [handle]
        mov ah, 3
        int 60h
        push cs
        pop ds
.r:     ret

; bx = key: its address from the file at trkbuf, to di.  CF = 1: not there.
getaddr:
        mov si, trkbuf
.line:  mov bp, bx
        push si
.cmp:   mov al, [ds:bp]
        cmp al, 0
        je .hit
        cmp al, [si]
        jne .no
        inc bp
        inc si
        jmp short .cmp
.hit:   pop ax
        mov cx, 4
.byte:  cmp byte [si], ' '      ; blanks and tabs, or the dot
        ja .num
        cmp byte [si], 0
        je .bad
        inc si
        jmp short .byte
.num:   xor dx, dx
.dig:   mov al, [si]
        sub al, '0'
        cmp al, 9
        ja .end
        inc si
        mov ah, 10
        xchg al, dl
        mul ah
        add al, dl
        mov dl, al
        jmp short .dig
.end:   mov [di], dl
        inc di
        inc si
        loop .byte
        clc
        ret
.no:    pop si
.skip:  lodsb
        cmp al, 0
        je .bad
        cmp al, 10
        jne .skip
        jmp short .line
.bad:   stc
        ret

; An ARP question for the gateway, or (arpans) an answer to who asked for us.
sendarp:
        mov ax, 0FFFFh
        mov di, txbuf
        stosw
        stosw
        stosw
        call .mid
        mov byte [txbuf+21], 1
        xor ax, ax
        stosw
        stosw
        stosw
        mov eax, [gwip]
        stosd
.send:  mov si, txbuf
        mov cx, 60
        jmp netsend
.mid:   mov si, mymac
        movsw
        movsw
        movsw
        mov si, arphdr          ; type ARP, Ethernet, IPv4, 6, 4, opcode
        mov cx, 5
        rep movsw
        mov si, mymac
        movsw
        movsw
        movsw
        mov eax, [myip]
        stosd
        ret
arpans: mov di, txbuf
        mov si, askmac
        movsw
        movsw
        movsw
        call sendarp.mid
        mov byte [txbuf+21], 2
        mov si, askmac          ; its MAC and IP
        movsw
        movsw
        movsw
        movsd
        jmp short sendarp.send

netsend:                        ; ds:si, cx bytes
        mov ah, 4
        int 60h
        push cs
        pop ds
        push cs
        pop es
        ret

; From the timer.  Not while the packet driver works: it masks its IRQ then.
nettick:
        in al, 21h
        test al, 8
        jnz .r
        cmp byte [askarp], 0
        je .ping
        mov byte [askarp], 0
        jmp arpans
.ping:  dec byte [netdiv]
        jnz .r
        mov byte [netdiv], 9
        cmp byte [last], 0
        jne .r
        cmp byte [waiting], 0
        je .new
        inc byte [netlate]
        cmp byte [netlate], 20  ; 2 s: lost
        jb .r
        inc word [netlost]
.new:   mov byte [netlate], 0
        inc word [pseq]
        test word [pseq], 15    ; the gateway keeps us in its table
        jnz .go
        call sendarp
.go:    mov di, txbuf
        mov si, gwmac
        movsw
        movsw
        movsw
        mov si, mymac
        movsw
        movsw
        movsw
        mov si, iphdr
        mov cx, 7
        rep movsw
        mov eax, [myip]
        stosd
        mov eax, [gwip]
        stosd
        mov ax, 0008h           ; echo request
        stosw
        xor ax, ax
        stosw
        mov ax, 'GF'
        stosw
        mov ax, [pseq]
        stosw
        xor cx, cx
.fill:  call pbyte
        stosb
        inc cx
        cmp cx, PING
        jb .fill
        mov word [txbuf+24], 0
        mov si, txbuf+14
        mov cx, 10
        call cksum
        mov [txbuf+24], ax
        mov si, txbuf+34
        mov cx, (8+PING)/2
        call cksum
        mov [txbuf+36], ax
        inc word [pings]
        mov byte [waiting], 1
        mov si, txbuf
        mov cx, 42+PING
        jmp netsend
.r:     ret
pbyte:  mov al, cl              ; data byte cx of ping pseq
        mov ah, 7
        mul ah
        add al, ch
        xor al, [pseq]
        ret
cksum:  xor bx, bx              ; cx words at si; al, ah in network order
.w:     lodsw
        add bx, ax
        adc bx, 0
        loop .w
        mov ax, bx
        not ax
        ret

; The packet driver calls this: ax = 0, a buffer for cx bytes; ax = 1, it is full.
netrecv:
        test ax, ax
        jnz .full
        push cs
        pop es
        mov di, rxbuf
        cmp cx, 1514
        jbe .far
        xor di, di
        mov es, di
.far:   retf
.full:  pushf
        pushad
        push ds
        push es
        push cs
        pop ds
        push cs
        pop es
        cld
        cmp word [rxbuf+12], 0608h
        je .arp
        cmp word [rxbuf+12], 0008h
        jne .x
        cmp byte [rxbuf+23], 1  ; ICMP
        jne .x
        cmp byte [rxbuf+34], 0  ; echo reply
        jne .x
        cmp word [rxbuf+38], 'GF'
        jne .x
        mov ax, [pseq]
        cmp [rxbuf+40], ax
        jne .x
        cmp byte [waiting], 0
        je .x
        mov byte [waiting], 0
        inc word [pongs]
        cmp byte [inread], 0
        je .cmp
        inc word [netdur]
.cmp:   xor cx, cx
        mov si, rxbuf+42
.b:     call pbyte
        cmp al, [si]
        je .same
        inc word [netbad]
.same:  inc si
        inc cx
        cmp cx, PING
        jb .b
        jmp short .x
.arp:   cmp byte [rxbuf+21], 2
        je .ans
        cmp byte [rxbuf+21], 1
        jne .x
        mov eax, [myip]
        cmp [rxbuf+38], eax
        jne .x
        mov si, rxbuf+22        ; who asks: MAC and IP
        mov di, askmac
        mov cx, 5
        rep movsw
        mov byte [askarp], 1
        jmp short .x
.ans:   mov eax, [gwip]
        cmp [rxbuf+28], eax
        jne .x
        mov si, rxbuf+22
        mov di, gwmac
        mov cx, 3
        rep movsw
        mov byte [gwok], 1
.x:     pop es
        pop ds
        popad
        popf
        retf

; ---- report: screen and RESULT.TXT ----
nogo:   push dx                 ; stopped before the test: why, also in RESULT.TXT
        mov di, text
        mov si, m_fail
        call cat
        mov ax, ': '
        stosw
        pop si
        call cat
        jmp putres
report: mov ax, [diskerr]
        add ax, [diskbad]
        add ax, [notc]
        add ax, [bytebad]
        jnz .bad
        cmp word [tracks], 80
        jne .bad
        cmp word [during], 20   ; else it tested nothing
        jb .bad
        cmp word [pings], 0
        je .put
        cmp word [netbad], 0
        jne .bad
        mov ax, [netlost]       ; at most 1 in 10 lost
        mov bx, 10
        mul bx
        cmp ax, [pings]
        ja .bad
        cmp word [netdur], 20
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
        cmp bx, table2
        jne .row
        cmp word [pings], 0
        jne .row
.end:   mov si, m_crlf
        call cat
putres: mov byte [di], '$'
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
n1      db ', pings $'
n2      db ', answered $'
n3      db ', answered during a read $'
n4      db ', lost $'
n5      db ', wrong network bytes $'
m_nocfg db 'Cannot open the mTCP config file.',13,10,'$'
m_noip  db 'No IPADDR and GATEWAY in the mTCP config file: run DHCP first.',13,10,'$'
m_nodrv db 'No packet driver at INT 60h.',13,10,'$'
m_noarp db 'The gateway does not answer.',13,10,'$'
k_ip    db 'IPADDR',0
k_gw    db 'GATEWAY',0
k_drv   db 'PKT DRVR'
arphdr  db 8,6, 0,1, 8,0, 6,4, 0,1
iphdr   db 8,0, 45h,0
        db (28+PING)>>8, (28+PING)&255, 0,0, 0,0, 64,1, 0,0
fname   db 'RESULT.TXT',0
table   dw m1,tracks,m2,diskbad,m3,diskerr,m4,retries,m5,ups,m6,during,m7,checked,m8,bytebad,m9,notc
table2  dw n1,pings,n2,pongs,n3,netdur,n4,netlost,n5,netbad,0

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
neton   db 0
opened  db 0
gwok    db 0
askarp  db 0
waiting db 0
netlate db 0
netdiv  db 9
handle  dw 0
pseq    dw 0
pings   dw 0
pongs   dw 0
netdur  dw 0
netlost dw 0
netbad  dw 0

        section .bss
old8    resw 2
oldmask resb 1
dmaofs  resw 1
dmaphys resd 1
sums    resd 80
text    resb 400
dmabuf  resb 1024
trkbuf  resb TRKLEN
myip    resb 4
gwip    resb 4
mymac   resb 6
gwmac   resb 6
askmac  resb 10
txbuf   resb 1100
rxbuf   resb 1520
