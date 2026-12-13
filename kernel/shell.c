/*
 * Shell core: line editor (cursor movement, history, tab completion), tokenizer,
 * and the read-eval loop. Redrawing uses only relative cursor movement, so the
 * same bytes drive the framebuffer console and a serial terminal identically,
 * even when the line wraps or the screen scrolls.
 */
#include "shell.h"

#define LINE_MAX   256
#define HIST_MAX   16
#define MAX_ARGS   16
#define PROMPT     "\x1b[1;32mkestrel\x1b[0m:\x1b[1;34m~\x1b[0m$ "
#define PROMPT_VIS 11   /* visible width of PROMPT */

static char hist[HIST_MAX][LINE_MAX];
static int hist_count;            /* total entries ever added */

static uint32_t term_cols(void)
{
    uint32_t c, r;
    con_get_size(&c, &r);
    return c ? c : 80;
}

static void put(const char *s) { kwrite(s, strlen(s)); }

static void put_move(char dir, uint32_t n)
{
    if (!n) return;
    char b[16];
    int l = ksnprintf(b, sizeof(b), "\x1b[%u%c", n, dir);
    kwrite(b, (size_t)l);
}

/* Move the cursor from buffer index `from` to index `to` using relative motion. */
static void move_idx(uint32_t from, uint32_t to)
{
    uint32_t cols = term_cols();
    uint32_t r1 = (PROMPT_VIS + from) / cols, c1 = (PROMPT_VIS + from) % cols;
    uint32_t r2 = (PROMPT_VIS + to) / cols, c2 = (PROMPT_VIS + to) % cols;
    if (r2 < r1) put_move('A', r1 - r2);
    else if (r2 > r1) put_move('B', r2 - r1);
    if (r1 != r2 || c1 != c2) {
        if (r1 != r2) put("\r");
        if (r1 != r2) put_move('C', c2);
        else if (c2 > c1) put_move('C', c2 - c1);
        else put_move('D', c1 - c2);
    }
}

/* Reprint the whole edit buffer; the cursor is currently at index `at`, and ends at `new_pos`. */
static void redraw(const char *buf, uint32_t len, uint32_t at, uint32_t new_pos)
{
    move_idx(at, 0);
    kwrite(buf, len);
    put("\x1b[J");
    move_idx(len, new_pos);
}

static void hist_add(const char *line)
{
    if (!*line) return;
    int last = (hist_count - 1) % HIST_MAX;
    if (hist_count > 0 && !strcmp(hist[last], line)) return;
    kstrlcpy(hist[hist_count % HIST_MAX], line, LINE_MAX);
    hist_count++;
}

void shell_history_print(void)
{
    int first = hist_count > HIST_MAX ? hist_count - HIST_MAX : 0;
    for (int i = first; i < hist_count; i++) kprintf("%4d  %s\n", i + 1, hist[i % HIST_MAX]);
}

/* ---- tab completion (command names) ---- */
static uint32_t complete(char *buf, uint32_t len, uint32_t pos)
{
    for (uint32_t i = 0; i < pos; i++) if (buf[i] == ' ') return pos;   /* only the first word */
    const char *match[64];
    int n = 0;
    for (int i = 0; i < cmds_count && n < 64; i++)
        if (!strncmp(cmds_table[i].name, buf, pos)) match[n++] = cmds_table[i].name;
    if (n == 0) return pos;

    if (n == 1) {
        const char *m = match[0];
        uint32_t ml = (uint32_t)strlen(m);
        if (len + (ml - pos) + 1 >= LINE_MAX) return pos;
        memmove(buf + ml + 1, buf + pos, len - pos + 1);
        memcpy(buf, m, ml);
        buf[ml] = ' ';
        return ml + 1;
    }
    /* several matches: extend to the common prefix, or list them */
    uint32_t common = (uint32_t)strlen(match[0]);
    for (int i = 1; i < n; i++) {
        uint32_t k = 0;
        while (k < common && match[i][k] == match[0][k]) k++;
        common = k;
    }
    if (common > pos && len + (common - pos) < LINE_MAX) {
        memmove(buf + common, buf + pos, len - pos + 1);
        memcpy(buf, match[0], common);
        return common;
    }
    return 0xFFFFFFFFu;   /* signal: list matches */
}

