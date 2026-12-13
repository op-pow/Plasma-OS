/* PlasmaOS - command line tokenizer: whitespace split, double-quote grouping.
 * Mutates the buffer in place (writes NUL terminators). No allocation. */
#include "plasma.h"

static int is_space(CHAR16 c)
{
    return c == ' ' || c == '\t';
}

UINTN plasma_split(CHAR16 *line, CHAR16 **argv, UINTN max)
{
    UINTN argc = 0;
    CHAR16 *p = line;

    if (!line || !argv || max == 0) return 0;

    while (*p) {
        while (is_space(*p)) p++;
        if (!*p) break;
        if (argc >= max) break;

        if (*p == '"') {
            p++;
            argv[argc++] = p;
            while (*p && *p != '"') p++;
            if (*p == '"') {
                *p = 0;
                p++;
            }
        } else {
            argv[argc++] = p;
            while (*p && !is_space(*p)) p++;
            if (*p) {
                *p = 0;
                p++;
            }
        }
    }

    return argc;
}
