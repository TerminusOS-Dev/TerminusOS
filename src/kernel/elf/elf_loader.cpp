#include "terminus.h"

#define MAX_ARGS 64

extern "C" uint8_t _kernel_end[];

#define ELF_MAX_FILE_SIZE  (32u * 1024u * 1024u)

#define AT_NULL     0
#define AT_PHDR     3
#define AT_PHENT    4
#define AT_PHNUM    5
#define AT_PAGESZ   6
#define AT_BASE     7
#define AT_ENTRY    9
#define AT_UID      11
#define AT_EUID     12
#define AT_GID      13
#define AT_EGID     14
#define AT_PLATFORM 15
#define AT_HWCAP    16
#define AT_CLKTCK   17
#define AT_SECURE   23
#define AT_RANDOM   25

static uint32_t g_mem_upper_kb = 0;
extern "C" void elf_set_mem_upper_kb(uint32_t kb) { g_mem_upper_kb = kb; }

static uint32_t mem_end_bytes() {
    if (g_mem_upper_kb == 0) return 0;
    return 0x100000u + g_mem_upper_kb * 1024u;
}

static AddressSpace* g_loading_space = nullptr; // пока elf_spawn строит новую программу

// Доступно из syscall.cpp для sys_brk и sys_mmap2
AddressSpace* elf_current_address_space() {
    return g_loading_space ? g_loading_space : task_current()->space;
}

extern "C" void __attribute__((noreturn)) elf_request_exit(int code) {
    task_exit(code);
}

bool g_elf_debug = false;

void __attribute__((noreturn)) elf_fault_exit(const char* what, uint32_t eip, uint32_t cr2) {
    Task* t = task_current();
    t->fault = what;
    t->signal = 11;
    t->fault_eip = eip;
    t->fault_cr2 = cr2;
    task_exit(139); // 128+SIGSEGV
}

static void dprint(const char* s)   { if (g_elf_debug) print(s); }
static void dprintln(const char* s) { if (g_elf_debug) println(s); }

static void print_hex_always(uint32_t v) {
    print("0x");
    for (int i = 7; i >= 0; i--) {
        uint8_t n = (v >> (i * 4)) & 0xF;
        print_char(n < 10 ? (char)('0' + n) : (char)('A' + n - 10));
    }
}

static void dprint_hex(uint32_t v) {
    if (!g_elf_debug) return;
    print_hex_always(v);
}

// Загрузка ELF-файла с FAT32 по абсолютному или относительному пути
static uint8_t* read_elf_file(const char* path, uint32_t* out_size) {
    uint32_t saved_dir = current_dir_cluster;
    char leaf[128];
    const char* name = path;

    if (path[0] == '/') {
        uint32_t dir = 2;
        if (!fat32_resolve_path(path, &dir, leaf)) {
            return nullptr;
        }
        current_dir_cluster = dir;
        name = leaf;
    }

    FAT32_FindResult res = fat32_find_entry(name, 0x00);
    current_dir_cluster = saved_dir;

    if (!res.found) return nullptr;
    uint32_t size = res.entry.file_size;
    if (size < sizeof(Elf32_Ehdr) || size > ELF_MAX_FILE_SIZE) return nullptr;

    uint8_t* buf = (uint8_t*)kmalloc(size);
    if (!buf) return nullptr;

    uint32_t cluster = FAT32_GET_CLUSTER(&res.entry);
    uint32_t got = fat32_read_file_to_buffer(cluster, size, buf, size);
    if (got < sizeof(Elf32_Ehdr)) {
        kfree(buf);
        return nullptr;
    }
    *out_size = size;
    return buf;
}

