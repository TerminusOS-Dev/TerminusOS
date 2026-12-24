#include "terminus.h"
#include "disk.h"   // outb

#define VGA_TEXT   ((volatile uint16_t*)0xC00B8000u)
#define CELLS      (80 * 25)
#define MAX_VARS   96
#define STORE_SIZE (32 * 1024)

struct Var { uint8_t* p; size_t n; };
static Var      g_vars[MAX_VARS];
static int      g_nvars = 0;
static size_t   g_used  = 0;
static uint8_t  g_store[TTY_COUNT][STORE_SIZE];
static uint16_t g_shadow[TTY_COUNT][CELLS];   // экраны невидимых терминалов
static uint16_t g_cursor[TTY_COUNT];
static int      g_active = 0, g_visible = 0;
static bool     g_hw_gfx = false;             // железо сейчас в графическом режиме
static volatile int g_request = 0;

void tty_register(void* var, size_t size) {
    if (g_nvars >= MAX_VARS || g_used + size > STORE_SIZE) panic("tty: state too big");
    g_vars[g_nvars].p = (uint8_t*)var;
    g_vars[g_nvars].n = size;
    g_nvars++;
    g_used += size;
}

static void copy_vars(int tty, bool save) {
    uint8_t* s = g_store[tty];
    for (int i = 0; i < g_nvars; i++) {
        uint8_t* to   = save ? s : g_vars[i].p;
        uint8_t* from = save ? g_vars[i].p : s;
        for (size_t k = 0; k < g_vars[i].n; k++) to[k] = from[k];
        s += g_vars[i].n;
    }
}

static void point_screen() {
    video_memory = (g_active == g_visible && !g_hw_gfx) ? VGA_TEXT : g_shadow[g_active];
}

void tty_init() {
    for (int t = 0; t < TTY_COUNT; t++) {
        copy_vars(t, true);
        for (int i = 0; i < CELLS; i++) g_shadow[t][i] = 0x0F20;
    }
}

void tty_activate(int tty) {
    if (tty == g_active) return;
    copy_vars(g_active, true);
    copy_vars(tty, false);
    g_active = tty;
    scrollback_select(tty);
    vga_select_tty(tty);
    ttymem_activate(tty);
    point_screen();
}

int tty_active()  { return g_active; }
int tty_visible() { return g_visible; }

static void hw_cursor(uint16_t pos) {
    outb(0x3D4, 0x0F); outb(0x3D5, (uint8_t)(pos & 0xFF));
    outb(0x3D4, 0x0E); outb(0x3D5, (uint8_t)(pos >> 8));
}

void tty_set_cursor(int x, int y) {
    g_cursor[g_active] = (uint16_t)(y * 80 + x);
    if (g_active == g_visible && !g_hw_gfx) hw_cursor(g_cursor[g_active]);
}

// Приводит экран в соответствие с терминалом tty. Вызывать при IF=0.
// Пока на экране графика, текст всех терминалов пишется в их теневые буферы.
static void show(int tty) {
    bool gfx = vga_wants_graphics(tty);
    if (tty == g_visible && gfx == g_hw_gfx) return;
    if (!g_hw_gfx)
        for (int i = 0; i < CELLS; i++) g_shadow[g_visible][i] = VGA_TEXT[i];
    g_visible = tty;
    if (gfx) {
        if (!g_hw_gfx) vga_hw_graphics(true);
        g_hw_gfx = true;
        vga_present(tty);
    } else {
        if (g_hw_gfx) vga_hw_graphics(false); // затирает текстовую память
        g_hw_gfx = false;
        for (int i = 0; i < CELLS; i++) VGA_TEXT[i] = g_shadow[tty][i];
        hw_cursor(g_cursor[tty]);
    }
    point_screen();
}

void tty_request(int tty) { g_request = tty; }

void tty_apply_request() {
    // Без Bochs VBE кадр один на всех: пока включена графика, не переключаемся
    if (!vga_composited() && vga_gfx_active()) { g_request = g_visible; return; }
    show(g_request);
}

void tty_refresh() {
    uint32_t f;
    __asm__ volatile("pushfl; popl %0; cli" : "=r"(f) :: "memory");
    show(g_visible);
    __asm__ volatile("pushl %0; popfl" :: "r"(f) : "memory", "cc");
}

void tty_present()    { if (g_hw_gfx && vga_fb_active(g_visible)) vga_present(g_visible); }
void tty_panic_text() { if (g_hw_gfx) { vga_hw_graphics(false); g_hw_gfx = false; } }
