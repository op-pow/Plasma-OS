/* Host unit tests for the pure (firmware-free) parts of PlasmaOS.
 * Built with the system cc, not the EFI toolchain. */
#include <stdio.h>
#include <string.h>
#include "plasma.h"

static int failures;
static int checks;

static void show16(const char *label, const CHAR16 *s)
{
    printf("  %s = \"", label);
    for (UINTN i = 0; s && s[i]; i++) {
        unsigned c = (unsigned)s[i];
        if (c >= 0x20 && c < 0x7f) putchar((int)c);
        else printf("\\x%02x", c);
    }
    printf("\"\n");
}

#define CHECK(cond)                                                          \
    do {                                                                     \
        checks++;                                                            \
        if (!(cond)) {                                                       \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);           \
            failures++;                                                      \
        }                                                                    \
    } while (0)

static void check_str(const char *what, const char *got, const char *want, int line)
{
    checks++;
    if (strcmp(got, want) != 0) {
        printf("FAIL %s:%d: %s\n  got  = \"%s\"\n  want = \"%s\"\n",
               __FILE__, line, what, got, want);
        failures++;
    }
}

static void check_path(const CHAR16 *in, const CHAR16 *cwd, const CHAR16 *want, int line)
{
    CHAR16 out[PLASMA_MAXPATH];
    int rc = plasma_normalize(in, cwd, out, PLASMA_MAXPATH);
    checks++;
    if (rc != 0) {
        printf("FAIL %s:%d: normalize returned %d\n", __FILE__, line, rc);
        failures++;
        return;
    }
    if (wstrcmp(out, want) != 0) {
        printf("FAIL %s:%d: normalize mismatch\n", __FILE__, line);
        show16("in  ", in);
        show16("cwd ", cwd);
        show16("got ", out);
        show16("want", want);
        failures++;
    }
}

/* plasma_split mutates its buffer, so hand it a fresh writable copy. */
static CHAR16 *wdup(const CHAR16 *src)
{
    static CHAR16 pool[8][PLASMA_MAXPATH];
    static int next;
    CHAR16 *dst = pool[next++ % 8];
    UINTN i = 0;
    while (src[i] && i + 1 < PLASMA_MAXPATH) { dst[i] = src[i]; i++; }
    dst[i] = 0;
    return dst;
}

static void test_format(void)
{
    char buf[64];

    plasma_snprintf(buf, sizeof buf, "hello");
    check_str("plain", buf, "hello", __LINE__);

    plasma_snprintf(buf, sizeof buf, "%d", -42);
    check_str("%d", buf, "-42", __LINE__);

    plasma_snprintf(buf, sizeof buf, "%05d", 42);
    check_str("%05d", buf, "00042", __LINE__);

    plasma_snprintf(buf, sizeof buf, "%x", 255);
    check_str("%x", buf, "ff", __LINE__);

    plasma_snprintf(buf, sizeof buf, "%llu", 123456789012ULL);
    check_str("%llu", buf, "123456789012", __LINE__);

    plasma_snprintf(buf, sizeof buf, "a%sb%c%%", "XY", 'Z');
    check_str("mixed", buf, "aXYbZ%", __LINE__);

    plasma_snprintf(buf, sizeof buf, "%10s|", "ab");
    check_str("%10s", buf, "        ab|", __LINE__);

    plasma_snprintf(buf, sizeof buf, "abcdef");
    plasma_snprintf(buf, 4, "abcdef");
    check_str("truncate", buf, "abc", __LINE__);
}

static void test_split(void)
{
    CHAR16 *argv[PLASMA_MAXARGS];
    UINTN argc;

    argc = plasma_split(wdup(U16("ls -l /EFI")), argv, PLASMA_MAXARGS);
    CHECK(argc == 3);
    CHECK(argc == 3 && wstrcmp(argv[0], U16("ls")) == 0);
    CHECK(argc == 3 && wstrcmp(argv[1], U16("-l")) == 0);
    CHECK(argc == 3 && wstrcmp(argv[2], U16("/EFI")) == 0);

    argc = plasma_split(wdup(U16("   cat   \"my file.txt\"   ")), argv, PLASMA_MAXARGS);
    CHECK(argc == 2);
    CHECK(argc == 2 && wstrcmp(argv[1], U16("my file.txt")) == 0);

    argc = plasma_split(wdup(U16("")), argv, PLASMA_MAXARGS);
    CHECK(argc == 0);

    argc = plasma_split(wdup(U16("   ")), argv, PLASMA_MAXARGS);
    CHECK(argc == 0);
}