static bool validate_elf32_i386(const Elf32_Ehdr* eh, uint32_t size, bool allow_exec) {
    if (!(eh->e_ident[0] == 0x7F && eh->e_ident[1] == 'E' &&
          eh->e_ident[2] == 'L'  && eh->e_ident[3] == 'F')) return false;
    if (eh->e_ident[4] != 1) return false; // ELFCLASS32
    if (eh->e_machine != EM_386) return false;
    if (eh->e_type != ET_DYN && !(allow_exec && eh->e_type == ET_EXEC)) return false;
    if (eh->e_phoff + (uint32_t)eh->e_phnum * sizeof(Elf32_Phdr) > size) return false;
    return true;
}

struct LoadedElf {
    uint32_t load_bias;     // смещение, прибавляемое к p_vaddr и e_entry
    uint32_t base_vaddr;    // минимальный виртуальный адрес первого PT_LOAD
    uint32_t max_vaddr;     // конец последнего PT_LOAD (для brk)
    uint32_t entry;         // виртуальный адрес точки входа
    uint32_t phdr_vaddr;    // виртуальный адрес таблицы Phdr
    uint32_t dyn_vaddr;     // виртуальный адрес PT_DYNAMIC (0 если нет)
    uint32_t dyn_size;
};

// Общий маппер сегментов PT_LOAD в виртуальное пространство (аналог elf_map / load_elf_interp в Linux)
static bool map_elf_segments(AddressSpace* space, const uint8_t* filebuf, uint32_t filesize,
                             uint32_t va_hint, LoadedElf* out) {
    const Elf32_Ehdr* eh = (const Elf32_Ehdr*)filebuf;
    const Elf32_Phdr* ph = (const Elf32_Phdr*)(filebuf + eh->e_phoff);

    uint32_t min_vaddr = 0xFFFFFFFFu;
    uint32_t max_vaddr = 0;
    uint32_t max_align = PAGE_SIZE;
    bool has_load = false;

    for (int i = 0; i < eh->e_phnum; i++) {
        if (ph[i].p_type != PT_LOAD) continue;
        if (ph[i].p_offset + ph[i].p_filesz > filesize) return false;
        if (ph[i].p_memsz < ph[i].p_filesz) return false;

        uint32_t seg_start = PAGE_DOWN(ph[i].p_vaddr);
        uint32_t seg_end   = PAGE_UP(ph[i].p_vaddr + ph[i].p_memsz);
        if (seg_start < min_vaddr) min_vaddr = seg_start;
        if (seg_end   > max_vaddr) max_vaddr = seg_end;
        if (ph[i].p_align > max_align) max_align = ph[i].p_align;
        has_load = true;
    }
    if (!has_load) return false;

    uint32_t total_size = max_vaddr - min_vaddr;
    uint32_t load_bias  = 0;

    if (eh->e_type == ET_DYN) {
        // Динамический/PIE ELF: выделяем свободное виртуальное окно по подсказке va_hint
        uint32_t base = vmm_find_free_va(space, va_hint, total_size, max_align);
        if (!base) return false;
        load_bias = base - min_vaddr;
    } else {
        // Классический ET_EXEC: грузится ровно по своим p_vaddr (напр. 0x08048000)
        if (min_vaddr < USER_VA_MIN) return false;
        load_bias = 0;
    }

    out->load_bias  = load_bias;
    out->base_vaddr = min_vaddr + load_bias;
    out->max_vaddr  = 0;
    out->entry      = eh->e_entry + load_bias;
    out->phdr_vaddr = 0;
    out->dyn_vaddr  = 0;
    out->dyn_size   = 0;

    for (int i = 0; i < eh->e_phnum; i++) {
        if (ph[i].p_type == PT_PHDR) {
            out->phdr_vaddr = ph[i].p_vaddr + load_bias;
        } else if (ph[i].p_type == PT_DYNAMIC) {
            out->dyn_vaddr = ph[i].p_vaddr + load_bias;
            out->dyn_size  = ph[i].p_memsz;
        }

        if (ph[i].p_type != PT_LOAD) continue;

        uint32_t va = ph[i].p_vaddr + load_bias;
        if (!vmm_map_range(space, va, ph[i].p_memsz, PAGE_USER | PAGE_RW, true)) {
            return false;
        }

        uint8_t* dst = (uint8_t*)va;
        const uint8_t* src = filebuf + ph[i].p_offset;
        for (uint32_t k = 0; k < ph[i].p_filesz; k++) dst[k] = src[k];
        for (uint32_t k = ph[i].p_filesz; k < ph[i].p_memsz; k++) dst[k] = 0; // хвост .bss
        // Остаток [p_filesz .. p_memsz) уже занулён через zero_fill = true

        uint32_t seg_end = va + ph[i].p_memsz;
        if (seg_end > out->max_vaddr) out->max_vaddr = seg_end;
    }

    // Если отдельного PT_PHDR не было, берём таблицу Phdr из первого сегмента (p_offset == 0)
    if (out->phdr_vaddr == 0) {
        for (int i = 0; i < eh->e_phnum; i++) {
            if (ph[i].p_type == PT_LOAD &&
                eh->e_phoff >= ph[i].p_offset &&
                eh->e_phoff < ph[i].p_offset + ph[i].p_filesz) {
                out->phdr_vaddr = load_bias + ph[i].p_vaddr + (eh->e_phoff - ph[i].p_offset);
                break;
            }
        }
    }
    return true;
}

