#ifndef TTY_H
#define TTY_H

#include <stdint.h>
#include <stddef.h>

// ─── Виртуальные терминалы (Ctrl+F1..F4) ─────────────────────────────────────
// Шелл и экран написаны на глобальных переменных. Вместо переписывания у каждого
// терминала есть копия этих переменных: планировщик подменяет их, когда
// переключается на задачу другого терминала.

#define TTY_COUNT 4

void tty_register(void* var, size_t size);  // переменная, своя у каждого терминала
void tty_init();                            // все терминалы получают текущие значения
void tty_activate(int tty);                 // подставить переменные терминала задачи
int  tty_active();                          // чьи переменные сейчас подставлены

int  tty_visible();                         // что сейчас на экране
void tty_request(int tty);                  // Ctrl+Fn (из IRQ)
void tty_apply_request();                   // применить в безопасной точке
void tty_refresh();                         // терминал вошёл в графику или вышел из неё
void tty_present();                         // из таймера: вывести кадр видимого терминала
void tty_panic_text();                      // вернуть текстовый режим для kernel panic
void tty_set_cursor(int x, int y);          // аппаратный курсор виден только на экране

#endif
