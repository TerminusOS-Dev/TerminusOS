#include "terminus.h"
#define GDT_ENTRIES 9   // 0=null,1=kcode,2=kdata,3=ucode,4=udata,5=TSS,6-8=TLS

static GdtEntry gdt[GDT_ENTRIES];
static GdtPtr   gp;

// Из TSS процессору нужны только ss0:esp0 — стек ядра для входа из ring 3
struct Tss {
    uint32_t prev;
    uint32_t esp0, ss0;
    uint32_t unused[22];
    uint16_t trap, iomap_base;
} __attribute__((packed));
static_assert(sizeof(Tss) == 104, "TSS size");
static Tss tss;

extern "C" void gdt_flush(uint32_t gdt_ptr_addr);

static void gdt_set(int i, uint32_t base, uint32_t limit, uint8_t access, uint8_t gran) {
    gdt[i].base_low    = (uint16_t)(base & 0xFFFF);
    gdt[i].base_mid    = (uint8_t)((base >> 16) & 0xFF);
    gdt[i].base_high   = (uint8_t)((base >> 24) & 0xFF);
    gdt[i].limit_low   = (uint16_t)(limit & 0xFFFF);
    gdt[i].granularity = (uint8_t)(((limit >> 16) & 0x0F) | (gran & 0xF0));
    gdt[i].access      = access;
}

void gdt_init() {
    gdt_set(0, 0, 0, 0, 0); // null-дескриптор — обязателен по архитектуре

    // Точь-в-точь то же самое, что уже поставил boot/stage2.asm: плоский
    // 4 ГБ код/данные, кольцо 0, гранулярность 4К + 32-бит операнды (0xC0).
    gdt_set(1, 0, 0xFFFFF, 0x9A, 0xC0); // 0x08: код
    gdt_set(2, 0, 0xFFFFF, 0x92, 0xC0); // 0x10: данные

    gdt_set(3, 0, 0xFFFFF, 0xFA, 0xC0); // 0x1B: код ring 3
    gdt_set(4, 0, 0xFFFFF, 0xF2, 0xC0); // 0x23: данные ring 3

    tss.ss0  = 0x10;
    tss.iomap_base = sizeof(Tss);       // порты из ring 3 запрещены
    gdt_set(5, (uint32_t)&tss, sizeof(Tss) - 1, 0x89, 0x00); // 0x28

    gdt_set(6, 0, 0, 0, 0); // TLS-слоты — пустые, заполнит set_thread_area
    gdt_set(7, 0, 0, 0, 0);
    gdt_set(8, 0, 0, 0, 0);

    gp.limit = sizeof(gdt) - 1;
    gp.base  = (uint32_t)&gdt;
    gdt_flush((uint32_t)&gp);
    __asm__ volatile("ltr %w0" :: "r"((uint16_t)0x28));
}

uint16_t gdt_set_tls(int index, uint32_t base) {
    if (index < 6 || index > 8) return 0;
    // DPL=3: сегмент грузит программа из ring 3
    gdt_set(index, base, 0xFFFFF, 0xF2, 0xC0);
    return (uint16_t)((index * 8) | 3);
}

void gdt_set_kernel_stack(uint32_t esp0) { tss.esp0 = esp0; }

void gdt_save_tls(uint8_t* out) {
    const uint8_t* p = (const uint8_t*)&gdt[6];
    for (int i = 0; i < 24; i++) out[i] = p[i];
}

void gdt_load_tls(const uint8_t* in) {
    uint8_t* p = (uint8_t*)&gdt[6];
    for (int i = 0; i < 24; i++) p[i] = in[i];
}