// Загрузка динамического линковщика из PT_INTERP (аналог load_elf_interp в Linux)
static bool load_elf_interp(AddressSpace* space, const char* interp_path, LoadedElf* out_interp) {
    uint32_t isize = 0;
    uint8_t* ibuf = read_elf_file(interp_path, &isize);
    if (!ibuf) {
        print("elf: missing PT_INTERP: ");
        println(interp_path);
        return false;
    }

    const Elf32_Ehdr* eh = (const Elf32_Ehdr*)ibuf;
    if (!validate_elf32_i386(eh, isize, true)) {
        println("elf: invalid PT_INTERP ELF");
        kfree(ibuf);
        return false;
    }

    bool ok = map_elf_segments(space, ibuf, isize, USER_INTERP_BASE, out_interp);
    kfree(ibuf);
    return ok;
}

// Если собран static-PIE (ET_DYN без PT_INTERP), но без self-relocate стартапа,
// применяем R_386_RELATIVE из PT_DYNAMIC прямо в ядре.
static void apply_static_pie_relocs(const LoadedElf* img) {
    if (img->load_bias == 0 || img->dyn_vaddr == 0 || img->dyn_size == 0) return;

    const Elf32_Dyn* dyn = (const Elf32_Dyn*)img->dyn_vaddr;
    uint32_t count = img->dyn_size / sizeof(Elf32_Dyn);

    uint32_t rel_addr = 0;
    uint32_t rel_sz   = 0;
    uint32_t rel_ent  = sizeof(Elf32_Rel);

    for (uint32_t i = 0; i < count; i++) {
        if (dyn[i].d_tag == DT_NULL) break;
        if (dyn[i].d_tag == DT_REL)    rel_addr = dyn[i].d_un.d_ptr;
        if (dyn[i].d_tag == DT_RELSZ)  rel_sz   = dyn[i].d_un.d_val;
        if (dyn[i].d_tag == DT_RELENT) rel_ent  = dyn[i].d_un.d_val;
    }

    if (!rel_addr || !rel_sz || rel_ent < sizeof(Elf32_Rel)) return;

    // В старых линковщиках d_ptr уже релоцирован или нет — проверяем диапазон
    uint32_t table_va = (rel_addr < img->base_vaddr) ? (rel_addr + img->load_bias) : rel_addr;
    uint32_t nrels = rel_sz / rel_ent;

    for (uint32_t i = 0; i < nrels; i++) {
        const Elf32_Rel* r = (const Elf32_Rel*)(table_va + i * rel_ent);
        if (ELF32_R_TYPE(r->r_info) == R_386_RELATIVE) {
            uint32_t* target = (uint32_t*)(img->load_bias + r->r_offset);
            *target += img->load_bias;
        }
    }
}

