; SPDX-License-Identifier: MIT
;
; pg8888, what stays in low DOS memory.  pg8888.exe copies this segment to a
; block of its own, so it starts at offset 0 there, too.  It begins with the
; numbers that both CPU cores use (pg_mail.h).
;
;   INT 70h  the clock chip, 1024 times a second: holds the program still for
;            some hundred microseconds when the second core reads VGA registers
;   INT 10h  notes VESA modes, and that a mode is being set
;   INT 15h  hides the second core's memory from programs that ask the BIOS
;   INT 2Fh  says that this is loaded

        .586p

RES     segment para public use16 'RES'
        assume cs:RES, ds:nothing, es:nothing
        public  res_start_, res_end_, res_idle_, res_70_, res_10_, res_15_, res_2f_
        public  res_old70_, res_old10_, res_old15_, res_old2f_, res_limit_

res_start_ label byte
id      db 'PG8888 1'
want    db 0                            ; 8
parked  db 0
busy    db 0
off     db 0
state   db 0
why     db 0
taken   db 0
sibling db 0
vesa    dw 0                            ; 16
v_pitch dw 0
v_w     dw 0
v_h     dw 0
v_bpp   db 0
dacbits db 6
v_attr  dw 0
v_phys  dd 0
v_start dd 0                            ; 32
ticks   dd 0
us_mult dd 0
hold    dd 0
        db 256-48 dup (0)

res_old70_ dd 0
res_old10_ dd 0
res_old15_ dd 0
res_old2f_ dd 0
res_limit_ dd 0                         ; the second core's memory starts here, 0: DOS has it from XMS

; cores that are not needed stay here
res_idle_:
        cli
        hlt
        jmp short res_idle_

; ---- the clock chip ----
rtc_on: pushf                           ; destroys AL, AH
        cli
        mov al, 8Ah
        out 70h, al
        in al, 71h
        and al, 0F0h
        or al, 6                        ; 1024 a second
        mov ah, al
        mov al, 8Ah
        out 70h, al
        mov al, ah
        out 71h, al
        mov al, 8Bh
        out 70h, al
        in al, 71h
        or al, 40h
        mov ah, al
        mov al, 8Bh
        out 70h, al
        mov al, ah
        out 71h, al
        mov al, 0Ch
        out 70h, al
        in al, 71h
        in al, 0A1h
        and al, 0FEh
        out 0A1h, al
        in al, 21h
        and al, 0FBh
        out 21h, al
        popf
        ret
        public res_rtc_
res_rtc_:                               ; far, for pg8888.exe
        push ax
        call rtc_on
        pop ax
        retf

res_70_:
        push ds
        push ax
        xor ax, ax
        mov ds, ax
        test byte ptr ds:[4A0h], 1      ; the BIOS waits with it
        pop ax
        pop ds
        jz short mine
        jmp dword ptr cs:[res_old70_]
mine:   push eax
        push ecx
        push edx
        mov al, 0Ch
        out 70h, al
        in al, 71h
        inc cs:[ticks]
        cmp cs:[want], 0
        je eoi
        rdtsc
        mov ecx, eax
        mov cs:[parked], 1
again:  db 0F3h, 90h                    ; PAUSE
        cmp cs:[want], 0
        je short go_on
        rdtsc
        sub eax, ecx
        cmp eax, cs:[hold]
        jb short again
go_on:  mov cs:[parked], 0
eoi:    mov al, 60h
        out 0A0h, al
        mov al, 62h
        out 20h, al
        pop edx
        pop ecx
        pop eax
        iret

; ---- video modes ----
res_10_:
        cmp ah, 0
        je setmode
        cmp ax, 4F02h
        je setvesa
        cmp ax, 4F07h
        je dstart
        cmp ax, 4F08h
        je dac
        jmp dword ptr cs:[res_old10_]

setmode:
        mov cs:[busy], 1
        pushf
        call dword ptr cs:[res_old10_]
        mov cs:[vesa], 0
        mov cs:[dacbits], 6
        jmp setdone

