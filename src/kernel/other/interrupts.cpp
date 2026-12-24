#include "terminus.h"

// IDT
idt_entry idt[256];
idt_ptr idtp;

// Global monotonic tick counter (IRQ0 / PIT). Starts at 0 after timer_init().
volatile uint32_t g_ticks = 0;

// ─── PIT (Programmable Interval Timer) ───────────────────────────────────────
// Channel 0, mode 3 (square wave), divisor = 1193182 / TIMER_HZ.
// Without this the BIOS leaves ~18.2 Hz; we want a known rate for time syscalls.
void timer_init(void) {
    const uint32_t divisor = 1193182u / (uint32_t)TIMER_HZ;
    // Command: channel 0 | lobyte/hibyte | mode 3 | binary
    outb(0x43, 0x36);
    outb(0x40, (uint8_t)(divisor & 0xFF));
    outb(0x40, (uint8_t)((divisor >> 8) & 0xFF));
    g_ticks = 0;
    serial_write("[TIMER] PIT ");
    // tiny decimal dump of TIMER_HZ
    {
        char buf[8]; int i = 0; int hz = TIMER_HZ;
        if (hz == 0) buf[i++] = '0';
        else { char tmp[8]; int n = 0; while (hz) { tmp[n++] = '0' + (hz % 10); hz /= 10; }
               while (n--) buf[i++] = tmp[n]; }
        buf[i] = 0;
        serial_write(buf);
    }
    serial_write(" Hz, ticks armed\n");
}

uint32_t timer_get_ticks(void) {
    return g_ticks;
}

// Коды ошибок для исключений
const char *exception_messages[] = {
    "Division By Zero", "Debug", "Non Maskable Interrupt", "Breakpoint",
    "Overflow", "Bound Range Exceeded", "Invalid Opcode", "Device Not Available",
    "Double Fault", "Coprocessor Segment Overrun", "Invalid TSS", "Segment Not Present",
    "Stack-Segment Fault", "General Protection Fault", "Page Fault", "Reserved",
    "x87 Floating-Point Exception", "Alignment Check", "Machine Check", "SIMD Floating-Point Exception",
    "Virtualization Exception", "Control Protection Exception", "Reserved", "Reserved",
    "Reserved", "Reserved", "Reserved", "Reserved", "Reserved", "Reserved", "Reserved", "Reserved"
};

extern "C" {
    extern const uint32_t trap_stubs[48];   // interrupts_asm.s: векторы 0..47
    void idt_flush(uint32_t idt_ptr_base);
}
// **********************************************
// ===== IDT Initialization and Gates =====
// **********************************************

void idt_set_gate(uint8_t num, uint32_t base, uint16_t sel, uint8_t flags) {
    idt[num].offset_low = base & 0xFFFF;
    idt[num].offset_high = (base >> 16) & 0xFFFF;
    idt[num].selector = sel;
    idt[num].zero = 0;
    idt[num].flags = flags; 
}

// Переназначение PIC
void irq_remap() {
    #define PIC1_COMMAND    0x20
    #define PIC1_DATA       0x21
    #define PIC2_COMMAND    0xA0
    #define PIC2_DATA       0xA1
    
    // Инициализация (ICW1)
    outb(PIC1_COMMAND, 0x11);
    outb(PIC2_COMMAND, 0x11);
    
    // Смещение вектора (ICW2): IRQ 0-7 -> INT 32-39, IRQ 8-15 -> INT 40-47
    outb(PIC1_DATA, 0x20); 
    outb(PIC2_DATA, 0x28); 
    
    // Подключение (ICW3)
    outb(PIC1_DATA, 0x04); 
    outb(PIC2_DATA, 0x02); 
    
    // Режим работы (ICW4)
    outb(PIC1_DATA, 0x01); 
    outb(PIC2_DATA, 0x01); 
    
    // Маскировка (OCW1): Отключаем все IRQ
    outb(PIC1_DATA, 0xFF);
    outb(PIC2_DATA, 0xFF);

    // Включаем IRQ 1 (клавиатура), IRQ 12 (мышь) и IRQ 2 (cascade slave->master,
    // без этого IRQ8-15, в т.ч. IRQ12, до CPU не доходят вообще)
    irq_clear_mask(0);  /* timer */
    irq_clear_mask(1);
    irq_clear_mask(12);
    irq_clear_mask(2);

    serial_write("[PIC] mask1=");
    serial_hex8(inb(PIC1_DATA));
    serial_write(" mask2=");
    serial_hex8(inb(PIC2_DATA));
    serial_write("\n");
}

void init_idt() {
    idtp.limit = (sizeof(idt_entry) * 256) - 1;
    idtp.base = (uint32_t)&idt;

    // Очистка
    for (int i = 0; i < 256; i++) {
        idt[i].offset_low = 0; idt[i].offset_high = 0;
        idt[i].selector = 0; idt[i].zero = 0; idt[i].flags = 0;
    }

    // Исключения 0..31 и IRQ 32..47. int 0x80 ставит syscall_init() с DPL=3.
    for (int i = 0; i < 48; i++) idt_set_gate(i, trap_stubs[i], 0x08, 0x8E);

    // Переназначение PIC
    irq_remap();
    
    // Сначала загружаем IDT (lidt), потом включаем прерывания
    idt_flush((uint32_t)&idtp);
    __asm__ volatile ("sti");
}

// **********************************************
// ===== Обработчики =====
// **********************************************

static void hex32(char* out, uint32_t v) {
    for (int i = 0; i < 8; i++) {
        uint32_t d = (v >> (28 - 4 * i)) & 0xF;
        out[i] = (char)(d < 10 ? '0' + d : 'A' + d - 10);
    }
    out[8] = 0;
}