/* Returns the line length, always NUL-terminated. */
static uint32_t readline(char *buf)
{
    uint32_t len = 0, pos = 0;
    int hist_view = hist_count;      /* == hist_count means "the line being edited" */
    char saved[LINE_MAX] = "";
    buf[0] = 0;

    for (;;) {
        int k = input_getkey();
        switch (k) {
        case '\n':
            move_idx(pos, len);
            put("\n");
            buf[len] = 0;
            return len;
        case 3:                                  /* Ctrl-C */
            move_idx(pos, len);
            put("^C\n");
            buf[0] = 0;
            return 0;
        case 12: {                               /* Ctrl-L: clear, reprint prompt and line */
            con_clear();
            put("\x1b[2J" "\x1b[H" PROMPT);
            kwrite(buf, len);
            move_idx(len, pos);
            break;
        }
        case '\b':
            if (pos > 0) {
                memmove(buf + pos - 1, buf + pos, len - pos + 1);
                len--; pos--;
                if (pos == len && (PROMPT_VIS + pos + 1) % term_cols() != 0) put("\b \b");
                else redraw(buf, len, pos + 1, pos);
            }
            break;
        case KEY_DELETE:
            if (pos < len) {
                memmove(buf + pos, buf + pos + 1, len - pos);
                len--;
                redraw(buf, len, pos, pos);
            }
            break;
        case KEY_LEFT: case 2:
            if (pos > 0) { move_idx(pos, pos - 1); pos--; }
            break;
        case KEY_RIGHT: case 6:
            if (pos < len) { move_idx(pos, pos + 1); pos++; }
            break;
        case KEY_HOME: case 1:
            move_idx(pos, 0); pos = 0;
            break;
        case KEY_END: case 5:
            move_idx(pos, len); pos = len;
            break;
        case 21:                                 /* Ctrl-U: kill line */
            if (len) { uint32_t at = pos; buf[0] = 0; len = pos = 0; redraw(buf, 0, at, 0); }
            break;
        case 11:                                 /* Ctrl-K: kill to end */
            if (pos < len) { buf[pos] = 0; len = pos; redraw(buf, len, pos, pos); }
            break;
        case 23: {                               /* Ctrl-W: delete previous word */
            uint32_t s = pos;
            while (s > 0 && buf[s - 1] == ' ') s--;
            while (s > 0 && buf[s - 1] != ' ') s--;
            if (s < pos) {
                memmove(buf + s, buf + pos, len - pos + 1);
                len -= pos - s;
                uint32_t at = pos;
                pos = s;
                redraw(buf, len, at, pos);
            }
            break;
        }
        case KEY_UP: case KEY_DOWN: {
            int oldest = hist_count > HIST_MAX ? hist_count - HIST_MAX : 0;
            int nv = hist_view + (k == KEY_UP ? -1 : 1);
            if (nv < oldest || nv > hist_count) break;
            if (hist_view == hist_count) kstrlcpy(saved, buf, LINE_MAX);
            hist_view = nv;
            const char *src = hist_view == hist_count ? saved : hist[hist_view % HIST_MAX];
            uint32_t at = pos;
            len = (uint32_t)kstrlcpy(buf, src, LINE_MAX);
            if (len >= LINE_MAX) len = LINE_MAX - 1;
            pos = len;
            redraw(buf, len, at, pos);
            break;
        }
        case '\t': {
            uint32_t at = pos;
            uint32_t np = complete(buf, len, pos);
            if (np == 0xFFFFFFFFu) {             /* list candidates, then redraw the prompt */
                move_idx(pos, len);
                put("\n");
                for (int i = 0; i < cmds_count; i++)
                    if (!strncmp(cmds_table[i].name, buf, pos)) kprintf("%s  ", cmds_table[i].name);
                put("\n" PROMPT);
                kwrite(buf, len);
                move_idx(len, pos);
            } else if (np != pos || strlen(buf) != len) {
                len = (uint32_t)strlen(buf);
                pos = np;
                redraw(buf, len, at, pos);
            }
            break;
        }
        default:
            if (k >= 0x20 && k <= 0x7E && len < LINE_MAX - 1) {
                memmove(buf + pos + 1, buf + pos, len - pos + 1);
                buf[pos] = (char)k;
                len++; pos++;
                if (pos == len && (PROMPT_VIS + pos) % term_cols() != 0) {
                    char c = (char)k;
                    kwrite(&c, 1);
                } else {
                    redraw(buf, len, pos - 1, pos);
                }
            }
            break;
        }
    }
}

static int tokenize(char *line, char **argv)
{
    int argc = 0;
    char *p = line;
    while (*p && argc < MAX_ARGS) {
        while (*p == ' ') p++;
        if (!*p) break;
        char q = 0;
        if (*p == '"' || *p == '\'') q = *p++;
        argv[argc++] = p;
        while (*p && (q ? *p != q : *p != ' ')) p++;
        if (*p) *p++ = 0;
    }
    return argc;
}

static void execute(char *line)
{
    char *argv[MAX_ARGS];
    int argc = tokenize(line, argv);
    if (argc == 0) return;
    for (int i = 0; i < cmds_count; i++) {
        if (!strcmp(argv[0], cmds_table[i].name)) {
            cmds_table[i].fn(argc, argv);
            return;
        }
    }
    kprintf("kestrel: command not found: %s  (try 'help')\n", argv[0]);
}

void shell_run(void)
{
    char line[LINE_MAX];
    for (;;) {
        uint32_t col, row;
        con_get_pos(&col, &row);
        if (con_ready() && col != 0) put("\n");
        put(PROMPT);
        readline(line);
        char copy[LINE_MAX];
        kstrlcpy(copy, line, sizeof(copy));
        hist_add(copy);
        execute(line);
    }
}
