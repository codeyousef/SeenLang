/* No platform headers or SDK: clang's target ABI alone is the oracle. */
typedef struct { long long length; const char *data; } SeenString;
extern SeenString seen_echo(SeenString value);
extern long long seen_size(SeenString value, long long extra);
SeenString seen_user(SeenString value) { return value; }
long long seen_probe(SeenString value) {
    return seen_size(seen_echo(value), 1);
}
