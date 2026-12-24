#ifndef ELF_H
#define ELF_H

#include <stdint.h>

#define EI_NIDENT 16

struct Elf32_Ehdr {
    unsigned char e_ident[EI_NIDENT];
    uint16_t e_type;
    uint16_t e_machine;
    uint32_t e_version;
    uint32_t e_entry;
    uint32_t e_phoff;
    uint32_t e_shoff;
    uint32_t e_flags;
    uint16_t e_ehsize;
    uint16_t e_phentsize;
    uint16_t e_phnum;
    uint16_t e_shentsize;
    uint16_t e_shnum;
    uint16_t e_shstrndx;
};

struct Elf32_Phdr {
    uint32_t p_type;
    uint32_t p_offset;
    uint32_t p_vaddr;
    uint32_t p_paddr;
    uint32_t p_filesz;
    uint32_t p_memsz;
    uint32_t p_flags;
    uint32_t p_align;
};

struct Elf32_Dyn {
    int32_t  d_tag;
    union {
        uint32_t d_val;
        uint32_t d_ptr;
    } d_un;
};

struct Elf32_Rel {
    uint32_t r_offset;
    uint32_t r_info;
};

#define ELF32_R_SYM(i)   ((i) >> 8)
#define ELF32_R_TYPE(i)  ((uint8_t)(i))

// Типы ELF-файлов
#define ET_EXEC     2      // статический/динамический исполняемый с фиксированным VA
#define ET_DYN      3      // PIE-исполняемый файл или разделяемая библиотека (.so / ld.so)

#define EM_386      3      // x86 (i386/i686)

// Типы Program Header'ов
#define PT_NULL     0
#define PT_LOAD     1      // загружаемый сегмент
#define PT_DYNAMIC  2      // таблица динамической линковки (.dynamic)
#define PT_INTERP   3      // путь к динамическому линковщику (напр. /lib/ld-musl-i386.so.1)
#define PT_NOTE     4
#define PT_SHLIB    5
#define PT_PHDR     6      // расположение самой таблицы Phdr в виртуальной памяти
#define PT_TLS      7

// Теги PT_DYNAMIC (для self-relocation fallback у static-PIE без PT_INTERP)
#define DT_NULL     0
#define DT_REL      17
#define DT_RELSZ    18
#define DT_RELENT   19

// i386 релокации
#define R_386_NONE      0
#define R_386_RELATIVE  8  // *(uint32_t*)(load_bias + r_offset) += load_bias

#endif