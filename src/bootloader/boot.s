# Загрузочная заглушка TerminusOS (higher-half kernel)
#
# stage2.asm копирует сегменты ядра по p_paddr и вызывает e_entry при ВЫКЛЮЧЕННОМ
# страничном режиме (eax=0x2BADB002, ebx=физ. адрес MultibootInfo).
# Здесь строим временные таблицы страниц (первые 64 МБ RAM отображаются дважды:
# на 0x00000000 и на 0xC0000000), включаем пейджинг и прыгаем в верхнюю половину.
# Настоящие таблицы потом строит vmm_init().
.intel_syntax noprefix

.set KERNEL_VMA, 0xC0000000

# ---------------- Multiboot Header (нужен только если грузить через GRUB) ----------------
.section .multiboot, "a"
.align 4
.long 0x1BADB002
.long 0x00000004
.long -(0x1BADB002 + 0x00000004)
.long 0, 0, 0, 0, 0
.long 0
.long 640
.long 480
.long 32

# ---------------- Код, выполняемый по физическим адресам ----------------
.section .boot.text, "ax"
.global _start
_start:
    cli

    # 16 таблиц страниц = 16384 PTE: phys = i*4096, флаги P|RW
    mov edi, offset boot_pt
    mov eax, 3
    mov ecx, 16384
1:
    mov [edi], eax
    add eax, 4096
    add edi, 4
    dec ecx
    jnz 1b

    # PDE[0..15] (identity) и PDE[768..783] (higher half) -> одни и те же таблицы
    mov edi, offset boot_pd
    mov eax, offset boot_pt
    or  eax, 3
    mov ecx, 16
2:
    mov [edi], eax
    mov [edi + 0xC00], eax
    add eax, 4096
    add edi, 4
    dec ecx
    jnz 2b

    mov eax, offset boot_pd
    mov cr3, eax
    mov eax, cr0
    or  eax, 0x80000000        # CR0.PG
    mov cr0, eax

    mov eax, offset _start_high
    jmp eax

# ---------------- Временные таблицы страниц (внутри boot-сегмента, зануляются stage2) ----------------
.section .boot.bss, "aw", @nobits
.balign 4096
boot_pd:
    .skip 4096
boot_pt:
    .skip 65536

# ---------------- Дальше всё работает по виртуальным адресам 0xC0000000+ ----------------
.section .text
.global _start_high
_start_high:
    mov esp, offset kstack_top
    xor ebp, ebp
    add ebx, KERNEL_VMA        # MultibootInfo -> виртуальный адрес
    push ebx
    call kmain
3:
    cli
    hlt
    jmp 3b

.section .bss
.balign 16
.global kstack_bottom
kstack_bottom:
    .skip 131072               # 128 КБ стек ядра
.global kstack_top
kstack_top:
