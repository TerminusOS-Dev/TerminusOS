#include "terminus.h"
extern "C" uint8_t _kernel_end[];

// Поддерживаем до 896 МБ ОЗУ (LOWMEM_MAX): 229 376 страниц по 4 КБ
#define MAX_FRAMES      (LOWMEM_MAX / 4096u)
#define BITMAP_WORDS    ((MAX_FRAMES + 31u) / 32u)

static uint32_t g_pmm_bitmap[BITMAP_WORDS];
static uint32_t g_total_frames = 0;
static uint32_t g_used_frames  = 0;
static bool     g_vmm_ready    = false;

static uint32_t* g_kernel_pd      = nullptr;  // виртуальный адрес
static uint32_t  g_kernel_pd_phys = 0;        // физический адрес (для CR3)
static uint32_t  g_ioremap_next   = IOREMAP_BASE;

static inline void bit_set(uint32_t frame)   { g_pmm_bitmap[frame >> 5] |=  (1u << (frame & 31)); }
static inline void bit_clear(uint32_t frame) { g_pmm_bitmap[frame >> 5] &= ~(1u << (frame & 31)); }
static inline bool bit_test(uint32_t frame)  { return (g_pmm_bitmap[frame >> 5] & (1u << (frame & 31))) != 0; }

static inline void invlpg(uint32_t vaddr) {
    __asm__ volatile("invlpg (%0)" :: "r"(vaddr) : "memory");
}

static inline void load_cr3(uint32_t phys_pd) {
    __asm__ volatile("mov %0, %%cr3" :: "r"(phys_pd) : "memory");
}

// Таблица страниц по значению PDE (в прямом отображении ядра)
static inline uint32_t* pt_of_pde(uint32_t pde) {
    return (uint32_t*)P2V(pde & PAGE_MASK);
}

uint32_t pmm_alloc_frame() {
    for (uint32_t w = 0; w < (g_total_frames + 31u) / 32u; w++) {
        if (g_pmm_bitmap[w] == 0xFFFFFFFFu) continue;
        for (uint32_t b = 0; b < 32u; b++) {
            uint32_t frame = (w << 5) | b;
            if (frame >= g_total_frames) return 0;
            if (!bit_test(frame)) {
                bit_set(frame);
                g_used_frames++;
                return frame * PAGE_SIZE;
            }
        }
    }
    return 0;
}

void pmm_free_frame(uint32_t phys_addr) {
    uint32_t frame = phys_addr / PAGE_SIZE;
    if (frame == 0 || frame >= g_total_frames) return;
    if (bit_test(frame)) {
        bit_clear(frame);
        if (g_used_frames > 0) g_used_frames--;
    }
}

uint32_t pmm_total_frames() { return g_total_frames; }

uint32_t pmm_free_frames_count() {
    return (g_total_frames > g_used_frames) ? (g_total_frames - g_used_frames) : 0;
}

static void zero_page_phys(uint32_t phys) {
    uint32_t* d = (uint32_t*)P2V(phys);
    for (int i = 0; i < 1024; i++) d[i] = 0;
}

// Выделяет занулённый фрейм под каталог/таблицу страниц, возвращает ФИЗИЧЕСКИЙ адрес.
// До переключения на настоящие таблицы доступны только первые 64 МБ (boot-отображение),
// но PMM выдаёт самые низкие свободные фреймы, т.е. сразу за образом ядра.
static uint32_t alloc_table_frame() {
    uint32_t phys = pmm_alloc_frame();
    if (!phys) panic("VMM: out of frames for page table");
    if (!g_vmm_ready && phys >= BOOT_MAP_LIMIT) panic("VMM: page table frame beyond boot mapping");
    zero_page_phys(phys);
    return phys;
}

