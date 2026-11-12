#include <stdint.h>
typedef struct { int64_t len; char* data; } SeenString;
int64_t seen_byte_at(SeenString s, int64_t i) {
    if (i < 0 || i >= s.len) return 0;
    return (unsigned char)s.data[i];
}
SeenString seen_pick(SeenString a, SeenString b, SeenString c, SeenString d) {
    return a.len > d.len ? c : b;
}
int64_t seen_scalar_only(int64_t n, char* p) { return n + (p != 0); }
