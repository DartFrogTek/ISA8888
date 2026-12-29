; SPDX-License-Identifier: MIT
;
; gus16.exe, the ways in from the DPMI host for 16-bit programs (HDPMI16i),
; and the way out.  Each stub saves the registers, goes to a stack of ours and
; calls C with a far pointer to what it saved.  Entries nest: each takes the
; next stack.  Interrupts are off in all of them.

        .386
STKSZ   equ 640
NSTK    equ 6

_TEXT   segment word public use16 'CODE'
_TEXT   ends
_DATA   segment word public use16 'DATA'
_DATA   ends
_BSS    segment word public use16 'BSS'
_BSS    ends
DGROUP  group _DATA, _BSS

        extrn   pm_port_:near, pm_cli_:near

_TEXT   segment
        assume  cs:_TEXT, ds:DGROUP

        public  _code_dsel
_code_dsel dw 0                         ; our data selector; written before the switch back, by an alias

save_   macro
        pushad
        push ds
        push es
        push fs
        push gs
        mov  bp, sp
        mov  dx, ss
        mov  ax, cs:[_code_dsel]
        mov  ds, ax
        mov  es, ax
        mov  cx, [stk_next]
        sub  word ptr [stk_next], STKSZ
        mov  ss, ax
        mov  sp, cx
        push dx
        push bp
        mov  ax, bp                     ; DX:AX = the frame
        cld
        endm
rest_   macro
        pop  bp
        pop  dx
        add  word ptr [stk_next], STKSZ
        mov  ss, dx
        mov  sp, bp
        pop  gs
        pop  fs
        pop  es
        pop  ds
        endm

        public  trap_in_, trap_out_, cli_stub_
; the host calls these as exception handlers for a caught IN or OUT
trap_in_:
        save_
        xor  bx, bx
        call pm_port_                   ; (frame, out)
        rest_
        popad
        retf
trap_out_:
        save_
        mov  bx, 1
        call pm_port_
        rest_
        popad
        retf

; the host after a CLI, on the program's own stack; an IRET goes on.  Some of
; them stand for a POPF (gus16.c): the flags to pop are behind the frame.
cli_stub_:
        save_
        call pm_cli_                    ; (frame): 1 = a POPF, 2 = a POPFD
        mov  bx, ax
        rest_
        cmp  bx, 1
        je   short pop16
        ja   short pop32
        popad
        iret
pop16:  popad                           ; IP, CS, FL, 16 bits of flags
        push bp
        mov  bp, sp
        push ax
        mov  ax, [bp+4]
        mov  [bp+6], ax                 ; CS
        mov  ax, [bp+2]
        mov  [bp+4], ax                 ; IP
        test word ptr [bp+8], 200h
        pop  ax
        pop  bp
        lea  esp, [esp+2]
        jz   short @f
        sti                             ; with I/O privilege 0 the IRET would not
@@:     iret
pop32:  popad                           ; IP, CS, FL, 32 bits of flags
        push bp
        mov  bp, sp
        push ax
        mov  ax, [bp+8]
        mov  [bp+10], ax                ; the low half
        mov  ax, [bp+4]
        mov  [bp+8], ax
        mov  ax, [bp+2]
        mov  [bp+6], ax
        test word ptr [bp+10], 200h
        pop  ax
        pop  bp
        lea  esp, [esp+4]
        jz   short @f
        sti
@@:     iret

; far *entry, AX = 0: into protected mode as a 16-bit program; AX = 0 or an error
        public  enter_pm_
enter_pm_:                              ; (AX = offset of the far pointer, DX = segment for the host)
        push bx
        push cx
        push si
        push di
        push bp
        push es
        mov  bx, ax
        mov  es, dx
        xor  ax, ax
        call dword ptr [bx]
        sbb  ax, ax
        pop  cx                         ; not a selector any more
        push ds
        pop  es
        pop  bp
        pop  di
        pop  si
        pop  cx
        pop  bx
        ret

; for good: SI:DI = the host's switch, CX = our real-mode data segment,
; DX = our real-mode code segment, BX = paragraphs to keep
        public  leave_pm_
leave_pm_:                              ; (AX = &{offset, selector}, DX = code, BX = paragraphs, CX = data)
        mov  bp, ax
        mov  [paras], bx
        mov  si, dx                     ; CS
        mov  di, offset keep            ; IP
        mov  ax, cx                     ; DS
        mov  dx, cx                     ; SS
        mov  bx, offset DGROUP:stacks + STKSZ
        jmp  dword ptr ds:[bp]          ; CX = ES
keep:   mov  dx, [paras]
        mov  ax, 3100h
        int  21h

        public  real_cs_
real_cs_:
        mov  ax, cs
        ret
_TEXT   ends

_DATA   segment
stk_next dw offset DGROUP:stacks + STKSZ * NSTK
paras   dw 0
_DATA   ends

_BSS    segment
stacks  db STKSZ * NSTK dup (?)
_BSS    ends
        end
