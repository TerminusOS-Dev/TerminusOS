OUTPUT_FORMAT(elf32-i386)
ENTRY(_start)

KERNEL_VMA = 0xC0000000;

SECTIONS
{
    . = 0x100000;

    /* Загрузочная заглушка: VMA == LMA (физические адреса), пейджинг ещё выключен */
    .boot : ALIGN(4K)
    {
        *(.multiboot)
        *(.boot.text)
    } :boot

    .boot_bss (NOLOAD) : ALIGN(4K)
    {
        *(.boot.bss)
    } :boot

    . = ALIGN(4K);
    . += KERNEL_VMA;

    /* Основное ядро: линкуется по 0xC0100000+, лежит физически сразу за boot-секциями */
    .text : AT(ADDR(.text) - KERNEL_VMA) ALIGN(4K)
    {
        *(.text)
        *(.rodata)
    } :text

    .ttydata : AT(ADDR(.ttydata) - KERNEL_VMA) ALIGN(4K)
    {
        _ttydata_start = .;
        *cmd_nano.o(.data .data.*)
        *cmd_paint.o(.data .data.*)
        *cmd_gite.o(.data .data.*)
        *cmd_widgets.o(.data .data.*)
        *gui_widgets.o(.data .data.*)
        . = ALIGN(4K);
        _ttydata_end = .;
    } :data

    .data : AT(ADDR(.data) - KERNEL_VMA) ALIGN(4K)
    {
        *(.data)
    } :data

    .ttybss : AT(ADDR(.ttybss) - KERNEL_VMA) ALIGN(4K)
    {
        _ttybss_start = .;
        *cmd_nano.o(.bss .bss.* COMMON)
        *cmd_paint.o(.bss .bss.* COMMON)
        *cmd_gite.o(.bss .bss.* COMMON)
        *cmd_widgets.o(.bss .bss.* COMMON)
        *gui_widgets.o(.bss .bss.* COMMON)
        . = ALIGN(4K);
        _ttybss_end = .;
    } :data

    .bss : AT(ADDR(.bss) - KERNEL_VMA) ALIGN(4K)
    {
        *(COMMON)
        *(.bss)
    } :data

    . = ALIGN(4K);
    _kernel_end = .;   /* ВИРТУАЛЬНЫЙ адрес конца образа (физический: _kernel_end - KERNEL_VMA) */

    /DISCARD/ : { *(.comment) *(.eh_frame) }
}

PHDRS
{
    boot PT_LOAD FILEHDR PHDRS FLAGS(7); /* RWX: код + таблицы страниц */
    text PT_LOAD FLAGS(5);               /* R-X */
    data PT_LOAD FLAGS(6);               /* RW- */
}
