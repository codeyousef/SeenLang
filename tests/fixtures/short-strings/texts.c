// A C library written against the documented String layout: it reads the two
// words as length and address and knows nothing about short inline strings.
#include <stdint.h>
#include <string.h>

typedef struct { int64_t len; char* data; } SeenString;

int64_t text_sum(SeenString text) {
    int64_t sum = 0;
    for (int64_t i = 0; i < text.len; i++) sum += (unsigned char)text.data[i];
    return text.data[text.len] == 0 ? sum : -1;
}

// More String arguments than fit in registers, mixed with narrow scalars.
int64_t text_many(SeenString a, int8_t k, SeenString b, SeenString c, double d, SeenString e) {
    return a.len * 1000000 + b.len * 10000 + c.len * 100 + e.len + k + (int64_t)d +
        (memcmp(a.data, b.data, 3) == 0 ? 0 : -1);
}

static int64_t g_total;
void text_note(SeenString text) { g_total += text_sum(text); }
int64_t text_total(void) { return g_total; }
