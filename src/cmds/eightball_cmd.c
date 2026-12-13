/* PlasmaOS - `8ball`: an actual little CLI game.
 *   ⁣8ball              interactive loop, ask as many questions as you like
 *   8ball <question>   one-shot answer
 * Entropy comes from the firmware RTC plus the monotonic counter; the answer
 * selection itself lives in src/eightball.c and is host-tested. */
#include "plasma.h"

static struct {
    UINTN asked;
    UINTN yes;
    UINTN maybe;
    UINTN no;
} tally;

static UINT64 entropy_seed(void)
{
    EFI_TIME now;
    UINT64 mono = 0;
    UINT64 seed = 0;

    if (!EFI_ERROR(g.rt->GetTime(&now, NULL))) {
        seed ^= ((UINT64)now.Nanosecond << 32);
        seed ^= ((UINT64)now.Second << 24) ^ ((UINT64)now.Minute << 16);
        seed ^= ((UINT64)now.Hour << 8) ^ ((UINT64)now.Day << 40);
        seed ^= ((UINT64)now.Month << 48) ^ ((UINT64)now.Year << 56);
    }
    g.bs->GetNextMonotonicCount(&mono);
    seed ^= mono * 0x9E3779B97F4A7C15ULL;
    g.bs->GetNextMonotonicCount(&mono);
    seed ^= (mono << 17) ^ (mono >> 3);

    return seed ? seed : 0x8BA11F00D5EEDULL;
}

static UINTN kind_color(int kind)
{
    switch (kind) {
    case EIGHTBALL_YES: return EFI_LIGHTGREEN;
    case EIGHTBALL_NO:  return EFI_LIGHTRED;
    default:            return EFI_YELLOW;
    }
}

static const char *kind_name(int kind)
{
    switch (kind) {
    case EIGHTBALL_YES: return "yes";
    case EIGHTBALL_NO:  return "no";
    default:            return "maybe";
    }
}

static void draw_ball(int kind)
{
    con_set_color(EFI_WHITE, EFI_BLACK);
    kprintf("      .-------.\n");
    kprintf("     /         \\\n");
    con_set_color(kind_color(kind), EFI_BLACK);
    kprintf("    |     8     |\n");
    con_set_color(EFI_WHITE, EFI_BLACK);
    kprintf("     \\         /\n");
    kprintf("      '-------'\n");
    con_reset_color();
}

static void shake(void)
{
    con_set_color(EFI_DARKGRAY, EFI_BLACK);
    kprintf("  shaking");
    con_reset_color();
    for (int i = 0; i < 3; i++) {
        con_putc('.');
        con_flush();
        g.bs->Stall(140000);
    }
    kprintf("\n");
}

static void show_tally(void)
{
    if (tally.asked == 0) return;
    con_set_color(EFI_DARKGRAY, EFI_BLACK);
    kprintf("  %llu asked:", (UINT64)tally.asked);
    con_reset_color();
    con_set_color(EFI_LIGHTGREEN, EFI_BLACK);
    kprintf(" %llu yes", (UINT64)tally.yes);
    con_set_color(EFI_YELLOW, EFI_BLACK);
    kprintf("  %llu maybe", (UINT64)tally.maybe);
    con_set_color(EFI_LIGHTRED, EFI_BLACK);
    kprintf("  %llu no\n", (UINT64)tally.no);
    con_reset_color();
}

static void ask(UINT64 *state, const CHAR16 *question)
{
    int pick = eightball_pick(state);
    int kind = eightball_kind(pick);

    tally.asked++;
    if (kind == EIGHTBALL_YES) tally.yes++;
    else if (kind == EIGHTBALL_NO) tally.no++;
    else tally.maybe++;

    kprintf("\n");
    con_set_color(EFI_DARKGRAY, EFI_BLACK);
    kprintf("  q: ");
    con_reset_color();
    con_putw(question);
    kprintf("\n\n");

    shake();

    draw_ball(kind);
    con_set_color(kind_color(kind), EFI_BLACK);
    kprintf("      %-7s\"%s\"\n", kind_name(kind), eightball_answer(pick));
    con_reset_color();
    show_tally();
    kprintf("\n");
}

static int is_quit(const CHAR16 *line)
{
    return wstrcmp(line, U16("q")) == 0 ||
           wstrcmp(line, U16("quit")) == 0 ||
           wstrcmp(line, U16("exit")) == 0 ||
           wstrcmp(line, U16("bye")) == 0;
}

static void join_args(UINTN argc, CHAR16 **argv, CHAR16 *out, UINTN cap)
{
    UINTN o = 0;

    for (UINTN i = 1; i < argc; i++) {
        if (i > 1 && o + 1 < cap) out[o++] = ' ';
        for (UINTN k = 0; argv[i][k] && o + 1 < cap; k++) out[o++] = argv[i][k];
    }
    out[o] = 0;
}

int cmd_eightball(UINTN argc, CHAR16 **argv)
{
    UINT64 state = entropy_seed();
    CHAR16 question[PLASMA_MAXPATH];

    if (argc > 1) {
        join_args(argc, argv, question, PLASMA_MAXPATH);
        ask(&state, question);          /* ask() prints the tally */
        return 0;
    }

    con_set_color(EFI_LIGHTMAGENTA, EFI_BLACK);
    kprintf("The Magic 8 Ball");
    con_reset_color();
    kprintf(" - ask it a yes/no question.\n");
    con_set_color(EFI_DARKGRAY, EFI_BLACK);
    kprintf("blank line or 'q' leaves the game\n\n");
    con_reset_color();

    for (;;) {
        int n = shell_read_line("ask> ", question, PLASMA_MAXPATH);

        if (n < 0) break;

        CHAR16 *p = question;
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) break;
        if (is_quit(p)) break;

        ask(&state, p);
    }

    kprintf("\n");
    show_tally();
    con_set_color(EFI_LIGHTMAGENTA, EFI_BLACK);
    kprintf("the ball goes quiet.\n");
    con_reset_color();
    return 0;
}
