; SPDX-License-Identifier: MIT
;
; gus8888, the 32-bit part's way in from the DPMI host.  Each stub copies the
; host's frame to a stack of ours, calls C with a pointer to the copy, and
; copies it back.  Entries nest (the game's interrupt handler runs inside our
; timer interrupt and uses the card): each takes the next stack.
; Interrupts are off in all of them.

        .386
STKSZ   equ 16384
NSTK    equ 8

_TEXT   segment para public use32 'CODE'
_TEXT   ends
CONST   segment dword public use32 'DATA'
CONST   ends
CONST2  segment dword public use32 'DATA'
CONST2  ends
_DATA   segment dword public use32 'DATA'
_DATA   ends
_BSS    segment dword public use32 'BSS'
_BSS    ends
STACK   segment para stack use32 'STACK'
STACK   ends
ZEND    segment para public use32 'STACK'
ZEND    ends
DGROUP  group CONST, CONST2, _DATA, _BSS, STACK, ZEND

        extrn   pm_main_:near, pm_port_:near, pm_cli_:near, pm_timer_:near, pm_wire_:near, pm_rmport_:near

_TEXT   segment
        assume cs:_TEXT, ds:DGROUP
header  db 'G8PM'
        dd offset DGROUP:image_end       ; memory it needs
        dd offset begin
dsel    dw 0                            ; our data selector

begin:  mov ss, dx                      ; EAX = low memory, EBX = our base, CX = flat selector
        mov esp, offset DGROUP:mainstk + STKSZ
        mov word ptr ds:dsel, dx
        mov dword ptr [stk_next], offset DGROUP:stacks + STKSZ * NSTK
        mov [seldata], dx
        mov dx, cs
        mov [selcode], dx
        mov edx, ebx
        movzx ebx, cx
        call pm_main_                   ; (low, base, selflat); the program's exit code
        mov ah, 4Ch
        int 21h

; frame of n dwords at SS:ESP -> a copy on the next stack; EBX = old ESP,
; DX = old SS, ESP = the copy
enter_  macro n
        local  go
        mov ebx, esp
        mov edx, ss
        mov ax, cs:dsel
        mov ds, ax
        mov es, ax
        cld
        mov esi, ebx
        mov ecx, [stk_next]
        sub dword ptr [stk_next], STKSZ
        mov ss, ax
        mov esp, ecx
        push edx
        push ebx
        sub esp, n * 4
        mov edi, esp
        mov ds, dx
        mov ecx, n
        rep movsd
        mov ds, ax
        mov eax, esp
        endm

leave_  macro n
        mov esi, esp
        les edi, fword ptr [esp + n * 4]
        mov ecx, n
        cld
        rep movsd
        add dword ptr [stk_next], STKSZ
        lss esp, fword ptr [esp + n * 4]
        endm

save_   macro
        pushad
        push ds
        push es
        push fs
        push gs
        endm
rest_   macro
        pop gs
        pop fs
        pop es
        pop ds
        popad
        endm

        public  trap_in_, trap_out_, cli_, int_rtc_, int_wire_, rm_port_
; HDPMI calls these as exception handlers for a caught IN or OUT
trap_in_:
        save_
        enter_ 20
        xor edx, edx
        call pm_port_                   ; (frame, out)
        leave_ 20
        rest_
        retf
trap_out_:
        save_
        enter_ 20
        mov edx, 1
        call pm_port_
        leave_ 20
        rest_
        retf

; HDPMI after a CLI, on the program's own stack; an IRETD goes on.  Some of
; them stand for a POPFD (gus8888.c): the flags to pop are behind the frame
; and become the flags in it.
cli_:   save_
        enter_ 15
        call pm_cli_                    ; (frame): 1 = a POPFD, 2 = a POPF
        mov ebp, eax
        leave_ 15
        test ebp, ebp
        jnz short ispop
        rest_
        iretd
ispop:  cmp ebp, 1
        je  short pop32
        rest_                           ; EIP, CS, EFL, 16 bits of flags
        push eax
        movzx eax, word ptr [esp+16]
        mov [esp+14], eax               ; two bytes less to pop
        mov eax, [esp+8]
        mov [esp+10], eax               ; CS
        mov eax, [esp+4]
        mov [esp+6], eax                ; EIP
        test word ptr [esp+14], 200h
        pop eax
        lea esp, [esp+2]
        jz short @f
        sti