setvesa:
        mov cs:[busy], 1
        pushf
        call dword ptr cs:[res_old10_]
        cmp ax, 4Fh
        jne setdone
        mov cs:[dacbits], 6
        mov cs:[v_start], 0
        mov cs:[vesa], 0
        push cx
        mov cx, bx
        and cx, 3FFFh
        test cx, 3F00h
        jz short oldm                   ; an old mode by its new name
        push es
        push di
        push ax
        push cs
        pop es
        mov di, offset vinfo
        mov ax, 4F01h
        pushf
        call dword ptr cs:[res_old10_]
        cmp ax, 4Fh
        mov ax, 0
        jne short noinfo
        mov ax, word ptr cs:[vinfo]
        mov cs:[v_attr], ax
        mov ax, word ptr cs:[vinfo+10h]
        mov cs:[v_pitch], ax
        mov ax, word ptr cs:[vinfo+12h]
        mov cs:[v_w], ax
        mov ax, word ptr cs:[vinfo+14h]
        mov cs:[v_h], ax
        mov al, cs:[vinfo+19h]
        mov cs:[v_bpp], al
        push eax
        mov eax, dword ptr cs:[vinfo+28h]
        mov cs:[v_phys], eax
        pop eax
noinfo: mov cs:[vesa], cx
        pop ax
        pop di
        pop es
oldm:   pop cx
setdone:
        push ax
        call rtc_on
        pop ax
        mov cs:[busy], 0
        iret

dstart: pushf
        call dword ptr cs:[res_old10_]
        cmp ax, 4Fh
        jne st2
        test bl, 7Fh
        jnz short st2
        push eax
        push ecx
        push edx
        movzx eax, cs:[v_pitch]
        movzx edx, dx
        imul eax, edx
        movzx ecx, cx
        add eax, ecx
        mov cs:[v_start], eax
        pop edx
        pop ecx
        pop eax
st2:    iret

dac:    pushf
        call dword ptr cs:[res_old10_]
        cmp ax, 4Fh
        jne st2
        mov cs:[dacbits], bh
        iret

; ---- how much memory there is ----
res_15_:
        cmp cs:[res_limit_], 0
        je short pass15
        cmp ah, 88h
        je short m88
        cmp ax, 0E801h
        je me801
        cmp ax, 0E820h
        je me820
pass15: jmp dword ptr cs:[res_old15_]

flags_  macro                           ; the caller gets the flags as they are now
        push bp
        mov bp, sp
        push ax
        lahf
        mov al, ah
        and al, 0D5h
        and byte ptr [bp+6], 2Ah
        or  [bp+6], al
        pop ax
        pop bp
        endm

m88:    pushf
        call dword ptr cs:[res_old15_]
        jc ret15
        push eax
        push ebx
        movzx eax, ax
        mov ebx, cs:[res_limit_]
        sub ebx, 100000h
        shr ebx, 10
        cmp eax, ebx
        pop ebx
        pop eax
        jbe ok15
        push ebx
        mov ebx, cs:[res_limit_]
        sub ebx, 100000h
        shr ebx, 10
        mov ax, bx
        pop ebx
ok15:   clc
ret15:  flags_
        iret

me801:  pushf
        call dword ptr cs:[res_old15_]
        jc ret15
        push eax
        mov eax, cs:[res_limit_]
        sub eax, 1000000h
        jnc short @f
        xor eax, eax
@@:     shr eax, 16
        cmp bx, ax
        jbe short @f
        mov bx, ax
@@:     cmp dx, ax
        jbe short @f
        mov dx, ax
@@:     pop eax
        jmp ok15

me820:  pushf
        call dword ptr cs:[res_old15_]
        jc ret15
        cmp dword ptr es:[di+16], 1
        jne ok15
        cmp dword ptr es:[di+4], 0
        jne ok15
        push eax
        mov eax, cs:[res_limit_]
        sub eax, es:[di]
        jbe short e2
        cmp dword ptr es:[di+12], 0
        jne short e1
        cmp es:[di+8], eax
        jbe short e2
e1:     mov es:[di+8], eax
        mov dword ptr es:[di+12], 0
e2:     pop eax
        jmp ok15

; ---- are you there? ----
res_2f_:
        cmp ax, 0D889h
        jne short pass2f
        mov ax, 5047h
        push cs
        pop es
        iret
pass2f: jmp dword ptr cs:[res_old2f_]

        align 4
vinfo   db 256 dup (0)
        align 16
res_end_ label byte
RES     ends

; ---- the start of the second core, in a 4 KB page of its own for a moment ----
TRAM    segment para public use16 'RES'
        assume cs:TRAM, ds:TRAM, es:nothing
        public  tram_start_, tram_end_, tram_mail_, tram_idle_, tram_gdtr_, tram_entry_
tram_start_ label byte
        cli
        cld
        jmp short t1
        align 4
tram_mail_ dw 0                         ; segment of the resident block
tram_idle_ dw 0, 0
tram_gdtr_ dw 31
        dd 0
tram_entry_ dd 0
        dw 8