// pd — виртуальный адрес каталога страниц
static void map_single_page(uint32_t* pd, uint32_t vaddr, uint32_t paddr, uint32_t flags) {
    uint32_t pdi = vaddr >> 22;
    uint32_t pti = (vaddr >> 12) & 0x3FFu;

    uint32_t* pt;
    if (!(pd[pdi] & PAGE_PRESENT)) {
        uint32_t pt_phys = alloc_table_frame();
        pt = (uint32_t*)P2V(pt_phys);
        uint32_t pde_flags = PAGE_PRESENT | PAGE_RW | (flags & PAGE_USER);
        pd[pdi] = (pt_phys & PAGE_MASK) | pde_flags;
    } else {
        if (flags & PAGE_USER) pd[pdi] |= PAGE_USER;
        pt = pt_of_pde(pd[pdi]);
    }

    pt[pti] = (paddr & PAGE_MASK) | (flags | PAGE_PRESENT);
    invlpg(vaddr);
}

void vmm_init(uint32_t mem_end_bytes) {
    if (g_vmm_ready) return;
    if (mem_end_bytes == 0) mem_end_bytes = 0x8000000u; // fallback 128 МБ
    if (mem_end_bytes > LOWMEM_MAX) mem_end_bytes = LOWMEM_MAX;

    g_total_frames = mem_end_bytes / PAGE_SIZE;
    if (g_total_frames > MAX_FRAMES) g_total_frames = MAX_FRAMES;

    // Помечаем всю память занятой, затем освобождаем всё выше конца образа ядра
    for (uint32_t i = 0; i < BITMAP_WORDS; i++) g_pmm_bitmap[i] = 0xFFFFFFFFu;
    g_used_frames = g_total_frames;

    uint32_t first_free_frame = PAGE_UP(V2P(_kernel_end)) / PAGE_SIZE;
    for (uint32_t f = first_free_frame; f < g_total_frames; f++) {
        bit_clear(f);
        g_used_frames--;
    }

    g_kernel_pd_phys = alloc_table_frame();
    g_kernel_pd      = (uint32_t*)P2V(g_kernel_pd_phys);

    // 1. Прямое отображение всей RAM: virt = phys + KERNEL_VMA
    uint32_t mapped_end = g_total_frames * PAGE_SIZE;
    for (uint32_t phys = 0; phys < mapped_end; phys += 0x400000u) {
        uint32_t pdi = (phys + KERNEL_VMA) >> 22;
        uint32_t pt_phys = alloc_table_frame();
        uint32_t* pt = (uint32_t*)P2V(pt_phys);
        for (uint32_t i = 0; i < 1024; i++) {
            uint32_t p = phys + i * PAGE_SIZE;
            if (p >= mapped_end) break;
            pt[i] = p | PAGE_PRESENT | PAGE_RW;
        }
        g_kernel_pd[pdi] = pt_phys | PAGE_PRESENT | PAGE_RW;
    }

    // 2. Окно ioremap: PDE создаём сразу, чтобы все адресные пространства (они копируют
    //    ядерные PDE при создании) видели потом добавленные страницы через общие таблицы
    for (uint32_t va = IOREMAP_BASE; va < IOREMAP_END; va += 0x400000u) {
        uint32_t pt_phys = alloc_table_frame();
        g_kernel_pd[va >> 22] = pt_phys | PAGE_PRESENT | PAGE_RW;
    }

    // Переходим с временных boot-таблиц на настоящие. Identity-отображения низа больше нет.
    load_cr3(g_kernel_pd_phys);
    g_vmm_ready = true;
}

void* ioremap(uint32_t phys, uint32_t size) {
    if (!g_vmm_ready) return nullptr;
    uint32_t off   = phys & ~PAGE_MASK;
    uint32_t base  = phys & PAGE_MASK;
    uint32_t bytes = PAGE_UP(size + off);

    if (g_ioremap_next + bytes > IOREMAP_END) return nullptr;

    uint32_t va = g_ioremap_next;
    for (uint32_t o = 0; o < bytes; o += PAGE_SIZE) {
        map_single_page(g_kernel_pd, va + o, base + o, PAGE_PRESENT | PAGE_RW);
    }
    g_ioremap_next += bytes;
    return (void*)(va + off);
}

