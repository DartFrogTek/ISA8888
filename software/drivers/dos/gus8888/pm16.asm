; SPDX-License-Identifier: MIT
;
; For the tests: a small-model program goes on as a 16-bit protected-mode one,
; the way a game with a 16-bit DOS extender does (HDPMI16I must be loaded).
; C side: pm16.h.

        .386
_TEXT   segment word public use16 'CODE'
_TEXT   ends
_DATA   segment word public use16 'DATA'
_DATA   ends
DGROUP  group _DATA

        extrn   _pm16_body:word

_TEXT   segment
        assume  cs:_TEXT, ds:DGROUP
dsel    dw DGROUP                       ; a selector later

; for the C library's own (delay), which would load the real-mode segment
        public  __GETDS
__GETDS proc near
        push ax
        mov  ax, cs:[dsel]
        mov  ds, ax
        pop  ax
        ret
__GETDS endp

        public  pm16_enter_
pm16_enter_:                            ; 0 = in protected mode now
        push bx
        push cx
        push dx
        push si
        push di
        push bp
        push es
        mov  ax, 1687h
        int  2Fh
        or   ax, ax
        jnz  short no
        mov  word ptr [entry], di
        mov  word ptr [entry+2], es
        or   si, si
        jz   short nomem
        mov  bx, si
        mov  ah, 48h
        int  21h
        jc   short no
        mov  es, ax
nomem:  xor  ax, ax                     ; a 16-bit program
        call dword ptr [entry]
        jc   short no
        mov  ax, 0Ah                    ; this segment, to write to
        mov  bx, cs
        int  31h
        jc   short no
        mov  es, ax
        mov  es:[dsel], ds
        xor  ax, ax
        jmp  short done
no:     mov  ax, 1
done:   pop  cx                         ; ES is no real-mode segment any more
        push ds
        pop  es
        pop  bp
        pop  di
        pop  si
        pop  dx
        pop  cx
        pop  bx
        ret

; an interrupt handler that calls pm16_body
        public  pm16_isr_
pm16_isr_:
        pushad
        push ds
        push es
        push fs
        push gs
        mov  ax, cs:[dsel]
        mov  ds, ax
        mov  es, ax
        cld
        call [_pm16_body]
        pop  gs
        pop  fs
        pop  es
        pop  ds
        popad
        iret

; PUSHF, CLI, POPF as in a game's sound code: 1 = the interrupts came back
        public  pm16_popf_
pm16_popf_:
        push cx
        pushf
        cli
        mov  cx, 10
@@:     loop @b
        popf
        pop  cx
        mov  ax, 900h                   ; interrupts off; AL = as they were
        int  31h
        push ax
        mov  ah, 9
        int  31h
        pop  ax
        and  ax, 1
        ret
_TEXT   ends

_DATA   segment
entry   dd 0
_DATA   ends
        end