struct Image { AddressSpace* space; uint32_t eip, esp; };

// Строит адресное пространство программы. brk/mmap пишутся в текущую SysState,
// дескрипторы не трогаются. CR3 после успеха указывает на новое пространство.
static int load_image(const char* filename, int argc, const char* const* argv,
                      int envc, const char* const* envp, bool debug, bool quiet, Image* out) {
    g_elf_debug = debug;
    dprintln("elf: looking up file...");

    uint32_t mend = mem_end_bytes();
    vmm_init(mend);

    uint32_t size = 0;
    uint8_t* filebuf = read_elf_file(filename, &size);
    if (!filebuf) {
        if (!quiet) println("elf: file not found or bad size");
        return -2; // ENOENT
    }

    Elf32_Ehdr* eh = (Elf32_Ehdr*)filebuf;
    if (!validate_elf32_i386(eh, size, true)) {
        println("elf: invalid ELF32 i386 binary");
        kfree(filebuf);
        return -1;
    }

    // Ищем PT_INTERP до переключения адресного пространства
    char interp_path[128];
    bool has_interp = false;
    Elf32_Phdr* ph = (Elf32_Phdr*)(filebuf + eh->e_phoff);

    for (int i = 0; i < eh->e_phnum; i++) {
        if (ph[i].p_type == PT_INTERP) {
            if (ph[i].p_filesz == 0 || ph[i].p_filesz >= sizeof(interp_path) ||
                ph[i].p_offset + ph[i].p_filesz > size) {
                println("elf: corrupt PT_INTERP");
                kfree(filebuf);
                return -1;
            }
            const char* p = (const char*)(filebuf + ph[i].p_offset);
            for (uint32_t k = 0; k < ph[i].p_filesz; k++) interp_path[k] = p[k];
            interp_path[ph[i].p_filesz] = 0;
            has_interp = true;
            break;
        }
    }

    uint16_t saved_phnum   = eh->e_phnum;
    uint16_t saved_phentsz = eh->e_phentsize;

    // Создаём изолированное виртуальное адресное пространство процесса
    AddressSpace* space = vmm_create_user_space();
    if (!space) {
        println("elf: failed to create virtual address space");
        kfree(filebuf);
        return -1;
    }

    g_loading_space = space;
    vmm_switch_space(space);

    LoadedElf main_img;
    if (!map_elf_segments(space, filebuf, size, USER_ET_DYN_BASE, &main_img)) {
        println("elf: failed to map main PT_LOAD segments");
        kfree(filebuf);
        vmm_destroy_user_space(space);
        return -1;
    }

    kfree(filebuf);

    if (g_elf_debug) {
        print("elf: base=");  dprint_hex(main_img.base_vaddr);
        print(" bias=");      dprint_hex(main_img.load_bias);
        print(" entry=");     dprint_hex(main_img.entry);
        println("");
    }

    // Загружаем динамический линковщик, если есть PT_INTERP
    LoadedElf interp_img;
    uint32_t at_base   = 0;
    uint32_t start_eip = main_img.entry;

    if (has_interp) {
        if (g_elf_debug) { print("elf: interp="); println(interp_path); }
        if (!load_elf_interp(space, interp_path, &interp_img)) {
            vmm_destroy_user_space(space);
                return -1;
        }
        at_base   = interp_img.base_vaddr;
        start_eip = interp_img.entry; // управление сначала идёт в ld.so!
        if (g_elf_debug) {
            print("elf: interp_base=");  dprint_hex(at_base);
            print(" interp_entry="); dprint_hex(start_eip);
            println("");
        }
    } else if (main_img.load_bias != 0) {
        // Static PIE без PT_INTERP
        apply_static_pie_relocs(&main_img);
    }

    // Мапим виртуальный стек вверху userland [USER_STACK_TOP - USER_STACK_SIZE .. USER_STACK_TOP)
    uint32_t stack_bottom = USER_STACK_TOP - USER_STACK_SIZE;
    if (!vmm_map_range(space, stack_bottom, USER_STACK_SIZE, PAGE_USER | PAGE_RW, true)) {
        println("elf: out of memory for user stack");
        vmm_destroy_user_space(space);
        return -1;
    }

    syscall_set_mem_ceiling(USER_MMAP_TOP);
    syscall_set_program_break(main_img.max_vaddr);

    uint8_t* top = (uint8_t*)USER_STACK_TOP;
    char* argv_ptrs[MAX_ARGS];
    char* env_ptrs[MAX_ARGS];
    auto push = [&](const char* str) {
        int n = 0; while (str[n]) n++;
        top -= n + 1;
        for (int i = 0; i <= n; i++) top[i] = (uint8_t)str[i];
        return (char*)top;
    };
    for (int i = 0; i < argc; i++) argv_ptrs[i] = push(argv[i]);
    for (int i = 0; i < envc; i++) env_ptrs[i] = push(envp[i]);

    top -= 16;
    uint8_t* randbytes = top;
    for (int i = 0; i < 16; i++) randbytes[i] = (uint8_t)(0x55 ^ i);

    static const char platform_str[] = "i686";
    top -= sizeof(platform_str);
    uint8_t* platform = top;
    for (uint32_t i = 0; i < sizeof(platform_str); i++) platform[i] = (uint8_t)platform_str[i];

    int words = 1 + argc + 1 + envc + 1 + 2 * 16;
    uint32_t aligned = (uint32_t)top & ~0xFu;
    uint32_t* sp = (uint32_t*)aligned;
    sp -= words;
    sp = (uint32_t*)((uint32_t)sp & ~0xFu);

    uint32_t* w = sp;
    *w++ = (uint32_t)argc;
    for (int i = 0; i < argc; i++) *w++ = (uint32_t)argv_ptrs[i];
    *w++ = 0; // argv NULL
    for (int i = 0; i < envc; i++) *w++ = (uint32_t)env_ptrs[i];
    *w++ = 0; // envp NULL
    *w++ = AT_PHDR;     *w++ = main_img.phdr_vaddr;
    *w++ = AT_PHENT;    *w++ = saved_phentsz;
    *w++ = AT_PHNUM;    *w++ = saved_phnum;
    *w++ = AT_PAGESZ;   *w++ = PAGE_SIZE;
    *w++ = AT_BASE;     *w++ = at_base;          // база ld.so (0 для статики)
    *w++ = AT_ENTRY;    *w++ = main_img.entry;   // точка входа программы (ld.so прыгнет сюда)
    *w++ = AT_UID;      *w++ = 0;
    *w++ = AT_EUID;     *w++ = 0;
    *w++ = AT_GID;      *w++ = 0;
    *w++ = AT_EGID;     *w++ = 0;
    *w++ = AT_SECURE;   *w++ = 0;
    *w++ = AT_RANDOM;   *w++ = (uint32_t)randbytes;
    *w++ = AT_HWCAP;    *w++ = 0;
    *w++ = AT_CLKTCK;   *w++ = 100;
    *w++ = AT_PLATFORM; *w++ = (uint32_t)platform;
    *w++ = AT_NULL;     *w++ = 0;

    out->space = space;
    out->eip = start_eip;
    out->esp = (uint32_t)sp;
    return 0;
}

