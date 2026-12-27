; SPDX-License-Identifier: MIT
; PGPLAY.COM: the sound chips and the joystick port of a PicoGUS as DOS games use them.
;
;   PGPLAY T    Tandy 3-voice at C0h, where Tandy games look for it
;   PGPLAY C    CMS / Game Blaster at 220h
;   PGPLAY A    AdLib at 388h
;   PGPLAY M    MIDI at 330h (needs a synthesizer)
;   PGPLAY I    MIDI in the port's "intelligent" mode: the card keeps the time and asks
;               for each note with an interrupt, IRQ 2 (9), as old Roland games play
;   PGPLAY J    joystick at 201h: counts loops as a game does, until a key
;   PGPLAY TCJ  one after the other
;
; Each sound part plays C E G C.  dev_pgus.ps1 starts it in DOSBox-X.
; It touches only its own ports, so it also runs on real DOS where they are open.
; Build: nasm -f bin PGPLAY.ASM -o PGPLAY.COM
        cpu 8086
        org 100h

start:  cld
        mov si, 81h
        xor bp, bp              ; parts done
.next:  lodsb
        cmp al, 13
        je .end
        and al, 0DFh            ; upper case
        mov bx, parts
.find:  cmp byte [bx], 0
        je .next
        cmp al, [bx]
        je .run
        add bx, 3
        jmp .find
.run:   inc bp
        push si
        call [bx+1]
        pop si
        jmp .next
.end:   or bp, bp
        jnz .bye
        mov dx, m_use
        call print
.bye:   mov ax, 4C00h
        int 21h
parts:  db 'T'
        dw tandy
        db 'C'
        dw cms
        db 'A'
        dw adlib
        db 'M'
        dw midi
        db 'I'
        dw intel
        db 'J'
        dw joy
        db 0

print:  mov ah, 9
        int 21h
        ret

; about 0.4 s
rest:   push ax
        push bx
        push cx
        push dx
        xor ah, ah
        int 1Ah
        mov bx, dx
.w:     xor ah, ah
        int 1Ah
        sub dx, bx
        cmp dx, 7
        jb .w
        pop dx
        pop cx
        pop bx
        pop ax
        ret

; ---- Tandy: SN76496, 3 579 545 Hz / 32 / divider
tandy:  mov dx, m_t
        call print
        mov dx, 0C0h
        mov si, t_div
        mov cx, 4
.n:     lodsw                   ; divider, 10 bits
        mov bx, ax
        and al, 0Fh
        or al, 80h              ; voice 1, low 4 bits
        out dx, al
        mov ax, bx
        shr ax, 1
        shr ax, 1
        shr ax, 1
        shr ax, 1
        out dx, al              ; high 6 bits
        mov al, 90h             ; voice 1, loudest
        out dx, al
        call rest
        loop .n
        mov al, 9Fh             ; off
        out dx, al
        ret
t_div:  dw 428, 339, 285, 214

; ---- CMS: SAA1099, 7 159 090 Hz; chip 1 at 220h (data) and 221h (register)
cms:    mov dx, m_c
        call print
        mov ax, 021Ch           ; reset
        call saa
        mov ax, 011Ch           ; sound on
        call saa
        mov ax, 0FF00h          ; voice 0, both sides, loudest
        call saa
        mov ax, 0015h           ; no noise
        call saa
        mov ax, 0114h           ; voice 0 tone on
        call saa
        mov si, c_note
        mov cx, 4
.n:     lodsb
        mov ah, al
        mov al, 10h             ; octave
        call saa
        lodsb
        mov ah, al
        mov al, 08h             ; tone
        call saa
        call rest
        loop .n
        mov ax, 0000h
        call saa
        mov ax, 001Ch
        call saa
        ret
c_note: db 3,83, 3,172, 3,226, 4,83
saa:    push dx                 ; register al = ah
        mov dx, 221h
        out dx, al
        dec dx
        mov al, ah
        out dx, al
        pop dx
        ret

; ---- AdLib: one voice of two sine operators
adlib:  mov dx, m_a
        call print
        mov si, a_set
.s:     lodsw
        or ax, ax
        jz .play
        call opl
        jmp .s
.play:  mov si, a_note
        mov cx, 4
.n:     lodsw                   ; F-number, block 4
        push ax
        mov ah, al
        mov al, 0A0h
        call opl
        pop ax
        or ah, 30h              ; key on
        mov al, 0B0h
        push ax
        call opl
        call rest
        pop ax
        and ah, 0DFh            ; key off
        call opl
        loop .n
        ret
a_set:  db 01h,20h, 20h,01h, 23h,01h, 40h,1Ah, 43h,00h, 60h,0F1h, 63h,0F1h, 80h,77h, 83h,77h, 0C0h,06h, 0,0
a_note: dw 345, 435, 517, 690
opl:    push ax                 ; register al = ah, with the waits a YM3812 needs
        push cx
        push dx
        mov dx, 388h
        out dx, al
        mov cx, 6
