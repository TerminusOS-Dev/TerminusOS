#include "terminus.h"
extern "C" void switch_context(uint32_t* save_esp, uint32_t new_esp);
extern "C" void trap_return();

#define KSTACK_SIZE (64u * 1024u)
#define KSTACK_MAGIC 0x57AC57ACu

static Task    g_tasks[MAX_TASKS];
static uint8_t g_kstacks[MAX_TASKS][KSTACK_SIZE] __attribute__((aligned(16)));
static Task*   g_cur        = &g_tasks[0];
static int     g_foreground[TTY_COUNT];
static bool    g_fxsr       = false;
static uint8_t g_fpu_clean[512] __attribute__((aligned(16)));

static void fpu_save(uint8_t* p) {
    if (g_fxsr) __asm__ volatile("fxsave (%0)" :: "r"(p) : "memory");
    else        __asm__ volatile("fnsave (%0)" :: "r"(p) : "memory");
}
static void fpu_load(const uint8_t* p) {
    if (g_fxsr) __asm__ volatile("fxrstor (%0)" :: "r"(p) : "memory");
    else        __asm__ volatile("frstor (%0)" :: "r"(p) : "memory");
}

static uint32_t irq_save() {
    uint32_t f;
    __asm__ volatile("pushfl; popl %0; cli" : "=r"(f) :: "memory");
    return f;
}
static void irq_restore(uint32_t f) {
    __asm__ volatile("pushl %0; popfl" :: "r"(f) : "memory", "cc");
}

void task_init() {
    uint32_t cr4;
    __asm__ volatile("mov %%cr4, %0" : "=r"(cr4));
    g_fxsr = (cr4 & (1u << 9)) != 0;
    fpu_save(g_fpu_clean);
    fpu_load(g_fpu_clean);

    for (int i = 0; i < MAX_TASKS; i++) g_tasks[i].slot = i;
    for (int i = 0; i < SHELL_TASKS; i++) {
        Task* t = &g_tasks[i];
        t->tty = i;
        t->name[0] = 's'; t->name[1] = 'h'; t->name[2] = 0;
    }
    g_tasks[0].state = T_RUN;
}

Task* task_current() { return g_cur; }
Task* task_slot(int i) { return &g_tasks[i]; }

Task* task_find(int pid) {
    for (int i = 0; i < MAX_TASKS; i++)
        if (g_tasks[i].state != T_FREE && g_tasks[i].pid == pid) return &g_tasks[i];
    return nullptr;
}

// Наименьший свободный pid (у шелла 0). Зомби держит номер, пока его не убрали.
static int free_pid() {
    int pid = 1;
    while (task_find(pid)) pid++;
    return pid;
}

Task* task_alloc(const char* name) {
    for (int i = SHELL_TASKS; i < MAX_TASKS; i++) {
        Task* t = &g_tasks[i];
        if (t->state != T_FREE) continue;
        t->pid = free_pid();
        t->space = nullptr;
        t->tty = g_cur->tty;
        t->cwd = current_dir_cluster;
        for (int k = 0; k < 24; k++) t->tls[k] = 0;
        for (int k = 0; k < 512; k++) t->fpu[k] = g_fpu_clean[k];
        t->debug = t->kill = t->background = false;
        t->exit_code = 0;
        t->fault = nullptr;
        t->cpu_ticks = 0;
        t->ppid = t->signal = 0;
        t->forked = t->reading = t->orphan = false;
        t->exe[0] = 0;
        int n = 0;
        while (name[n] && n < 31) { t->name[n] = name[n]; n++; }
        t->name[n] = 0;
        return t; // state остаётся T_FREE до task_start
    }
    return nullptr;
}

void task_start_frame(Task* t, const TrapFrame* frame) {
    uint8_t* stack = g_kstacks[t->slot];
    *(uint32_t*)stack = KSTACK_MAGIC;

    TrapFrame* f = (TrapFrame*)(stack + KSTACK_SIZE) - 1;
    *f = *frame;

    uint32_t* sp = (uint32_t*)f;
    *--sp = (uint32_t)trap_return;
    *--sp = 0; // ebp
    *--sp = 0; // ebx
    *--sp = 0; // esi
    *--sp = 0; // edi
    *--sp = 2; // eflags ядра: IF=0
    t->esp = (uint32_t)sp;
    t->state = T_RUN;
}

void task_start(Task* t, uint32_t entry, uint32_t user_esp) {
    // Кадр выглядит так, будто задачу прервали перед первой инструкцией
    TrapFrame f;
    uint32_t* w = (uint32_t*)&f;
    for (uint32_t i = 0; i < sizeof(TrapFrame) / 4; i++) w[i] = 0;
    f.ds = f.es = f.fs = 0x23;
    f.eip = entry;
    f.cs = 0x1B;
    f.eflags = 0x202;          // IF=1, IOPL=0
    f.user_esp = user_esp;
    f.user_ss = 0x23;
    task_start_frame(t, &f);
}

void task_save_fpu(Task* t) { fpu_save(t->fpu); if (!g_fxsr) fpu_load(t->fpu); }
void task_reset_fpu() { fpu_load(g_fpu_clean); }