AddressSpace* vmm_create_user_space() {
    if (!g_vmm_ready) vmm_init(0);

    AddressSpace* sp = (AddressSpace*)kmalloc(sizeof(AddressSpace));
    if (!sp) return nullptr;

    sp->cr3 = pmm_alloc_frame();
    if (!sp->cr3) {
        kfree(sp);
        return nullptr;
    }
    zero_page_phys(sp->cr3);
    sp->page_dir = (uint32_t*)P2V(sp->cr3);

    // Пользовательская половина пуста, ядерная (PDE 768..1023) общая для всех процессов
    for (uint32_t i = KERNEL_PDE_START; i < 1024; i++) {
        sp->page_dir[i] = g_kernel_pd[i];
    }
    sp->mmap_bump = USER_MMAP_TOP;
    return sp;
}

void vmm_switch_space(AddressSpace* space) {
    if (space && space->cr3) {
        load_cr3(space->cr3);
    }
}

void vmm_switch_kernel() {
    if (g_kernel_pd_phys) {
        load_cr3(g_kernel_pd_phys);
    }
}

void vmm_destroy_user_space(AddressSpace* space) {
    if (!space) return;
    vmm_switch_kernel();

    if (space->page_dir) {
        // Освобождаем только пользовательскую половину; ядерные таблицы общие
        for (uint32_t pdi = 0; pdi < KERNEL_PDE_START; pdi++) {
            if (!(space->page_dir[pdi] & PAGE_PRESENT)) continue;
            uint32_t pt_phys = space->page_dir[pdi] & PAGE_MASK;
            uint32_t* pt = (uint32_t*)P2V(pt_phys);

            for (uint32_t pti = 0; pti < 1024; pti++) {
                if ((pt[pti] & PAGE_PRESENT) && !(pt[pti] & PAGE_NOFREE)) {
                    pmm_free_frame(pt[pti] & PAGE_MASK);
                }
            }
            pmm_free_frame(pt_phys);
            space->page_dir[pdi] = 0;
        }
        pmm_free_frame(space->cr3);
    }
    kfree(space);
}

// Физический адрес страницы по виртуальному адресу в указанном пространстве (0 — не отображена)
static uint32_t lookup_phys(AddressSpace* space, uint32_t vaddr) {
    uint32_t pdi = vaddr >> 22;
    if (!(space->page_dir[pdi] & PAGE_PRESENT)) return 0;
    uint32_t* pt = pt_of_pde(space->page_dir[pdi]);
    uint32_t pte = pt[(vaddr >> 12) & 0x3FFu];
    if (!(pte & PAGE_PRESENT)) return 0;
    return pte & PAGE_MASK;
}

bool vmm_is_mapped(AddressSpace* space, uint32_t vaddr) {
    if (!space || !space->page_dir) return false;
    return lookup_phys(space, vaddr) != 0;
}

AddressSpace* vmm_clone_user_space(AddressSpace* src) {
    AddressSpace* dst = vmm_create_user_space();
    if (!dst) return nullptr;
    for (uint32_t pdi = 0; pdi < KERNEL_PDE_START; pdi++) {
        if (!(src->page_dir[pdi] & PAGE_PRESENT)) continue;
        const uint32_t* pt = (const uint32_t*)P2V(src->page_dir[pdi] & PAGE_MASK);
        for (uint32_t pti = 0; pti < 1024; pti++) {
            uint32_t e = pt[pti];
            if (!(e & PAGE_PRESENT)) continue;
            uint32_t phys = e & PAGE_MASK;
            if (!(e & PAGE_NOFREE)) {            // LFB и backbuffer остаются общими
                uint32_t copy = pmm_alloc_frame();
                if (!copy) { vmm_destroy_user_space(dst); return nullptr; }
                const uint32_t* from = (const uint32_t*)P2V(phys);
                uint32_t* to = (uint32_t*)P2V(copy);
                for (uint32_t k = 0; k < PAGE_SIZE / 4; k++) to[k] = from[k];
                phys = copy;
            }
            map_single_page(dst->page_dir, (pdi << 22) | (pti << 12), phys, e & 0xFFF);
        }
    }
    dst->mmap_bump = src->mmap_bump;
    return dst;
}