.a:     in al, dx
        loop .a
        inc dx
        mov al, ah
        out dx, al
        dec dx
        mov cx, 35
.b:     in al, dx
        loop .b
        pop dx
        pop cx
        pop ax
        ret

; ---- MIDI: MPU-401 in UART mode
midi:   mov dx, m_m
        call print
        mov ah, 0FFh            ; reset
        call mcmd
        mov ah, 3Fh             ; UART mode
        call mcmd
        jc .no
        mov ax, 00C0h           ; channel 1: piano
        call mbyte
        mov al, ah
        call mbyte
        mov si, m_note
        mov cx, 4
.n:     mov al, 90h
        call mbyte
        lodsb
        mov bl, al
        call mbyte
        mov al, 100
        call mbyte
        call rest
        mov al, 90h             ; the same note at volume 0: off
        call mbyte
        mov al, bl
        call mbyte
        xor al, al
        call mbyte
        loop .n
        mov ah, 0FFh
        call mcmd
        ret
.no:    mov dx, m_nom
        jmp print
m_note: db 60, 64, 67, 72
mcmd:   push cx                 ; command ah; carry = no answer FEh
        push dx
        mov dx, 331h
        xor cx, cx
.w:     in al, dx
        test al, 40h
        jz .send
        loop .w
        jmp .bad
.send:  mov al, ah
        out dx, al
        xor cx, cx
.r:     in al, dx
        test al, 80h
        jz .got
        loop .r
.bad:   stc
        jmp .out
.got:   dec dx
        in al, dx
        clc
        cmp al, 0FEh
        jne .bad
.out:   pop dx
        pop cx
        ret
mbyte:  push ax
        push cx
        push dx
        mov ah, al
        mov dx, 331h
        xor cx, cx
.w:     in al, dx
        test al, 40h
        jz .s
        loop .w
.s:     dec dx
        mov al, ah
        out dx, al
        pop dx
        pop cx
        pop ax
        ret

; ---- MIDI: MPU-401 in its intelligent mode.  Nothing here looks at the port while it plays:
; without the interrupt there is no note.
intel:  mov dx, m_i
        call print
        mov word [ev], i_tune
        mov word [irqs], 0
        mov byte [over], 0
        mov ah, 0FFh            ; reset, with the interrupt still off
        call mcmd
        mov ah, 0FFh            ; one that was in UART mode does not answer the first
        call mcmd
        jnc .is
        mov dx, m_nom
        jmp print
.is:    push es
        mov ax, 350Ah           ; IRQ 2; an AT sends IRQ 9 here too
        int 21h
        mov [oldi], bx
        mov [oldi+2], es
        pop es
        mov ax, 250Ah
        mov dx, i_irq
        int 21h
        in al, 21h
        mov [mask1], al
        and al, 0FBh
        out 21h, al
        mov ah, 0ECh            ; tracks in use: the first
        call icmd
        mov al, 1
        call mbyte
        mov ah, 0B8h            ; counters to 0
        call icmd
        mov ah, 0Ah             ; play: from here on the card asks
        call icmd
        xor ah, ah
        int 1Ah
        mov bx, dx
.w:     cmp byte [over], 1
        je .done
        xor ah, ah
        int 1Ah
        sub dx, bx
        cmp dx, 90              ; 5 s; the tune takes 2.5
        jb .w
.done:  mov ah, 05h             ; stop
        call icmd
        in al, 21h
        mov ah, [mask1]
        and ah, 4
        or al, ah
        out 21h, al
        push ds
        lds dx, [oldi]
        mov ax, 250Ah
        int 21h
        pop ds
        mov ah, 0FFh
        call mcmd
        mov dx, m_iok
        cmp byte [over], 1
        je .say
        mov dx, m_ibad
.say:   call print
        mov ax, [irqs]
        call num
        mov dx, m_nl
        jmp print
; a command; its answer comes with an interrupt
icmd:   push cx
        push dx
        push bx
        mov byte [ack], 0
        mov dx, 331h
        xor cx, cx
.r:     in al, dx
        test al, 40h
        jz .s
        loop .r
.s:     mov al, ah
        out dx, al
        xor ah, ah
        int 1Ah
        mov bx, dx
.a:     cmp byte [ack], 0
        jne .o
        xor ah, ah
        int 1Ah
        sub dx, bx
        cmp dx, 4
        jb .a
.o:     pop bx
        pop dx
        pop cx
        ret
i_irq:  push ax
        push cx
        push dx
        push si
        push ds
        push cs
        pop ds
        inc word [irqs]
        mov dx, 331h
        in al, dx
        test al, 80h
        jnz .e
        dec dx
        in al, dx
        cmp al, 0FEh            ; the answer to a command
        jne .n1
        mov byte [ack], 1
        jmp .e
