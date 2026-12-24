// Минимальные флаги для open(2)
#define O_WRONLY 1
#define O_CREAT  0100
#define O_APPEND 02000

// Номера сисколлов Linux i386
#define SYS_exit      1
#define SYS_write     4
#define SYS_open      5
#define SYS_close     6
#define SYS_nanosleep 162

struct timespec {
    long tv_sec;
    long tv_nsec;
};

static inline int syscall1(int num, int a1) {
    int ret;
    __asm__ volatile("int $0x80" : "=a"(ret) : "a"(num), "b"(a1) : "memory");
    return ret;
}

static inline int syscall2(int num, int a1, int a2) {
    int ret;
    __asm__ volatile("int $0x80" : "=a"(ret) : "a"(num), "b"(a1), "c"(a2) : "memory");
    return ret;
}

static inline int syscall3(int num, int a1, int a2, int a3) {
    int ret;
    __asm__ volatile("int $0x80" : "=a"(ret) : "a"(num), "b"(a1), "c"(a2), "d"(a3) : "memory");
    return ret;
}

static int my_strlen(const char *s) {
    int n = 0;
    while (s[n]) n++;
    return n;
}

void _start(void) {
    const char *path = "heartbeat.log";
    const char *msg  = "I am alive!\n";
    int msg_len = my_strlen(msg);

    // Открываем файл (права 0644)
    int fd = syscall3(SYS_open, (int)path, O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd < 0) {
        syscall1(SYS_exit, 1);
    }

    struct timespec req = { 2, 0 }; // 2 секунды, 0 наносекунд

    while (1) {
        syscall3(SYS_write, fd, (int)msg, msg_len);
        syscall2(SYS_nanosleep, (int)&req, 0);
        syscall3(SYS_write, 1, (int)msg, msg_len);
    }

    syscall1(SYS_close, fd);
    syscall1(SYS_exit, 0);
}
