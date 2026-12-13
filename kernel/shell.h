/* Shell internals shared between shell.c and the command files. */
#ifndef KESTREL_SHELL_H
#define KESTREL_SHELL_H

#include "kernel.h"

typedef int (*cmd_fn)(int argc, char **argv);
typedef struct {
    const char *name;
    cmd_fn fn;
    const char *usage;   /* argument synopsis, may be "" */
    const char *help;    /* one-line description */
} Command;

extern const Command cmds_table[];
extern const int cmds_count;

void shell_history_print(void);

/* cmds_info.c */
int cmd_mem(int argc, char **argv);
int cmd_memmap(int argc, char **argv);
int cmd_cpuinfo(int argc, char **argv);
int cmd_lspci(int argc, char **argv);
int cmd_acpi(int argc, char **argv);
int cmd_fb(int argc, char **argv);
int cmd_uefi(int argc, char **argv);
int cmd_ps(int argc, char **argv);
/* cmds_dev.c */
int cmd_hexdump(int argc, char **argv);
int cmd_demo(int argc, char **argv);
int cmd_crash(int argc, char **argv);
int cmd_heaptest(int argc, char **argv);

#endif
