/* No platform headers or SDK: clang's target ABI alone is the oracle. */
typedef struct { long long length; const char *data; } SeenString;
extern SeenString seen_echo(SeenString value);
extern long long seen_size(SeenString value, long long extra);
SeenString seen_user(SeenString value) { return value; }
long long seen_probe(SeenString value) {
    return seen_size(seen_echo(value), 1);
}

/* Methods keep an ordinary pointer receiver before their explicit arguments.
   The hidden result pointer precedes both. Canonical constants are no-arg
   static functions whose native symbol preserves declaration identity. */
SeenString Label_text(void *owner, SeenString value) {
    (void)owner;
    return value;
}
SeenString Label_make(SeenString value) { return value; }
SeenString constant_title(void)
    __asm__("win64_probe::Label.__seen_static_constant_TITLE");
SeenString constant_title(void) {
    SeenString value = {8, "constant"};
    return value;
}
/* An explicit Seen class parameter is a managed word handle. Only the
   implicit method receiver uses a pointer in the native method signature. */
long long seen_method_probe(long long owner, SeenString value) {
    SeenString first = Label_text((void *)owner, value);
    SeenString second = Label_make(first);
    return second.length + constant_title().length;
}
