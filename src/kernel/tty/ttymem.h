#ifndef TTYMEM_H
#define TTYMEM_H
// Свои переменные nano/gite/paint/widgets на каждом терминале: по одним и тем же
// виртуальным адресам (секции .ttydata/.ttybss, см. linker.ld) лежат разные страницы.
void ttymem_init();               // при загрузке, до первого запуска редактора
bool ttymem_prepare(int tty);     // выделить копию терминалу; false — нет памяти
void ttymem_activate(int tty);    // подставить копию (из tty_activate)
#endif
