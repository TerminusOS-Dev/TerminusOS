#ifndef MEMLAYOUT_H
#define MEMLAYOUT_H

// Раскладка виртуальной памяти (как в Linux i386, схема 3G/1G):
//
//   0x00000000 .. 0xBFFFFFFF  пользовательское пространство (у каждого процесса своё)
//   0xC0000000 .. 0xF7FFFFFF  прямое отображение физической RAM: virt = phys + KERNEL_VMA
//                             (до LOWMEM_MAX = 896 МБ). Здесь же лежит образ ядра.
//   0xF8000000 .. 0xFBFFFFFF  окно ioremap() — LFB видеокарты и прочий MMIO
//   0xFC000000 .. 0xFFFFFFFF  резерв
//
// Физическая память выше LOWMEM_MAX ядром не используется.

#define KERNEL_VMA      0xC0000000u
#define LOWMEM_MAX      0x38000000u   // 896 МБ
#define IOREMAP_BASE    0xF8000000u
#define IOREMAP_END     0xFC000000u

// Границы boot-отображения (boot.s): первые 64 МБ физической памяти
#define BOOT_MAP_LIMIT  0x04000000u

#define P2V_ADDR(p)     ((unsigned int)(p) + KERNEL_VMA)
#define P2V(p)          ((void*)P2V_ADDR(p))
#define V2P(v)          ((unsigned int)(v) - KERNEL_VMA)

// Часто используемые аппаратные адреса уже в виртуальном виде
#define VGA_TEXT_VA     P2V_ADDR(0xB8000u)
#define VGA_GFX_VA      P2V_ADDR(0xA0000u)

#endif