static bool is_descendant(const Task* t, int pid) {
    for (int depth = 0; t && t->ppid && depth < MAX_TASKS; depth++) {
        if (t->ppid == pid) return true;
        t = task_find(t->ppid);
    }
    return false;
}

bool task_interrupt(int pid) {
    bool had_children = false;
    for (int i = SHELL_TASKS; i < MAX_TASKS; i++) {
        Task* t = &g_tasks[i];
        if ((t->state == T_RUN || t->state == T_SLEEP) && is_descendant(t, pid)) {
            task_kill(t->pid);
            had_children = true;
        }
    }
    if (had_children) return true;   // сама программа (sh) остаётся жить
    Task* t = task_find(pid);
    if (t && t->forked && t->reading) return false; // приглашение sh: ^C как символ
    task_kill(pid);
    return true;
}

void task_release(Task* t) { t->state = T_FREE; }

bool task_is_shell() { return g_cur->slot < SHELL_TASKS; }

void task_start_shell(int tty, void (*fn)()) {
    Task* t = &g_tasks[tty];
    uint8_t* stack = g_kstacks[tty];
    *(uint32_t*)stack = KSTACK_MAGIC;
    for (int k = 0; k < 512; k++) t->fpu[k] = g_fpu_clean[k];
    for (int k = 0; k < 24; k++) t->tls[k] = 0;
    t->cwd = current_dir_cluster;

    uint32_t* sp = (uint32_t*)(stack + KSTACK_SIZE);
    *--sp = 0;            // fn не возвращается
    *--sp = (uint32_t)fn;
    *--sp = 0; // ebp
    *--sp = 0; // ebx
    *--sp = 0; // esi
    *--sp = 0; // edi
    *--sp = 0x202;        // IF=1
    t->esp = (uint32_t)sp;
    t->state = T_RUN;
}

static void switch_to(Task* next) {
    Task* prev = g_cur;
    if (prev == next) return;

    if (prev->slot && *(uint32_t*)g_kstacks[prev->slot] != KSTACK_MAGIC)
        panic("kernel stack overflow");

    prev->cwd = current_dir_cluster;
    prev->debug = g_elf_debug;
    gdt_save_tls(prev->tls);
    fpu_save(prev->fpu);

    g_cur = next;
    current_dir_cluster = next->cwd;
    g_elf_debug = next->debug;
    gdt_load_tls(next->tls);
    fpu_load(next->fpu);
    syscall_select(next->slot);
    tty_activate(next->tty);
    if (next->space) vmm_switch_space(next->space);
    else             vmm_switch_kernel();
    gdt_set_kernel_stack((uint32_t)g_kstacks[next->slot] + KSTACK_SIZE);

    switch_context(&prev->esp, next->esp);
}

void schedule() {
    for (;;) {
        tty_apply_request(); // Ctrl+Fn
        // round-robin, текущая задача проверяется последней
        for (int k = 1; k <= MAX_TASKS; k++) {
            Task* t = &g_tasks[(g_cur->slot + k) % MAX_TASKS];
            if (t->state == T_RUN) { switch_to(t); mouse_sync(); return; }
        }
        // все спят — ждём прерывание (оно всех разбудит)
        __asm__ volatile("sti; hlt; cli");
    }
}

void task_wait_irq() {
    uint32_t f = irq_save();
    g_cur->state = T_SLEEP;
    schedule();
    irq_restore(f);
}

void task_wake_all() {
    for (int i = 0; i < MAX_TASKS; i++)
        if (g_tasks[i].state == T_SLEEP) g_tasks[i].state = T_RUN;
}

void __attribute__((noreturn)) task_exit(int code) {
    __asm__ volatile("cli");
    Task* t = g_cur;
    if (task_is_shell()) panic("shell task exit");
    t->exit_code = code;
    syscall_task_exit(t->pid);          // /proc-буферы, графический режим
    for (int i = SHELL_TASKS; i < MAX_TASKS; i++) {
        Task* c = &g_tasks[i];
        if (c->state != T_FREE && c->ppid == t->pid) { c->ppid = 0; c->orphan = true; }
    }
    vmm_destroy_user_space(t->space);   // сам переключает CR3 на ядро
    t->space = nullptr;
    t->state = T_ZOMBIE;                // слот освободит шелл
    task_wake_all();
    schedule();
    panic("zombie resumed");
    for (;;) {}
}

void task_check_kill() {
    if (!task_is_shell() && g_cur->kill) { g_cur->signal = 2; task_exit(130); } // 128+SIGINT
}

bool task_kill(int pid) {
    Task* t = task_find(pid);
    if (!t || t->slot < SHELL_TASKS || t->state == T_ZOMBIE) return false;
    t->kill = true;
    if (t->state == T_SLEEP) t->state = T_RUN;
    return true;
}

void task_set_foreground(int pid) { g_foreground[g_cur->tty] = pid; }
int  task_foreground() { return g_foreground[tty_visible()]; }
bool task_has_input() {
    // передний план и все его потомки (sh и запущенные из него команды)
    int fg = g_foreground[g_cur->tty];
    return g_cur->pid == fg || (fg && is_descendant(g_cur, fg));
}
