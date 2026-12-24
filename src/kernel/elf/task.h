#ifndef TASK_H
#define TASK_H

#include <stdint.h>
#include <stdbool.h>
#include "terminus.h"
// ─── Задачи и планировщик ────────────────────────────────────────────────────
// Слоты 0..3 — шеллы терминалов (задачи ядра), остальные — программы ring 3.
// Ядро НЕ вытесняется: переключение происходит только когда таймер/IRQ прервал
// ring 3, либо когда код ядра сам засыпает через task_wait_irq().

#define SHELL_TASKS 4                  // по одному на терминал
#define MAX_TASKS   (SHELL_TASKS + 16)

enum TaskState : uint8_t { T_FREE = 0, T_RUN, T_SLEEP, T_ZOMBIE };

struct AddressSpace;

struct Task {
    uint8_t       fpu[512] __attribute__((aligned(16)));
    TaskState     state;
    int           slot, pid;
    int           tty;          // терминал задачи
    uint32_t      esp;          // сохранённый стек ядра
    AddressSpace* space;        // nullptr у шелла
    uint32_t      cwd;          // current_dir_cluster задачи
    uint8_t       tls[24];      // три TLS-дескриптора GDT
    bool          debug;        // run -d
    bool          kill;         // просили умереть
    bool          background;
    int           exit_code;
    const char*   fault;        // имя исключения, если упала
    uint32_t      fault_eip, fault_cr2;
    uint32_t      cpu_ticks;
    char          name[32];
    int           ppid;        // 0 — запущена шеллом ядра
    int           signal;      // номер сигнала, если убита (для wait4)
    bool          forked;      // сама делала fork
    bool          reading;     // ждёт ввода с терминала
    bool          orphan;      // родитель умер — шелл уберёт молча
    char          exe[128];    // путь к программе (/proc/self/exe)
};

void  task_init();                     // после gdt_init и enable_fpu_sse
Task* task_current();
Task* task_slot(int i);
Task* task_find(int pid);

Task* task_alloc(const char* name);    // свободный слот (ещё не запущена) или nullptr
void  task_start(Task* t, uint32_t entry, uint32_t user_esp);
void  task_start_shell(int tty, void (*fn)());
bool  task_is_shell();                 // текущая задача — шелл?
void  task_start_frame(Task* t, const struct TrapFrame* frame);
void  task_save_fpu(Task* t);
void  task_reset_fpu();
bool  task_interrupt(int pid);         // Ctrl+C; false — отдать как обычную клавишу
void  task_release(Task* t);           // освободить слот (зомби или неудачный запуск)

void  schedule();                      // вызывать при выключенных прерываниях
void  task_wait_irq();                 // уснуть до следующего прерывания
void  task_wake_all();

void __attribute__((noreturn)) task_exit(int code);
void  task_check_kill();               // безопасная точка: умереть, если просили
bool  task_kill(int pid);

void  task_set_foreground(int pid);    // кому идёт клавиатура на терминале текущей задачи
int   task_foreground();               // передний план видимого терминала (для Ctrl+C)
bool  task_has_input();                // текущая задача на переднем плане?

#endif
