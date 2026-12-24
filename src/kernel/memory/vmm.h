#ifndef VMM_H
#define VMM_H

#include <stdint.h>
#include <stddef.h>

#define PAGE_SIZE       4096u
#define PAGE_MASK       0xFFFFF000u
#define PAGE_DOWN(x)    ((uint32_t)(x) & PAGE_MASK)
#define PAGE_UP(x)      (((uint32_t)(x) + PAGE_SIZE - 1u) & PAGE_MASK)

// Флаги x86 PDE / PTE
#define PAGE_PRESENT    (1u << 0)
#define PAGE_RW         (1u << 1)
#define PAGE_USER       (1u << 2)
#define PAGE_PWT        (1u << 3)
#define PAGE_PCD        (1u << 4)   // не кэшировать (видеопамять, MMIO)
#define PAGE_NOFREE     (1u << 9)   // программный бит: фрейм НЕ принадлежит процессу (LFB), не освобождать

// Раскладка виртуальной памяти — см. memlayout.h:
//   0x00000000 .. 0xBFFFFFFF  userland (ET_EXEC с любой базой, PIE, ld.so, brk, mmap, stack)
//   0xC0000000 .. 0xFFFFFFFF  ядро: прямое отображение RAM + окно ioremap
#include "terminus.h"
// Минимальный адрес, доступный пользователю (как vm.mmap_min_addr в Linux):
// нулевые страницы не мапятся, чтобы NULL-разыменования падали
#define USER_VA_MIN             0x00010000u
#define KERNEL_PDE_START        (KERNEL_VMA >> 22)   // 768: с этого PDE начинается ядро
#define USER_ET_DYN_BASE        0x56555000u // классическая база PIE в Linux i386
#define USER_INTERP_BASE        0x40000000u // база для ld-musl / ld-linux
#define USER_MMAP_TOP           0xB0000000u // mmap2 растёт вниз отсюда
#define USER_STACK_TOP          0xC0000000u // виртуальный стек (4 МБ вниз)
#define USER_STACK_SIZE         (4u * 1024u * 1024u)

// Инициализация PMM (вызывается после elf_set_mem_upper_kb) и включение CR0.PG
void vmm_init(uint32_t mem_end_bytes);

// Управление физическими 4КБ фреймами
uint32_t pmm_alloc_frame();
void     pmm_free_frame(uint32_t phys_addr);
uint32_t pmm_free_frames_count();
uint32_t pmm_total_frames();

// Контекст виртуальной памяти процесса
struct AddressSpace {
    uint32_t* page_dir;      // каталог страниц (ВИРТУАЛЬНЫЙ адрес в прямом отображении ядра)
    uint32_t  cr3;           // физический адрес каталога страниц — его грузим в CR3
    uint32_t  mmap_bump;     // текущая нижняя граница виртуальной mmap-арены
};

AddressSpace* vmm_create_user_space();
void          vmm_switch_space(AddressSpace* space);
void          vmm_switch_kernel();
void          vmm_destroy_user_space(AddressSpace* space);
AddressSpace* vmm_clone_user_space(AddressSpace* src);   // для fork; nullptr — нет памяти

// Маппинг виртуального диапазона [vaddr, vaddr + size) на новые физические фреймы
bool vmm_map_range(AddressSpace* space, uint32_t vaddr, uint32_t size, uint32_t flags, bool zero_fill);
void vmm_unmap_range(AddressSpace* space, uint32_t vaddr, uint32_t size);
bool vmm_is_mapped(AddressSpace* space, uint32_t vaddr);

// Отображает физический диапазон (например, LFB) в пользовательское пространство.
// Страницы помечаются PAGE_NOFREE: при unmap/выходе процесса физические фреймы не освобождаются.
bool vmm_map_phys(AddressSpace* space, uint32_t vaddr, uint32_t phys, uint32_t size, uint32_t flags);

// Отображает физический MMIO-диапазон в окно ioremap (LFB и т.п.), возвращает виртуальный адрес
void* ioremap(uint32_t phys, uint32_t size);

// Резервирование свободного виртуального окна для ET_DYN / PT_INTERP
uint32_t vmm_find_free_va(AddressSpace* space, uint32_t hint, uint32_t size, uint32_t align);

#endif