@@:     iretd
pop32:  rest_
        push eax
        mov eax, [esp+8]
        mov [esp+12], eax               ; CS
        mov eax, [esp+4]
        mov [esp+8], eax                ; EIP
        test word ptr [esp+16], 200h
        pop eax
        lea esp, [esp+4]
        jz short @f
        sti                             ; HDPMI32i does it for us, the IRETD would not
@@:     iretd

; INT 70h
int_rtc_:
        save_
        enter_ 15
        call pm_timer_                  ; (frame)
        leave_ 15
        rest_
        iretd

; the card's own interrupt
int_wire_:
        save_
        enter_ 15
        call pm_wire_                   ; (frame)
        leave_ 15
        rest_
        iretd

; the real-mode callback behind QPI: DS:ESI = the caller's SS:SP, ES:EDI = its
; registers
rm_port_:
        save_
        mov ebx, esp
        mov edx, ss
        mov eax, dword ptr [esi]        ; the far return address on its stack
        push es
        pop fs
        mov cx, cs:dsel
        mov ds, cx
        mov ebp, [stk_next]
        sub dword ptr [stk_next], STKSZ
        mov ss, cx
        mov esp, ebp
        push edx
        push ebx
        mov es, cx
        sub esp, 52
        mov ebx, edi
        mov edi, esp
        mov esi, ebx
        push eax
        mov ax, fs
        mov ds, ax
        mov ecx, 12
        cld
        rep movsd
        movsw
        mov ds, word ptr cs:dsel
        pop edx
        mov eax, esp
        push fs
        push ebx
        call pm_rmport_                 ; (regs, return address)
        pop edi
        pop es
        mov esi, esp
        mov ecx, 12
        cld
        rep movsd
        movsw
        add dword ptr [stk_next], STKSZ
        lss esp, fword ptr [esp + 52]
        rest_
        iretd

; call an interrupt handler: the one the host has for it now
        public  call_vector_
call_vector_:                           ; (EAX = offset, EDX = selector)
        pushad
        push ds
        push es
        push fs
        push gs
        mov dword ptr [vec], eax
        mov word ptr [vec+4], dx
        pushfd
        call fword ptr [vec]
        cli                             ; its IRETD left interrupts as they were (IOPL 0)
        cld
        pop gs
        pop fs
        pop es
        pop ds
        popad
        ret

; the DPMI host's vendor entry: EAX = regs {eax, ebx, ecx, edx, esi, edi}
        public  hdpmi_call_
hdpmi_call_:
        pushad
        mov ebp, eax
        mov eax, [ebp]
        mov ebx, [ebp+4]
        mov ecx, [ebp+8]
        mov edx, [ebp+12]
        mov esi, [ebp+16]
        mov edi, [ebp+20]
        push ebp
        call fword ptr [_hdpmi_entry]
        pop ebp
        mov [ebp], eax
        setc byte ptr [ebp+24]
        popad
        ret

; the upload's own thread of control: EAX = where to save our ESP, EDX = its ESP
        public  co_switch_
co_switch_:
        pushad
        mov [eax], esp
        mov esp, edx
        popad
        ret

; for good: EAX = raw switch offset, EDX = its selector, EBX = real-mode
; CS:IP, ECX = real-mode SS:SP
        public  leave_pm_
leave_pm_:
        mov dword ptr [vec], eax
        mov word ptr [vec+4], dx
        movzx edi, bx                   ; IP
        shr ebx, 16
        mov esi, ebx                    ; CS
        movzx ebx, cx                   ; SP
        shr ecx, 16
        mov edx, ecx                    ; SS
        mov eax, esi                    ; DS
        mov ecx, esi                    ; ES
        jmp fword ptr [vec]
_TEXT   ends

_DATA   segment
        public  _selcode, _seldata, _hdpmi_entry
stk_next dd 0
vec     dd 0, 0
_selcode label word
selcode dw 0
_seldata label word
seldata dw 0
_hdpmi_entry dd 0, 0
_DATA   ends

STACK   segment
mainstk db STKSZ dup (?)
STACK   ends
_BSS    segment
stacks  db STKSZ * NSTK dup (?)
_BSS    ends
ZEND    segment
image_end label byte
ZEND    ends
        end begin
