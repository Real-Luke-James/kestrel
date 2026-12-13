/*
 * Preemptive round-robin scheduler for kernel threads (single CPU).
 *
 * A context switch is just "return a different Frame* from isr_dispatch": the
 * interrupt stub restores that thread's registers and irets into it. New
 * threads get a hand-built Frame at the top of their stack. Both the timer
 * tick and `int $0x81` (voluntary yield) take this path with interrupts off.
 */
#include "kernel.h"

#define MAX_THREADS  32
#define STACK_SIZE   (32 * 1024)
#define CANARY       0x57AC4C4E4152595AULL   /* lowest word of every stack */

extern uint8_t boot_stack_bottom[];

typedef struct Thread {
    uint32_t id;
    char name[16];
    TState state;
    Frame *frame;               /* saved context while not running */
    uint8_t *stack;             /* NULL for the boot thread (it uses the boot stack) */
    uint64_t wake_tick;
    uint64_t cpu_ticks;
    void (*entry)(void *);
    void *arg;
    bool idle;
} Thread;

static Thread *table[MAX_THREADS];
static int cur;
static int idle_slot = -1;
static uint32_t next_id;
static bool active;

bool sched_active(void) { return active; }

static void trampoline(void)
{
    Thread *t = table[cur];
    t->entry(t->arg);
    thread_exit();
}

static void idle_main(void *arg)
{
    (void)arg;
    for (;;) __asm__ volatile("sti; hlt" ::: "memory");
}

static int add_thread(const char *name, void (*fn)(void *), void *arg, bool idle)
{
    Thread *t = kzalloc(sizeof(*t));
    uint8_t *stack = kmalloc(STACK_SIZE);
    if (!t || !stack) { kfree(t); kfree(stack); return -1; }

    uint64_t fl = irq_save();
    int slot = -1;
    for (int i = 0; i < MAX_THREADS; i++) if (!table[i]) { slot = i; break; }
    if (slot < 0) { irq_restore(fl); kfree(t); kfree(stack); return -1; }

    *(uint64_t *)stack = CANARY;
    uint64_t top = ((uint64_t)stack + STACK_SIZE) & ~0xFULL;
    ((uint64_t *)top)[-1] = 0;                       /* fake return address: RSP % 16 == 8 at entry */
    Frame *f = (Frame *)(top - 16 - sizeof(Frame));
    memset(f, 0, sizeof(*f));
    f->rip = (uint64_t)trampoline;
    f->cs = SEL_KCODE;
    f->ss = SEL_KDATA;
    f->rflags = 0x202;                               /* IF set */
    f->rsp = top - 8;

    t->id = next_id++;
    kstrlcpy(t->name, name, sizeof(t->name));
    t->state = TS_READY;
    t->frame = f;
    t->stack = stack;
    t->entry = fn;
    t->arg = arg;
    t->idle = idle;
    table[slot] = t;
    if (idle) idle_slot = slot;
    irq_restore(fl);
    return (int)t->id;
}

int thread_create(const char *name, void (*fn)(void *), void *arg)
{
    if (!active) return -1;
    return add_thread(name, fn, arg, false);
}

void sched_init(void)
{
    Thread *t = kzalloc(sizeof(*t));
    if (!t) kpanic("sched: out of memory");
    t->id = next_id++;
    kstrlcpy(t->name, "kmain", sizeof(t->name));
    t->state = TS_RUNNING;
    *(uint64_t *)boot_stack_bottom = CANARY;
    table[0] = t;
    cur = 0;
    if (add_thread("idle", idle_main, NULL, true) < 0) kpanic("sched: cannot create idle thread");
    active = true;
}

Frame *sched_switch(Frame *f, bool from_tick)
{
    Thread *c = table[cur];
    uint64_t *canary = c->stack ? (uint64_t *)c->stack : (uint64_t *)boot_stack_bottom;
    if (*canary != CANARY) kpanic("kernel stack overflow in thread '%s'", c->name);
    c->frame = f;
    if (from_tick) c->cpu_ticks++;
    if (c->state == TS_RUNNING) c->state = TS_READY;

    for (int i = 0; i < MAX_THREADS; i++) {
        Thread *t = table[i];
        if (!t) continue;
        if (t->state == TS_SLEEPING && g_ticks >= t->wake_tick) t->state = TS_READY;
        if (t->state == TS_DEAD && t != c) {         /* never free the stack we are still on */
            kfree(t->stack);
            kfree(t);
            table[i] = NULL;
        }
    }

    int next = -1;
    for (int k = 1; k <= MAX_THREADS; k++) {
        int i = (cur + k) % MAX_THREADS;
        Thread *t = table[i];
        if (t && t->state == TS_READY && !t->idle) { next = i; break; }
    }
    if (next < 0) next = idle_slot;
    if (next < 0 || !table[next]) kpanic("sched: nothing to run");

    cur = next;
    table[cur]->state = TS_RUNNING;
    return table[cur]->frame;
}

void thread_yield(void)
{
    if (active) __asm__ volatile("int $0x81" ::: "memory");
}

void thread_exit(void)
{
    uint64_t fl = irq_save();
    table[cur]->state = TS_DEAD;
    irq_restore(fl);
    thread_yield();
    for (;;) __asm__ volatile("sti; hlt" ::: "memory");   /* never reached: a dead thread is never resumed */
}

void sleep_ms(uint32_t ms)
{
    if (!active) return;
    uint64_t ticks = ((uint64_t)ms * HZ + 999) / 1000;
    if (ticks == 0) ticks = 1;
    uint64_t fl = irq_save();
    table[cur]->wake_tick = g_ticks + ticks;
    table[cur]->state = TS_SLEEPING;
    irq_restore(fl);
    thread_yield();
}

uint32_t thread_self_id(void)
{
    uint64_t fl = irq_save();
    uint32_t id = table[cur]->id;
    irq_restore(fl);
    return id;
}

int thread_list(ThreadInfo *out, int max)
{
    uint64_t fl = irq_save();
    int n = 0;
    for (int i = 0; i < MAX_THREADS && n < max; i++) {
        Thread *t = table[i];
        if (!t) continue;
        out[n].id = t->id;
        kstrlcpy(out[n].name, t->name, sizeof(out[n].name));
        out[n].state = t->state;
        out[n].cpu_ticks = t->cpu_ticks;
        out[n].idle = t->idle;
        n++;
    }
    irq_restore(fl);
    return n;
}
