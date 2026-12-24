#include "terminus.h"
extern "C" char _ttydata_start[], _ttydata_end[], _ttybss_start[], _ttybss_end[];

#define MAX_PAGES 8192   // 32 МБ на копию с запасом

static uint32_t  g_orig[MAX_PAGES];       // PTE образа ядра (терминал 1)
static uint32_t* g_copy[TTY_COUNT];       // PTE своей копии или nullptr
static uint8_t*  g_data_image = nullptr;  // начальные значения .data
static const uint32_t* g_current = g_orig;

static uint32_t data_pages() { return (uint32_t)(_ttydata_end - _ttydata_start) / PAGE_SIZE; }
static uint32_t bss_pages()  { return (uint32_t)(_ttybss_end - _ttybss_start) / PAGE_SIZE; }
static uint32_t pages()      { return data_pages() + bss_pages(); }
static uint32_t page_va(uint32_t i) {
    return i < data_pages() ? (uint32_t)_ttydata_start + i * PAGE_SIZE
                            : (uint32_t)_ttybss_start + (i - data_pages()) * PAGE_SIZE;
}

// Ядерные таблицы страниц общие для всех адресных пространств
static uint32_t* pte_of(uint32_t va) {
    uint32_t cr3;
    __asm__ volatile("mov %%cr3, %0" : "=r"(cr3));
    uint32_t pde = ((uint32_t*)P2V(cr3 & PAGE_MASK))[va >> 22];
    if (pde & 0x80) panic("ttymem: 4MB page");
    return (uint32_t*)P2V(pde & PAGE_MASK) + ((va >> 12) & 1023);
}

static void map(const uint32_t* set) {
    for (uint32_t i = 0; i < pages(); i++) {
        uint32_t va = page_va(i);
        *pte_of(va) = set[i];
        __asm__ volatile("invlpg (%0)" :: "r"(va) : "memory");
    }
    g_current = set;
}

void ttymem_init() {
    if (pages() > MAX_PAGES) panic("ttymem: too big");
    for (uint32_t i = 0; i < pages(); i++) g_orig[i] = *pte_of(page_va(i));
    uint32_t n = data_pages() * PAGE_SIZE;
    g_data_image = (uint8_t*)kmalloc(n ? n : 1);
    if (!g_data_image) panic("ttymem: no memory");
    for (uint32_t i = 0; i < n; i++) g_data_image[i] = ((uint8_t*)_ttydata_start)[i];
}

bool ttymem_prepare(int tty) {
    if (tty == 0 || g_copy[tty]) return true;
    uint32_t* set = (uint32_t*)kmalloc(pages() * sizeof(uint32_t));
    if (!set) return false;
    for (uint32_t i = 0; i < pages(); i++) {
        uint32_t frame = pmm_alloc_frame();
        if (!frame) {
            while (i--) pmm_free_frame(set[i] & PAGE_MASK);
            kfree(set);
            return false;
        }
        uint32_t* p = (uint32_t*)P2V(frame);
        const uint32_t* from = i < data_pages() ? (const uint32_t*)(g_data_image + i * PAGE_SIZE) : nullptr;
        for (uint32_t k = 0; k < PAGE_SIZE / 4; k++) p[k] = from ? from[k] : 0;
        set[i] = frame | (g_orig[i] & 0xFFF);
    }
    g_copy[tty] = set;
    ttymem_activate(tty_active());
    return true;
}

void ttymem_activate(int tty) {
    const uint32_t* set = g_copy[tty] ? g_copy[tty] : g_orig;
    if (set == g_current) return;
    uint32_t f;
    __asm__ volatile("pushfl; popl %0; cli" : "=r"(f) :: "memory");
    map(set);
    __asm__ volatile("pushl %0; popfl" :: "r"(f) : "memory", "cc");
}
