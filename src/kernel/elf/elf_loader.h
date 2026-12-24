#ifndef ELF_LOADER_H
#define ELF_LOADER_H

#include <stdint.h>
#include <stdbool.h>

// filename  — путь к ELF
// debug     — подробный лог
// args_tail — аргументы после имени файла (может быть NULL), напр. "hist.dat foo"
//             разбиваются по пробелам в argv[1..]
int elf_run(const char* filename, bool debug, const char* args_tail);
extern bool g_elf_debug; // трассировка сисколов в syscall.cpp читает этот же флаг

extern "C" void __attribute__((noreturn)) elf_request_exit(int code);
extern "C" void elf_set_mem_upper_kb(uint32_t kb);

// Загружает программу в новую задачу и возвращает её pid (или -1), не дожидаясь
int elf_spawn(const char* filename, bool debug, const char* args_tail, bool background);
// Ждёт задачу переднего плана, отдаёт код выхода
int elf_wait(int pid);
// Системные вызовы процессов
struct TrapFrame;
int elf_sys_fork(TrapFrame* f, uint32_t clone_flags, uint32_t child_stack);
int elf_sys_execve(TrapFrame* f);
int elf_sys_wait(int pid, int* status, int options);
// Убирает завершившиеся фоновые задачи и сообщает о них
void elf_reap_background();

// Программа упала с исключением CPU: убить её и запомнить причину
void __attribute__((noreturn)) elf_fault_exit(const char* what, uint32_t eip, uint32_t cr2);

#endif
