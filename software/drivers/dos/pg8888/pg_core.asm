; SPDX-License-Identifier: MIT
;
; pg8888, the second CPU core's program: its start, and what C cannot say.
; A flat 32-bit image for address 0; the segments start where it is in memory.
; pg8888.exe fills in the segment descriptors and `mailbox`.

        .586p
STKSZ   equ 16384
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
        extrn core_main_:near, core_crash_:near

_TEXT   segment
        assume cs:_TEXT, ds:DGROUP
        db 'PGAP'
        dd offset DGROUP:image_end      ; 4: memory it needs
        dd offset DGROUP:image_data_end ; 8: what follows is zero
        dd offset begin                 ; 12
        public mailbox_
mailbox_ dd 0                           ; 16: the resident block, as an address of ours
        dd 0, 0, 0
gdt     dd 0, 0                         ; 32
        dd 0, 0                         ; 40: code, 32-bit, 0-4 GB from this image
        dd 0, 0                         ; 48: data

begin:  mov ax, 16
        mov ds, ax
        mov es, ax
        mov fs, ax
        mov gs, ax
        mov ss, ax
        mov esp, offset DGROUP:stk + STKSZ
        cld
        mov edi, offset DGROUP:image_data_end
        mov ecx, offset DGROUP:image_end
        sub ecx, edi
        xor eax, eax
        shr ecx, 2
        rep stosd
        ; an exception ends the program, not the PC
        mov edi, offset DGROUP:idt
        mov edx, offset traps
        mov ecx, 32
@@:     mov eax, edx
        and eax, 0FFFFh
        or eax, 80000h
        mov [edi], eax
        mov eax, edx
        and eax, 0FFFF0000h
        or eax, 8E00h
        mov [edi+4], eax
        add edi, 8
        add edx, 8
        loop @b
        ; the linear address of our tables: the descriptor's base
        movzx eax, word ptr cs:[gdt+8+2]
        mov ebx, dword ptr cs:[gdt+8+4]
        mov edx, ebx
        and ebx, 0FFh
        shl ebx, 16
        and edx, 0FF000000h
        or eax, ebx
        or eax, edx
        lea ebx, [eax + offset DGROUP:idt]
        mov dword ptr [ptr6+2], ebx
        mov word ptr [ptr6], 255
        lidt fword ptr [ptr6]
        push eax
        mov eax, cr0
        and eax, not 0Ch                ; no EM, no TS
        or eax, 22h                     ; MP, NE
        mov cr0, eax
        mov eax, 1
        cpuid
        test edx, 4000000h              ; SSE2
        jz short @f
        db 0Fh, 20h, 0E0h               ; mov eax, cr4
        or eax, 200h                    ; OSFXSR
        db 0Fh, 22h, 0E0h
        mov dword ptr [has_sse2_], 1
@@:     fninit
        pop eax
        call core_main_                 ; (where we are)
stop:   cli
        hlt
        jmp short stop

        align 8
traps   label near
n       = 0
        rept 32
        push n                          ; 2 bytes, as the jump may take 5
        jmp near ptr trap
        align 8
n       = n + 1
        endm
; the stack: number, then what the CPU pushed (an error code first for some)
trap:   pop eax
        mov edx, [esp]
        cmp eax, 8
        je short err
        cmp eax, 10
        jb short noerr
        cmp eax, 14
        ja short noerr
err:    mov edx, [esp+4]
noerr:  call core_crash_                ; (number, EIP)
        jmp short stop

        public vread16_
; (EAX = to, EDX = from, EBX = bytes): from is a multiple of 16, and so is the number
vread16_:
        push ecx
        mov ecx, ebx
        shr ecx, 4
        jz short v2
v1:     db 66h, 0Fh, 6Fh, 02h           ; movdqa xmm0, [edx]
        db 0F3h, 0Fh, 7Fh, 00h          ; movdqu [eax], xmm0
        add eax, 16
        add edx, 16
        dec ecx
        jnz short v1
v2:     pop ecx
        ret
_TEXT   ends

_DATA   segment
        public has_sse2_
        align 4
has_sse2_ dd 0
ptr6    dw 0, 0, 0, 0
_DATA   ends
_BSS    segment
image_data_end label dword
idt     db 256 dup (?)
_BSS    ends
STACK   segment
stk     db STKSZ dup (?)
STACK   ends
ZEND    segment
image_end label byte
ZEND    ends
        end begin
