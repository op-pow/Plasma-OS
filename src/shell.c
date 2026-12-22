/* PlasmaOS - interactive shell: prompt, line editor, history, dispatch. */
#include "plasma.h"

#define HIST_MAX 32
#define HIST_LEN 256

static CHAR16 hist[HIST_MAX][HIST_LEN];
static int hist_count;
static int hist_next;

void shell_history_add(const CHAR16 *line)
{
    if (!line || !*line) return;
    if (hist_count > 0) {
        int last = (hist_next + HIST_MAX - 1) % HIST_MAX;
        if (wstrcmp(hist[last], line) == 0) return;
    }
    wstrncpy(hist[hist_next], line, HIST_LEN);
    hist_next = (hist_next + 1) % HIST_MAX;
    if (hist_count < HIST_MAX) hist_count++;
}

int shell_history_count(void)
{
    return hist_count;
}

const CHAR16 *shell_history_get(int index_from_newest)
{
    int slot;

    if (index_from_newest < 0 || index_from_newest >= hist_count) return NULL;
    slot = (hist_next - 1 - index_from_newest + 2 * HIST_MAX) % HIST_MAX;
    return hist[slot];
}

void shell_history_dump(void)
{
    for (int i = hist_count - 1; i >= 0; i--) {
        kprintf("%4d  ", hist_count - i);
        con_putw(shell_history_get(i));
        kprintf("\n");
    }
}

static UINTN console_cols(void)
{
    UINTN cols = 80, rows = 25;

    if (g.out && g.out->QueryMode && g.out->Mode) {
        if (EFI_ERROR(g.out->QueryMode(g.out, (UINTN)g.out->Mode->Mode, &cols, &rows))) {
            cols = 80;
        }
    }
    if (cols < 20) cols = 80;
    return cols;
}

/* Redraw the input line in place. col0/row0 is where the prompt left the
 * cursor, so the line's wrapped row is recomputed from its length. */
static void redraw_line(UINTN col0, UINTN row0, UINTN cols,
                        const CHAR16 *line, UINTN newlen, UINTN oldlen)
{
    UINTN extra = oldlen > newlen ? oldlen - newlen : 0;
    UINTN end = col0 + newlen;

    g.out->SetCursorPosition(g.out, col0, row0);
    con_flush();
    con_putw(line);
    for (UINTN i = 0; i <= extra; i++) con_putc(' ');
    con_flush();
    g.out->SetCursorPosition(g.out, end % cols, row0 + end / cols);
}

/* Returns the line length, or -1 when input is unusable. */
static int read_line(CHAR16 *buf, UINTN cap, UINTN col0, UINTN row0, UINTN cols)
{
    UINTN len = 0;
    int nav = -1;

    buf[0] = 0;

    for (;;) {
        EFI_INPUT_KEY key;
        UINTN index = 0;
        EFI_STATUS status;

        g.bs->WaitForEvent(1, &g.in->WaitForKey, &index);
        status = g.in->ReadKeyStroke(g.in, &key);
        if (EFI_ERROR(status)) continue;

        if (key.ScanCode == 0 && (key.UnicodeChar == '\r' || key.UnicodeChar == '\n')) {
            con_putc('\n');
            con_flush();
            buf[len] = 0;
            return (int)len;
        }

        if (key.ScanCode == 0 && (key.UnicodeChar == 0x08 || key.UnicodeChar == 0x7f)) {
            if (len == 0) continue;
            len--;
            buf[len] = 0;
            redraw_line(col0, row0, cols, buf, len, len + 1);
            continue;
        }

        if (key.ScanCode == 0x01 && hist_count > 0) {          /* Up */
            if (nav + 1 < hist_count) nav++;
            const CHAR16 *h = shell_history_get(nav);
            if (h) {
                UINTN old = len;
                wstrncpy(buf, h, cap);
                len = wstrlen(buf);
                redraw_line(col0, row0, cols, buf, len, old);
            }
            continue;
        }

        if (key.ScanCode == 0x02 && nav >= 0) {                /* Down */
            UINTN old = len;
            nav--;
            if (nav < 0) {
                buf[0] = 0;
                len = 0;
            } else {
                const CHAR16 *h = shell_history_get(nav);
                if (h) {
                    wstrncpy(buf, h, cap);
                    len = wstrlen(buf);
                }
            }
            redraw_line(col0, row0, cols, buf, len, old);
            continue;
        }

        if (key.ScanCode != 0) continue;
        if (key.UnicodeChar < 0x20) continue;
        if (len + 1 >= cap) continue;

        buf[len++] = key.UnicodeChar;
        buf[len] = 0;
        con_putc(key.UnicodeChar);
        con_flush();
    }
}

/* Prompt + read one line, reusing the shell's line editor. Used by commands
 * that want to run an interactive session (e.g. 8ball). */
int shell_read_line(const char *prompt, CHAR16 *buf, UINTN cap)
{
    UINTN cols = console_cols();

    con_set_color(EFI_LIGHTCYAN, EFI_BLACK);
    kprintf("%s", prompt ? prompt : "");
    con_reset_color();
    con_flush();

    UINTN col0 = (UINTN)g.out->Mode->CursorColumn;
    UINTN row0 = (UINTN)g.out->Mode->CursorRow;

    return read_line(buf, cap, col0, row0, cols);
}