static void report_end(Task* t) {
    if (!t->fault) return;
    print("\nrun: "); print(t->fault);
    print(" eip="); print_hex_always(t->fault_eip);
    print(" cr2="); print_hex_always(t->fault_cr2);
    println("");
}

static void set_name(Task* t, const char* path) {
    int i = 0;
    for (; path[i] && i < 127; i++) t->exe[i] = path[i];
    t->exe[i] = 0;
    for (i = 0; path[i] && i < 31; i++) t->name[i] = path[i];
    t->name[i] = 0;
}

int elf_spawn(const char* filename, bool debug, const char* args_tail, bool background) {
    Task* t = task_alloc(filename);
    if (!t) { println("run: too many tasks"); return -1; }
    t->background = background;
    set_name(t, filename);

    // argv: имя программы + слова из args_tail
    static char words[256];
    const char* argv[MAX_ARGS];
    int argc = 0, n = 0;
    argv[argc++] = filename;
    for (const char* p = args_tail; p && *p && argc < MAX_ARGS && n < 255;) {
        while (*p == ' ') p++;
        if (!*p) break;
        argv[argc++] = words + n;
        while (*p && *p != ' ' && n < 255) words[n++] = *p++;
        words[n++] = 0;
    }

    // Загрузка идёт от имени шелла, но с таблицей файлов/brk новой задачи.
    // Ядро не вытесняется, поэтому посреди загрузки переключения не будет.
    bool old_debug = g_elf_debug;
    syscall_select(t->slot);
    syscall_reset_fds();
    Image img;
    int r = load_image(filename, argc, argv, 0, nullptr, debug, false, &img);
    g_loading_space = nullptr;
    syscall_select(task_current()->slot);
    vmm_switch_kernel();
    g_elf_debug = old_debug;
    if (r != 0) { task_release(t); return -1; }
    t->space = img.space;
    t->debug = debug;
    task_start(t, img.eip, img.esp);
    return t->pid;
}

