#include "terminus.h"

static void print_num(uint32_t v, int width) {
    char b[12]; int n = 0;
    do { b[n++] = (char)('0' + v % 10); v /= 10; } while (v);
    for (int i = n; i < width; i++) print_char(' ');
    while (n) print_char(b[--n]);
}

void cmd_ps() {
    println("  PID  TTY  STATE  TIME(s)  NAME");
    for (int i = SHELL_TASKS; i < MAX_TASKS; i++) {
        Task* t = task_slot(i);
        if (t->state == T_FREE) continue;
        print_num((uint32_t)t->pid, 5);
        print_num((uint32_t)t->tty + 1, 5);
        print(t->state == T_RUN ? "  run  " : t->state == T_SLEEP ? "  sleep" : "  done ");
        print_num(t->cpu_ticks / 100, 9);
        print("  "); println(t->name);
    }
}

void cmd_kill(const char* args) {
    int pid = 0;
    while (*args == ' ') args++;
    while (*args >= '0' && *args <= '9') pid = pid * 10 + (*args++ - '0');
    if (!task_kill(pid)) println("kill: no such task");
}