static void handle_exception(TrapFrame* f) {
        uint32_t vec = f->vec, err = f->err, eip = f->eip, cs = f->cs;
        uint32_t cr2 = 0;
        __asm__ volatile("mov %%cr2, %0" : "=r"(cr2));

        // Ошибка в программе (ring 3) убивает только её, ядро живёт дальше
        if (cs & 3) {
            char b[9];
            serial_write("\n[FAULT] "); serial_write(exception_messages[vec]);
            serial_write(" eip="); hex32(b, eip); serial_write(b);
            serial_write(" err="); hex32(b, err); serial_write(b);
            serial_write(" cr2="); hex32(b, cr2); serial_write(b);
            serial_write("\n");
            elf_fault_exit(exception_messages[vec], eip, cr2);
        }

        static char msg[128];
        int n = 0;
        const char* name = exception_messages[vec];
        while (*name && n < 60) msg[n++] = *name++;
        const char* tail1 = " eip=";
        for (const char* t = tail1; *t; t++) msg[n++] = *t;
        hex32(msg + n, eip); n += 8;
        const char* tail2 = " err=";
        for (const char* t = tail2; *t; t++) msg[n++] = *t;
        hex32(msg + n, err); n += 8;
        const char* tail3 = " cr2=";
        for (const char* t = tail3; *t; t++) msg[n++] = *t;
        hex32(msg + n, cr2); n += 8;
        msg[n] = 0;

        char b[9];
        serial_write("\n[EXC] vec=");  hex32(b, vec);  serial_write(b);
        serial_write(" eip=");          hex32(b, eip);  serial_write(b);
        serial_write(" cs=");           hex32(b, cs);   serial_write(b);
        serial_write(" err=");          hex32(b, err);  serial_write(b);
        serial_write(" cr2=");          hex32(b, cr2);  serial_write(b);
        serial_write(" eax=");          hex32(b, f->eax); serial_write(b);
        serial_write(" ebx=");          hex32(b, f->ebx); serial_write(b);
        serial_write(" ecx=");          hex32(b, f->ecx); serial_write(b);
        serial_write(" edx=");          hex32(b, f->edx); serial_write(b);
        serial_write("\n");

        // Дамп текстового экрана в serial — чтобы после паники (она стирает экран) было видно,
        // что программа успела вывести и какие вызовы трассировал `run -d`
        serial_write("[EXC] screen dump:\n");
        volatile uint16_t* vga = (volatile uint16_t*)0xC00B8000u;
        char row[82];
        for (int r = 0; r < 25; r++) {
            int len = 0;
            for (int c = 0; c < 80; c++) {
                char ch = (char)(vga[r * 80 + c] & 0xFF);
                row[len++] = (ch >= 32 && ch < 127) ? ch : ' ';
            }
            while (len > 0 && row[len - 1] == ' ') len--;
            row[len++] = '\n';
            row[len] = 0;
            if (len > 1) serial_write(row);
        }

        panic(msg);
}

// Обработчик прерываний IRQ (32-47)
static void handle_irq(TrapFrame* f) {
    #define PIC_EOI 0x20

    // Отправка EOI (End of Interrupt) на Slave, если IRQ 8-15
    if (f->vec >= 40) outb(0xA0, PIC_EOI);
    // Отправка EOI на Master
    outb(0x20, PIC_EOI);

    switch (f->vec) {
        case 32: { // IRQ 0: Timer (PIT)
            g_ticks++;
            if ((g_ticks & 1) == 0) tty_present(); // /dev/fbN пишет в память, выводим 50 раз/с
            if (task_current()->state == T_RUN && (f->cs & 3)) task_current()->cpu_ticks++;
            break;
        }
        case 33: // IRQ 1: Keyboard
            // Always drain the PS/2 data port (keyboard_on_irq). Never call get_key()
            // here — it used to pop the software queue first and leave the hardware
            // byte unread → IRQ storm / freeze.
            keyboard_on_irq();
            break;
        case 44: // IRQ 12: Mouse
            mouse_handle_packet();
            mouse_sync();
            break;
    }
}

extern "C" void trap_dispatch(TrapFrame* f) {
    if (f->vec < 32) {
        handle_exception(f);
    } else if (f->vec < 48) {
        handle_irq(f);
        task_wake_all();
        if (f->cs & 3) schedule(); // вытеснение: прерывали программу
    } else if (f->vec == 0x80) {
        // Linux i386: eax=номер, ebx..ebp = аргументы; меняется только eax
        // fork и execve работают с самим кадром прерывания
        if (f->eax == 2 || f->eax == 190)      f->eax = elf_sys_fork(f, 0, 0);          // fork, vfork
        else if (f->eax == 120)                f->eax = elf_sys_fork(f, f->ebx, f->ecx); // clone
        else if (f->eax == 11)                 f->eax = elf_sys_execve(f);
        else f->eax = syscall_dispatch(f->eax, f->ebx, f->ecx, f->edx, f->esi, f->edi, f->ebp);
    }
    if (f->cs & 3) task_check_kill();
}

void irq_set_mask(uint8_t irq_line) {
    uint16_t port = (irq_line < 8) ? 0x21 : 0xA1;
    uint8_t value = inb(port) | (1 << (irq_line % 8));
    outb(port, value);        
}

void irq_clear_mask(uint8_t irq_line) {
    uint16_t port = (irq_line < 8) ? 0x21 : 0xA1;
    uint8_t value = inb(port) & ~(1 << (irq_line % 8));
    outb(port, value);        
}