/* PlasmaOS - Magic 8 Ball core.
 * Pure logic, no firmware calls, so it is host-testable: the answer table,
 * a xorshift64 generator and the picker. Entropy is supplied by the caller. */
#include "plasma.h"

typedef struct {
    const char *text;
    UINT8 kind;
} eightball_entry;

static const eightball_entry answers[EIGHTBALL_COUNT] = {
    { "It is certain",          EIGHTBALL_YES },
    { "It is decidedly so",     EIGHTBALL_YES },
    { "Without a doubt",        EIGHTBALL_YES },
    { "Yes definitely",         EIGHTBALL_YES },
    { "You may rely on it",     EIGHTBALL_YES },
    { "As I see it, yes",       EIGHTBALL_YES },
    { "Most likely",            EIGHTBALL_YES },
    { "Outlook good",           EIGHTBALL_YES },
    { "Yes",                    EIGHTBALL_YES },
    { "Signs point to yes",     EIGHTBALL_YES },
    { "Reply hazy, try again",  EIGHTBALL_MAYBE },
    { "Ask again later",        EIGHTBALL_MAYBE },
    { "Better not tell you now", EIGHTBALL_MAYBE },
    { "Cannot predict now",     EIGHTBALL_MAYBE },
    { "Concentrate and ask again", EIGHTBALL_MAYBE },
    { "Don't count on it",      EIGHTBALL_NO },
    { "My reply is no",         EIGHTBALL_NO },
    { "My sources say no",      EIGHTBALL_NO },
    { "Outlook not so good",    EIGHTBALL_NO },
    { "Very doubtful",          EIGHTBALL_NO },
};

const char *eightball_answer(int index)
{
    if (index < 0 || index >= EIGHTBALL_COUNT) return NULL;
    return answers[index].text;
}

int eightball_kind(int index)
{
    if (index < 0 || index >= EIGHTBALL_COUNT) return EIGHTBALL_MAYBE;
    return (int)answers[index].kind;
}

/* xorshift64. A zero state would stay zero forever, so reseed it. */
UINT64 eightball_rand(UINT64 *state)
{
    UINT64 x = state ? *state : 0;

    if (x == 0) x = 0x9E3779B97F4A7C15ULL;
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    if (state) *state = x;
    return x;
}

int eightball_pick(UINT64 *state)
{
    return (int)(eightball_rand(state) % (UINT64)EIGHTBALL_COUNT);
}