bool vmm_map_range(AddressSpace* space, uint32_t vaddr, uint32_t size, uint32_t flags, bool zero_fill) {
    if (!space || size == 0) return true;
    if (vaddr >= KERNEL_VMA || vaddr + size > KERNEL_VMA) return false; // только пользовательская половина
    uint32_t start = PAGE_DOWN(vaddr);
    uint32_t end   = PAGE_UP(vaddr + size);

    for (uint32_t va = start; va < end; va += PAGE_SIZE) {
        uint32_t existing = lookup_phys(space, va);
        if (existing) {
            // Страница уже отображена (например, соседним PT_LOAD, который делит с этим
            // сегментом одну 4К-страницу) — НЕ зануляем, иначе сотрём чужие данные.
            // Зануляется только свежевыделенный фрейм ниже.
            continue;
        }
        uint32_t frame = pmm_alloc_frame();
        if (!frame) return false;

        map_single_page(space->page_dir, va, frame, flags | PAGE_USER | PAGE_RW);
        if (zero_fill) zero_page_phys(frame);
    }
    return true;
}

bool vmm_map_phys(AddressSpace* space, uint32_t vaddr, uint32_t phys, uint32_t size, uint32_t flags) {
    if (!space || size == 0) return false;
    if (vaddr >= KERNEL_VMA || vaddr + size > KERNEL_VMA) return false;
    uint32_t start = PAGE_DOWN(vaddr);
    uint32_t end   = PAGE_UP(vaddr + size);
    uint32_t pa    = PAGE_DOWN(phys);
    for (uint32_t va = start; va < end; va += PAGE_SIZE, pa += PAGE_SIZE) {
        map_single_page(space->page_dir, va, pa, flags | PAGE_USER | PAGE_RW | PAGE_NOFREE);
    }
    return true;
}

void vmm_unmap_range(AddressSpace* space, uint32_t vaddr, uint32_t size) {
    if (!space || size == 0) return;
    if (vaddr >= KERNEL_VMA) return;
    uint32_t start = PAGE_DOWN(vaddr);
    uint32_t end   = PAGE_UP(vaddr + size);
    if (end > KERNEL_VMA) end = KERNEL_VMA;

    for (uint32_t va = start; va < end; va += PAGE_SIZE) {
        uint32_t pdi = va >> 22;
        if (!(space->page_dir[pdi] & PAGE_PRESENT)) continue;
        uint32_t* pt = pt_of_pde(space->page_dir[pdi]);
        uint32_t pti = (va >> 12) & 0x3FFu;
        if (pt[pti] & PAGE_PRESENT) {
            if (!(pt[pti] & PAGE_NOFREE)) pmm_free_frame(pt[pti] & PAGE_MASK);
            pt[pti] = 0;
            invlpg(va);
        }
    }
}

uint32_t vmm_find_free_va(AddressSpace* space, uint32_t hint, uint32_t size, uint32_t align) {
    if (align < PAGE_SIZE) align = PAGE_SIZE;
    uint32_t need = PAGE_UP(size);
    uint32_t cand = (hint + align - 1u) & ~(align - 1u);
    if (cand < USER_VA_MIN) cand = USER_VA_MIN;

    while (cand + need < USER_STACK_TOP - USER_STACK_SIZE) {
        bool clash = false;
        for (uint32_t off = 0; off < need; off += PAGE_SIZE) {
            if (vmm_is_mapped(space, cand + off)) {
                cand = ((cand + off + PAGE_SIZE) + align - 1u) & ~(align - 1u);
                clash = true;
                break;
            }
        }
        if (!clash) return cand;
    }
    return 0;
}