.n1:    cmp al, 0FCh            ; every track has ended
        jne .n2
        mov byte [over], 1
        jmp .e
.n2:    cmp al, 0F0h            ; the first track wants its next event
        jne .e
        mov si, [ev]
        cld
        lodsb                   ; its bytes
        mov cl, al
        xor ch, ch
.b:     lodsb
        call mbyte
        loop .b
        mov [ev], si
.e:     mov al, 20h
        out 20h, al
        pop ds
        pop si
        pop dx
        pop cx
        pop ax
        iret
; each: how many bytes, when (5 ms steps after the one before), the MIDI bytes
%macro chord 4
        db 4, %1, 90h, %2, 100
        db 4, 0, 90h, %3, 100
        db 4, 0, 90h, %4, 100
        db 4, 110, 90h, %2, 0
        db 4, 0, 90h, %3, 0
        db 4, 0, 90h, %4, 0
%endmacro
i_tune: db 3, 20, 0C0h, 0       ; channel 1: piano
        chord 1, 60, 64, 67     ; C
        chord 1, 60, 65, 69     ; F
        chord 1, 59, 62, 67     ; G
        chord 1, 60, 64, 72     ; C
        db 2, 10, 0FCh          ; the end of the track

; ---- joystick
joy:    mov dx, m_j
        call print
.again: xor bx, bx              ; 4 counters
        mov [cnt], bx
        mov [cnt+2], bx
        mov [cnt+4], bx
        mov [cnt+6], bx
        mov dx, 201h
        mov cx, 4000
        cli
        out dx, al
.count: in al, dx
        mov ah, al
        and al, 0Fh
        jz .done
        shr al, 1
        adc word [cnt], 0
        shr al, 1
        adc word [cnt+2], 0
        shr al, 1
        adc word [cnt+4], 0
        shr al, 1
        adc word [cnt+6], 0
        loop .count
.done:  sti
        mov [btn], ah
        mov dl, 13
        call putc
        mov si, cnt
        mov cx, 4
.show:  lodsw
        cmp ax, 4000
        jb .num
        mov dx, m_none          ; never went to 0
        push si
        call print
        pop si
        jmp .nx
.num:   call num
.nx:    loop .show
        mov dx, m_btn
        call print
        mov bl, [btn]
        mov cl, 4
        shr bl, cl
        mov dl, '1'
        mov cx, 4
.b:     shr bl, 1
        push dx
        jnc .on                 ; 0 = pressed
        mov dl, '-'
.on:    call putc
        pop dx
        inc dl
        loop .b
        call tick
        mov ah, 1
        int 16h
        jz .again
        xor ah, ah
        int 16h
        mov dx, m_nl
        jmp print
tick:   xor ah, ah              ; to the next timer tick: 18 looks a second
        int 1Ah
        mov bx, dx
.w:     xor ah, ah
        int 1Ah
        cmp dx, bx
        je .w
        ret
putc:   push ax
        mov ah, 2
        int 21h
        pop ax
        ret
num:    push bx                 ; ax, 7 wide
        push cx
        push dx
        mov di, 7
        mov bx, 10
        xor cx, cx
.d:     xor dx, dx
        div bx
        push dx
        inc cx
        or ax, ax
        jnz .d
        sub di, cx
.sp:    mov dl, ' '
        call putc
        dec di
        jnz .sp
.o:     pop dx
        add dl, '0'
        call putc
        loop .o
        pop dx
        pop cx
        pop bx
        ret

m_use:  db 'PGPLAY T, C, A, M, I or J (or several: PGPLAY TCJ)',13,10
        db 'T Tandy, C CMS, A AdLib, M MIDI: plays C E G C.',13,10
        db 'I MIDI by interrupt: four chords.  J shows the joystick.',13,10,'$'
m_t:    db 'Tandy at C0h: C E G C',13,10,'$'
m_c:    db 'CMS at 220h: C E G C',13,10,'$'
m_a:    db 'AdLib at 388h: C E G C',13,10,'$'
m_m:    db 'MIDI at 330h: C E G C',13,10,'$'
m_i:    db 'MIDI at 330h by interrupt (IRQ 2/9): four chords, C F G C',13,10,'$'
m_iok:  db '  PASS, interrupts:$'
m_ibad: db '  FAIL: the tune did not get to its end. Interrupts:$'
m_nom:  db '  no MIDI port answers',13,10,'$'
m_j:    db 'Joystick at 201h.  Move both sticks, press A B X Y.  Any key ends it.',13,10
        db '  left X left Y rght X rght Y',13,10,'$'
m_none: db '     --$'
m_btn:  db '   buttons $'
m_nl:   db 13,10,'$'
cnt:    dw 0, 0, 0, 0
btn:    db 0
oldi:   dw 0, 0
ev:     dw 0
irqs:   dw 0
mask1:  db 0
ack:    db 0
over:   db 0