t1:     mov ax, cs
        mov ds, ax
        mov es, [tram_mail_]
        xor esi, esi                    ; threads in a core, as a shift
        xor eax, eax
        cpuid
        cmp eax, 0Bh
        jb short t2
        mov eax, 0Bh
        xor ecx, ecx
        cpuid
        or ebx, ebx
        jz short t2
        and eax, 31
        mov esi, eax
t2:     mov eax, 1
        cpuid
        shr ebx, 24
        mov edi, ebx                    ; our number
        cmp byte ptr es:[15], 0
        jne short t3
        mov ecx, esi
        mov eax, es:[52]                ; the first core's number
        shr eax, cl
        shr ebx, cl
        cmp eax, ebx
        je short tidle
t3:     mov al, 1
        xchg es:[14], al
        or al, al
        jnz short tidle
        mov es:[60], edi
        db 66h                          ; else only 24 bits of the address
        lgdt fword ptr [tram_gdtr_]
        mov eax, cr0
        and eax, 9FFFFFFFh              ; caches on
        or al, 1
        wbinvd
        mov cr0, eax
        jmp fword ptr [tram_entry_]
tidle:  jmp dword ptr [tram_idle_]
tram_end_ label byte
TRAM    ends

; ---- memory above 1 MB, for pg8888.exe while it loads ----
HIGH_M  segment para public use16 'CODE'
        assume cs:HIGH_M, ds:nothing, es:nothing
        public  flat_put_, flat_get_, flat_put32_, flat_get32_, bios_e820_
gdt     dw 23
        dd 0
        dw 0
        dw 0FFFFh, 0, 9300h, 0
        dw 0FFFFh, 0, 9300h, 0CFh       ; 0-4 GB, data

; FS and GS from 0 with no limit; interrupts off
flat_fs: push eax
        push ebx
        xor eax, eax
        mov ax, cs
        shl eax, 4
        add eax, offset gdt
        mov cs:dword ptr [gdt+2], eax
        lgdt fword ptr cs:[gdt]
        mov eax, cr0
        or al, 1
        mov cr0, eax
        jmp short @f
@@:     mov bx, 16
        mov fs, bx
        and al, 0FEh
        mov cr0, eax
        jmp short @f
@@:     xor bx, bx
        mov fs, bx
        pop ebx
        pop eax
        ret
; void far flat_put(u32 to, const void far *from, u16 n): DX:AX, CX:BX, SI
flat_put_:
        pushf
        push ds
        push edi
        push ecx
        push si
        cli
        call flat_fs
        mov di, dx
        shl edi, 16
        mov di, ax
        mov ds, cx
        mov cx, si
        mov si, bx
        jcxz short fp2
fp1:    mov al, [si]
        inc si
        mov fs:[edi], al
        inc edi
        dec cx
        jnz short fp1
fp2:    pop si
        pop ecx
        pop edi
        pop ds
        popf
        retf
; void far flat_get(u32 from, void far *to, u16 n)
flat_get_:
        pushf
        push ds
        push edi
        push ecx
        push si
        cli
        call flat_fs
        mov di, dx
        shl edi, 16
        mov di, ax
        mov ds, cx
        mov cx, si
        mov si, bx
        jcxz short fp2
fg1:    mov al, fs:[edi]
        inc edi
        mov [si], al
        inc si
        dec cx
        jnz short fg1
        jmp short fp2
; void far flat_put32(u32 to, u32 value): DX:AX, CX:BX
flat_put32_:
        pushf
        push edi
        cli
        call flat_fs
        mov di, dx
        shl edi, 16
        mov di, ax
        push cx
        push bx
        pop eax
        mov fs:[edi], eax
        pop edi
        popf
        retf
; u32 far flat_get32(u32 from)
flat_get32_:
        pushf
        push edi
        cli
        call flat_fs
        mov di, dx
        shl edi, 16
        mov di, ax
        mov eax, fs:[edi]
        mov edx, eax
        shr edx, 16
        pop edi
        popf
        retf
; int far bios_e820(u32 far *next, void far *entry): DX:AX, CX:BX.  0 = no more
bios_e820_:
        push ds
        push es
        push esi
        push edi
        push ebp
        push eax
        mov ds, dx
        mov si, ax
        mov es, cx
        movzx edi, bx
        mov eax, 0E820h
        mov ebx, [si]
        mov ecx, 20
        mov edx, 534D4150h
        push ds
        push si
        stc
        int 15h
        pop si
        pop ds
        jc short be0
        cmp eax, 534D4150h
        jne short be0
        mov [si], ebx
        pop eax
        mov ax, 1
        jmp short be1
be0:    pop eax
        xor ax, ax
be1:    pop ebp
        pop edi
        pop esi
        pop es
        pop ds
        retf
HIGH_M  ends
        end
