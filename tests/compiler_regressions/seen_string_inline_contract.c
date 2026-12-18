// The two forms of a String value (seen_runtime.h): at every length around
// the inline limit the runtime produces the right form, reads both alike and
// counts only strings that own memory. Built by
// tests/misc_root_tests/seen_short_strings.sh, with -DINLINE=0 for a program
// whose compiler does not know the inline form.
#include "seen_runtime.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

SeenString String_reverse(SeenString s);
SeenString String_replace(SeenString s, SeenString old, SeenString replacement);
SeenString seen_str_repeat(SeenString text, int64_t times);
SeenString seen_json_decode_string(SeenString raw);
SeenString seen_char_to_str(int64_t c);
int64_t seen_hash_string(SeenString s);

#define REQUIRE(ok) do { if (!(ok)) { \
    fprintf(stderr, "FAIL line %d: %s\n", __LINE__, #ok); exit(1); } } while (0)

static SeenString literal(const char* text) {
    char* block = malloc(strlen(text) + 9);
    *(int64_t*)(void*)block = SEEN_RC_HEADER_STATIC;
    strcpy(block + 8, text);
    return seen_str_make(block + 8, (int64_t)strlen(text));
}

static void is(SeenString got, const char* want) {
    if (seen_str_len(got) == (int64_t)strlen(want) &&
        strcmp(seen_str_ptr(&got), want) == 0) return;
    fprintf(stderr, "FAIL: got '%s' (%ld), want '%s'\n", seen_str_ptr(&got),
        (long)seen_str_len(got), want);
    exit(1);
}

static void at_length(int64_t n) {
    char text[80];
    for (int64_t i = 0; i < n; i++) text[i] = (char)('a' + i % 26);
    text[n] = 0;
    const int inlined = INLINE && n > 0 && n <= SEEN_STRING_INLINE_MAX;
    SeenString plain = literal(text);
    SeenString longer = seen_str_concat_ss(literal("xx"), plain);
    SeenString part = seen_substring(longer, 2, 2 + n);
    is(part, text);
    REQUIRE(seen_str_is_inline(part) == inlined);
    REQUIRE(seen_str_header(part) == (n == 0 ? 0 : inlined ? SEEN_RC_HEADER_STATIC : 1));
    REQUIRE(seen_str_eq_ss(part, plain) && seen_str_eq_ss(plain, part));
    REQUIRE(!seen_str_ne_ss(part, plain) && seen_str_compare(part, plain) == 0);
    REQUIRE(seen_hash_string(part) == seen_hash_string(plain));

    SeenString copy = seen_str_take(part);
    REQUIRE(seen_str_header(part) == (n == 0 ? 0 : inlined ? SEEN_RC_HEADER_STATIC : 2));
    seen_str_release(copy);
    SeenString more = seen_str_concat_ss(part, literal("!"));
    REQUIRE(!seen_str_eq_ss(part, more) && seen_str_compare(part, more) < 0);
    seen_str_release(more);
    SeenString back = String_reverse(part);
    SeenString again = String_reverse(back);
    is(again, text);
    seen_str_release(back);
    seen_str_release(again);

    // A view into a buffer someone else owns becomes a value of its own.
    char buffer[96];
    *(int64_t*)(void*)buffer = 0;
    seen_str_mark_view_buffer(buffer + 8);
    memcpy(buffer + 8, text, (size_t)n + 1);
    SeenString kept = seen_str_take(seen_str_make(buffer + 8, n));
    memset(buffer + 8, '?', (size_t)n);
    is(kept, text);
    seen_str_release(kept);

    char* c_text = seen_str_to_cstr(part);
    REQUIRE(strcmp(c_text, text) == 0);
    seen_cstr_free(c_text);
    seen_str_release(part);
    seen_str_release(longer);
}

int main(void) {
    if (INLINE) seen_string_inline_enable(); else seen_string_rc_enable();
    at_length(64);
    const int64_t lengths[] = { 0, 1, 7, 8, 13, 14, 15, 16, 17, 64 };
    const int64_t before = seen_memory_used_bytes();
    for (size_t i = 0; i < sizeof(lengths) / sizeof(lengths[0]); i++)
        at_length(lengths[i]);
    REQUIRE(seen_memory_used_bytes() == before);

    is(seen_int_to_string(INT64_MIN), "-9223372036854775808");
    is(seen_int_to_string(-42), "-42");
    is(seen_char_to_str(0x20AC), "\xE2\x82\xAC");
    is(String_replace(seen_int_to_string(1212), literal("2"), literal("xyz")), "1xyz1xyz");
    is(seen_str_repeat(seen_int_to_string(12), 8), "1212121212121212");
    is(seen_json_decode_string(literal("\"a\\nb\"")), "a\nb");
    is(seen_text_trim(literal("\xC2\xA0 \va b\f\xC2\xA0\t")), "a b");
    is(seen_text_trim(literal(" \xC2\xA0 ")), "");
    is(seen_text_trim(literal("\xC3\xA0")), "\xC3\xA0");
    puts("PASS: both String forms behave alike");
    return 0;
}