const plasma_cmd *shell_find_command(const CHAR16 *name)
{
    CHAR16 wide[32];

    if (!name) return NULL;
    for (UINTN i = 0; i < plasma_cmd_count; i++) {
        plasma_widen(plasma_cmds[i].name, wide, 32);
        if (wstrcmp(name, wide) == 0) return &plasma_cmds[i];
    }
    return NULL;
}

static void unknown_command(const CHAR16 *name)
{
    con_set_color(EFI_LIGHTRED, EFI_BLACK);
    con_putw(name);
    kprintf(": command not found");
    con_reset_color();
    kprintf(" (try 'help')\n");
}

void shell_run(void)
{
    CHAR16 line[PLASMA_MAXPATH];

    for (;;) {
        UINTN cols = console_cols();

        con_set_color(EFI_LIGHTGREEN, EFI_BLACK);
        kprintf("plasma");
        con_reset_color();
        con_putw(g.cwd);
        con_set_color(EFI_LIGHTGREEN, EFI_BLACK);
        kprintf("# ");
        con_reset_color();
        con_flush();

        UINTN col0 = (UINTN)g.out->Mode->CursorColumn;
        UINTN row0 = (UINTN)g.out->Mode->CursorRow;

        if (read_line(line, PLASMA_MAXPATH, col0, row0, cols) < 0) break;
        shell_history_add(line);

        CHAR16 *argv[PLASMA_MAXARGS];
        UINTN argc = plasma_split(line, argv, PLASMA_MAXARGS);
        if (argc == 0) continue;

        const plasma_cmd *cmd = shell_find_command(argv[0]);
        if (!cmd) {
            unknown_command(argv[0]);
        } else {
            g.last_status = cmd->fn(argc, argv);
        }
        con_flush();

        if (g.exit_requested) return;
    }
}

const plasma_cmd plasma_cmds[] = {
    { "8ball",   "8ball [question]",            "ask the magic 8 ball a question",    cmd_eightball },
    { "help",    "help",                        "list commands",                      cmd_help    },
    { "ls",      "ls [-l] [-a] [path]",         "list directory contents",            cmd_ls      },
    { "cd",      "cd [path]",                   "change directory ('~' = volume root)", cmd_cd    },
    { "pwd",     "pwd",                         "print working directory",            cmd_pwd     },
    { "cat",     "cat file...",                 "print file contents",                cmd_cat     },
    { "head",    "head [-n N] file",            "print the first N lines",            cmd_head    },
    { "tail",    "tail [-n N] file",            "print the last N lines",             cmd_tail    },
    { "wc",      "wc file...",                  "count lines, words and bytes",       cmd_wc      },
    { "grep",    "grep [-n] pattern file...",   "search lines for a pattern",         cmd_grep    },
    { "hexdump", "hexdump file",                "hex + ascii dump of a file",         cmd_hexdump },
    { "echo",    "echo [args...]",              "print arguments",                    cmd_echo    },
    { "mkdir",   "mkdir dir",                   "create a directory",                 cmd_mkdir   },
    { "rm",      "rm path",                     "delete a file or empty directory",   cmd_rm      },
    { "rmdir",   "rmdir dir",                   "delete an empty directory",          cmd_rmdir   },
    { "cp",      "cp src dst",                  "copy a file",                        cmd_cp      },
    { "mv",      "mv src dst",                  "move a file (copy + delete)",        cmd_mv      },
    { "touch",   "touch file",                  "create an empty file",               cmd_touch   },
    { "tree",    "tree [path] [depth]",         "recursive directory listing",        cmd_tree    },
    { "stat",    "stat path",                   "show size, attributes and time",     cmd_stat    },
    { "df",      "df",                          "free/total space per mount",         cmd_df      },
    { "mount",   "mount [fsN] [path]",          "list or attach a volume under /mnt", cmd_mount   },
    { "umount",  "umount <mountpoint>",         "detach a mounted volume",            cmd_umount  },
    { "lsvol",   "lsvol",                       "list firmware volumes",              cmd_lsvol   },
    { "setup",   "setup",                       "install PlasmaOS to a disk (UEFI shell)", cmd_setup },
    { "free",    "free",                        "show firmware memory usage",         cmd_free    },
    { "memmap",  "memmap",                      "dump the firmware memory map",       cmd_memmap  },
    { "date",    "date",                        "show firmware realtime clock",       cmd_date    },
    { "uptime",  "uptime",                      "show platform uptime",               cmd_uptime  },
    { "sync",    "sync",                        "flush all mounted volumes",          cmd_sync    },
    { "gop",     "gop [list|WxH|desktop|text]", "graphics modes + our own desktop",   cmd_gop     },
    { "gtest",   "gtest", "flash 1000 unique colours through the screen",        cmd_gtest   },
    { "plasma",  "plasma",                      "start the Plasma OS desktop",        cmd_boot    },
    { "uname",   "uname",                       "show system identification",         cmd_uname   },
    { "whoami",  "whoami",                      "show current user",                  cmd_whoami  },
    { "history", "history",                     "show command history",               cmd_history },
    { "8ball",   "8ball [question]",            "ask the Magic 8-Ball",               cmd_magic8  },
    { "magic8",  "magic8 [question]",           "ask the Magic 8-Ball",               cmd_magic8  },
    { "clear",   "clear",                       "clear the screen",                   cmd_clear   },
    { "reboot",  "reboot",                      "cold reset the machine",             cmd_reboot  },
    { "exit",    "exit",                        "return to firmware",                 cmd_exit    },
};

const UINTN plasma_cmd_count = sizeof plasma_cmds / sizeof plasma_cmds[0];