static void test_path(void)
{
    check_path(U16("foo"), U16("\\EFI\\BOOT"), U16("\\EFI\\BOOT\\foo"), __LINE__);
    check_path(U16("/"), U16("\\EFI"), U16("\\"), __LINE__);
    check_path(U16("a/b/c"), U16("\\"), U16("\\a\\b\\c"), __LINE__);
    check_path(U16("..\\..\\x"), U16("\\a\\b"), U16("\\x"), __LINE__);
    check_path(U16("~"), U16("\\a"), U16("\\"), __LINE__);
    check_path(U16("./x"), U16("\\a"), U16("\\a\\x"), __LINE__);
    check_path(U16("a//b"), U16("\\"), U16("\\a\\b"), __LINE__);
    check_path(U16(""), U16("\\a"), U16("\\a"), __LINE__);
    check_path(U16("../../../.."), U16("\\a\\b"), U16("\\"), __LINE__);
    check_path(U16("/EFI/BOOT/"), U16("\\"), U16("\\EFI\\BOOT"), __LINE__);
}

static void test_eightball(void)
{
    int seen[EIGHTBALL_COUNT] = { 0 };
    int kinds[3] = { 0 };
    UINT64 state = 0xDEADBEEFCAFEBABEULL;

    /* every answer has text and a valid category */
    for (int i = 0; i < EIGHTBALL_COUNT; i++) {
        const char *text = eightball_answer(i);
        int kind = eightball_kind(i);
        CHECK(text != NULL && text[0] != 0);
        CHECK(kind >= EIGHTBALL_YES && kind <= EIGHTBALL_NO);
        kinds[kind]++;
    }
    CHECK(kinds[EIGHTBALL_YES] > 0);
    CHECK(kinds[EIGHTBALL_MAYBE] > 0);
    CHECK(kinds[EIGHTBALL_NO] > 0);

    /* out of range is not a crash */
    CHECK(eightball_answer(-1) == NULL);
    CHECK(eightball_answer(EIGHTBALL_COUNT) == NULL);

    /* picks stay in range and eventually reach every answer */
    for (int i = 0; i < 2000; i++) {
        int pick = eightball_pick(&state);
        CHECK(pick >= 0 && pick < EIGHTBALL_COUNT);
        seen[pick]++;
    }
    for (int i = 0; i < EIGHTBALL_COUNT; i++) {
        checks++;
        if (seen[i] == 0) {
            printf("FAIL %s:%d: answer %d never picked in 2000 draws\n",
                   __FILE__, __LINE__, i);
            failures++;
        }
    }

    /* the same seed replays the same sequence; different seeds diverge */
    UINT64 a = 42, b = 42, c = 43;
    int same = 1, diverged = 0;
    for (int i = 0; i < 50; i++) {
        int x = eightball_pick(&a);
        int y = eightball_pick(&b);
        int z = eightball_pick(&c);
        if (x != y) same = 0;
        if (x != z) diverged = 1;
    }
    CHECK(same);
    CHECK(diverged);

    /* a zero seed must not lock the generator at zero */
    UINT64 zero = 0;
    CHECK(eightball_rand(&zero) != 0);
}

static void test_lib(void)
{
    CHAR16 wbuf[16];
    char nbuf[16];

    CHECK(wstrlen(U16("plasma")) == 6);
    CHECK(wstrcmp(U16("a"), U16("a")) == 0);
    CHECK(wstrcmp(U16("a"), U16("b")) < 0);
    wstrcpy(wbuf, U16("ok"));
    CHECK(wstrcmp(wbuf, U16("ok")) == 0);

    CHECK(plasma_widen("abc", wbuf, 16) == 3);
    CHECK(wstrcmp(wbuf, U16("abc")) == 0);

    memset(nbuf, 'z', 4);
    nbuf[4] = 0;
    CHECK(strcmp(nbuf, "zzzz") == 0);
    memcpy(nbuf, "xy", 2);
    CHECK(nbuf[0] == 'x' && nbuf[1] == 'y');
}

int main(void)
{
    test_format();
    test_split();
    test_path();
    test_eightball();
    test_lib();

    printf("%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
