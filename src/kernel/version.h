#ifndef TERMINUS_VERSION_H
#define TERMINUS_VERSION_H

#define OS_BUILD_INFO  __DATE__ " " __TIME__
#define BUILD_NUMBER   60
#define OS_NAME        "TerminusOS"
#define OS_CODENAME    "Pulsar"
#define OS_VERSION     "5.0p"
#define OS_RELEASE     "5p"
#define OS_ARCH        "i386"
#define _STR(x)        #x
#define STR(x)         _STR(x)

#define OS_WELCOME_MSG "Welcome to " OS_NAME " " OS_VERSION " " OS_CODENAME " #" STR(BUILD_NUMBER) "!"

static const char* OS_UPDATES[] = {
    "Preemptive multitasking & 4 virtual terminals (Ctrl+F1..F4)",
    "16-bit color (RGB565) graphics support",
    "Improved Linux i386/i686 ABI compatibility",
    "Unified terminus.h header & project reorganization",
    "1st Anniversary Release — Pulsar",
    nullptr
};

#endif