int elf_sys_fork(TrapFrame* f, uint32_t flags, uint32_t child_stack) {
    Task* me = task_current();
    if (flags & 0x10000) return -38;                  // CLONE_THREAD: потоков пока нет
    Task* c = task_alloc(me->name);
    if (!c) return -11;                               // EAGAIN
    AddressSpace* space = vmm_clone_user_space(me->space);
    if (!space) return -12;                           // ENOMEM
    c->space = space;
    c->debug = me->debug;
    c->ppid = me->pid;
    for (int i = 0; i < 128; i++) c->exe[i] = me->exe[i];
    me->forked = true;
    gdt_save_tls(c->tls);
    task_save_fpu(c);
    syscall_fork(c->slot);

    TrapFrame child = *f;
    child.eax = 0;
    if (child_stack) child.user_esp = child_stack;
    task_start_frame(c, &child);
    return c->pid;
}

// Копирует argv/envp из памяти программы в ядро; -1 — не помещается
static int copy_strings(const char* const* src, const char** dst, char* pool, int* used, int size) {
    int n = 0;
    for (; src && src[n]; n++) {
        if (n >= MAX_ARGS) return -1;
        dst[n] = pool + *used;
        const char* p = src[n];
        do {
            if (*used >= size) return -1;
            pool[(*used)++] = *p;
        } while (*p++);
    }
    return n;
}

static bool starts(const char* s, const char* prefix) {
    while (*prefix) if (*s++ != *prefix++) return false;
    return true;
}

