# src/interrupts_asm.s
.section .text
.code32

# ********************************************************
# *********** Объявления глобальных символов ************
# ********************************************************
.global idt_flush
.extern trap_dispatch

# IDT FLUSH (загрузка регистра IDTR)
.type idt_flush, @function
idt_flush:
    mov 4(%esp), %eax
    lidtl (%eax)
    ret

# GDT FLUSH (загрузка регистра GDTR + перезагрузка сегментных регистров)
# Селекторы 0x08/0x10 те же, что уже стоят — поэтому это "невидимая" замена
# GDT загрузчика на нашу собственную (расширенную под TLS), а не смена
# текущих сегментов на что-то другое.
.global gdt_flush
.type gdt_flush, @function
gdt_flush:
    mov 4(%esp), %eax
    lgdt (%eax)
    mov $0x10, %ax
    mov %ax, %ds
    mov %ax, %es
    mov %ax, %fs
    mov %ax, %gs
    mov %ax, %ss
    ljmp $0x08, $.gdt_flush_cs
.gdt_flush_cs:
    ret


# ********************************************************
# Единый вход для исключений, IRQ и int 0x80.
# На стеке получается struct TrapFrame (см. kernel/interrupts.h).
# Из ring 3 CPU сам берёт стек ядра из TSS и кладёт туда ss:esp программы.
# ********************************************************
.macro STUB n
stub\n:
.if (\n == 8) || (\n >= 10 && \n <= 14) || (\n == 17) || (\n == 21)
.else
    pushl $0              # вместо кода ошибки
.endif
    pushl $\n
    jmp trap_common
.endm

.irp n,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31,32,33,34,35,36,37,38,39,40,41,42,43,44,45,46,47
STUB \n
.endr

# int 0x80
.global isr128
.type isr128, @function
isr128:
    pushl $0
    pushl $128
    jmp trap_common

trap_common:
    pusha
    pushl %ds
    pushl %es
    pushl %fs
    pushl %gs
    mov $0x10, %ax        # сегменты ядра
    mov %ax, %ds
    mov %ax, %es
    mov %ax, %fs
    mov %ax, %gs         # TLS-слоты меняются между задачами, в ядре их не держим
    cld
    pushl %esp            # TrapFrame*
    call trap_dispatch
    add $4, %esp
.global trap_return        # отсюда стартует новая задача
trap_return:
    popl %gs
    popl %fs
    popl %es
    popl %ds
    popa
    add $8, %esp          # вектор и код ошибки
    iret

# switch_context(uint32_t* save_esp, uint32_t new_esp)
.global switch_context
.type switch_context, @function
switch_context:
    push %ebp
    push %ebx
    push %esi
    push %edi
    pushfl
    mov 24(%esp), %eax
    mov 28(%esp), %edx
    mov %esp, (%eax)
    mov %edx, %esp
    popfl
    pop %edi
    pop %esi
    pop %ebx
    pop %ebp
    ret

.section .rodata
.align 4
.global trap_stubs
trap_stubs:
.irp n,0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31,32,33,34,35,36,37,38,39,40,41,42,43,44,45,46,47
    .long stub\n
.endr