int elf_sys_execve(TrapFrame* f) {
    Task* me = task_current();
    const char* upath = (const char*)f->ebx;
    if (!upath) return -14;                           // EFAULT
    const int POOL = 16 * 1024;
    char* pool = (char*)kmalloc(POOL);
    if (!pool) return -12;
    const char* argv[MAX_ARGS];
    const char* envp[MAX_ARGS];
    int used = 0;
    char path[128];
    int i = 0;
    while (upath[i] && i < 127) { path[i] = upath[i]; i++; }
    path[i] = 0;
    int argc = copy_strings((const char* const*)f->ecx, argv, pool, &used, POOL);
    int envc = copy_strings((const char* const*)f->edx, envp, pool, &used, POOL);
    if (argc < 0 || envc < 0) { kfree(pool); return -7; }   // E2BIG

    const char* file = path;
    if (starts(file, "./")) file += 2;
    if (starts(file, "/proc/self/exe")) file = me->exe;

    AddressSpace* old = me->space;
    Image img;
    int r = load_image(file, argc, argv, envc, envp, me->debug, true, &img);
    if (r == -2 && (starts(path, "/bin/") || starts(path, "/sbin/") ||
                    starts(path, "/usr/bin/") || starts(path, "/usr/sbin/"))) {
        // апплет busybox: тот же файл, команда — в argv[0]
        const char* base = me->exe;
        for (const char* p = me->exe; *p; p++) if (*p == '/') base = p + 1;
        if (starts(base, "busybox")) {
            file = me->exe;
            r = load_image(file, argc, argv, envc, envp, me->debug, true, &img);
        }
    }
    g_loading_space = nullptr;
    if (r != 0) {
        vmm_switch_space(old);
        kfree(pool);
        return r == -2 ? -2 : -8;                     // ENOENT / ENOEXEC
    }

    // Назад дороги нет: заменяем образ
    char name[128];
    for (i = 0; file[i] && i < 127; i++) name[i] = file[i];
    name[i] = 0;
    set_name(me, name);
    kfree(pool);
    me->space = img.space;
    vmm_destroy_user_space(old);                      // переключает CR3 на ядро
    vmm_switch_space(img.space);
    me->forked = false;
    static const uint8_t no_tls[24] = {0};
    gdt_load_tls(no_tls);
    task_reset_fpu();
    syscall_exec();

    f->gs = 0;
    f->ds = f->es = f->fs = 0x23;
    f->edi = f->esi = f->ebp = f->ebx = f->edx = f->ecx = 0;
    f->eip = img.eip;
    f->user_esp = img.esp;
    f->eflags = 0x202;
    return 0;
}

int elf_sys_wait(int pid, int* status, int options) {
    Task* me = task_current();
    for (;;) {
        bool have = false;
        for (int i = SHELL_TASKS; i < MAX_TASKS; i++) {
            Task* c = task_slot(i);
            if (c->state == T_FREE || c->ppid != me->pid) continue;
            if (pid > 0 && c->pid != pid) continue;
            have = true;
            if (c->state != T_ZOMBIE) continue;
            int got = c->pid;
            if (status) *status = c->signal ? c->signal : (c->exit_code & 0xFF) << 8;
            task_release(c);
            return got;
        }
        if (!have) return -10;                        // ECHILD
        if (options & 1) return 0;                    // WNOHANG
        __asm__ volatile("sti");
        task_wait_irq();
        task_check_kill();
    }
}

int elf_wait(int pid) {
    Task* t = task_find(pid);
    if (!t) return -1;
    task_set_foreground(pid);
    while (t->state != T_ZOMBIE) task_wait_irq();
    task_set_foreground(0);
    report_end(t);
    int code = t->exit_code;
    if (code == 130) print("^C");
    task_release(t);
    return code;
}

void elf_reap_background() {
    for (int i = SHELL_TASKS; i < MAX_TASKS; i++) {
        Task* t = task_slot(i);
        if (t->state != T_ZOMBIE || t->ppid) continue;           // детей программ ждёт родитель
        if (t->orphan) { task_release(t); continue; }
        if (!t->background || t->tty != task_current()->tty) continue;
        report_end(t);
        print("["); 
        char b[12]; int n = 0; uint32_t v = (uint32_t)t->pid;
        do { b[n++] = (char)('0' + v % 10); v /= 10; } while (v);
        while (n) print_char(b[--n]);
        print("] done: "); println(t->name);
        task_release(t);
    }
}

int elf_run(const char* filename, bool debug, const char* args_tail) {
    int pid = elf_spawn(filename, debug, args_tail, false);
    return pid < 0 ? -1 : elf_wait(pid);
}
