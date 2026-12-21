/*
 * Seen Freestanding WebAssembly (wasm32-unknown-unknown) Runtime
 *
 * Provides minimal linear-memory allocation, SeenString/SeenArray primitives,
 * region/drop hooks, and JS host I/O bridges (`env.seen_wasm_write`,
 * `env.seen_wasm_abort`) without requiring libc or WASI.
 */

#include <stdint.h>
#include <stddef.h>

/* Host imports provided by seen_wasm_runtime.js */
__attribute__((import_module("env"), import_name("seen_wasm_write")))
extern void seen_wasm_write(const char* ptr, int32_t len, int32_t newline);

__attribute__((import_module("env"), import_name("seen_wasm_abort")))
extern void seen_wasm_abort(const char* ptr, int32_t len);

/* Linker-provided end of static data in linear memory */
extern unsigned char __heap_base;

static uintptr_t g_wasm_heap_ptr = 0;

static uintptr_t wasm_align_up(uintptr_t val, uintptr_t align) {
    return (val + align - 1u) & ~(align - 1u);
}

static size_t wasm_strlen(const char* s) {
    if (!s) return 0;
    size_t n = 0;
    while (s[n] != '\0') n++;
    return n;
}

void* memset(void* dst, int c, size_t n) {
    unsigned char* p = (unsigned char*)dst;
    unsigned char v = (unsigned char)c;
    for (size_t i = 0; i < n; i++) p[i] = v;
    return dst;
}

void* memcpy(void* dst, const void* src, size_t n) {
    unsigned char* d = (unsigned char*)dst;
    const unsigned char* s = (const unsigned char*)src;
    for (size_t i = 0; i < n; i++) d[i] = s[i];
    return dst;
}

void* memmove(void* dst, const void* src, size_t n) {
    unsigned char* d = (unsigned char*)dst;
    const unsigned char* s = (const unsigned char*)src;
    if (d == s || n == 0) return dst;
    if (d < s) {
        for (size_t i = 0; i < n; i++) d[i] = s[i];
    } else {
        for (size_t i = n; i > 0; i--) d[i - 1] = s[i - 1];
    }
    return dst;
}

int memcmp(const void* a, const void* b, size_t n) {
    const unsigned char* p = (const unsigned char*)a;
    const unsigned char* q = (const unsigned char*)b;
    for (size_t i = 0; i < n; i++) {
        if (p[i] != q[i]) return (int)p[i] - (int)q[i];
    }
    return 0;
}

/* Linear-memory bump allocator using WebAssembly memory.grow */
typedef struct {
    uint64_t size;
} WasmAllocHeader;

static void wasm_heap_init(void) {
    if (g_wasm_heap_ptr == 0) {
        g_wasm_heap_ptr = wasm_align_up((uintptr_t)&__heap_base, 16u);
    }
}

void* malloc(size_t size) {
    wasm_heap_init();
    if (size == 0) size = 1;
    uintptr_t total = wasm_align_up((uintptr_t)sizeof(WasmAllocHeader) + (uintptr_t)size, 16u);
    uintptr_t cur_bytes = (uintptr_t)__builtin_wasm_memory_size(0) * 65536u;
    if (g_wasm_heap_ptr + total > cur_bytes) {
        uintptr_t needed = (g_wasm_heap_ptr + total) - cur_bytes;
        uintptr_t pages = (needed + 65535u) / 65536u;
        if (__builtin_wasm_memory_grow(0, pages) == (size_t)-1) {
            seen_wasm_abort("wasm out of memory", 18);
            __builtin_trap();
        }
    }
    WasmAllocHeader* hdr = (WasmAllocHeader*)g_wasm_heap_ptr;
    hdr->size = (uint64_t)size;
    void* ptr = (void*)(g_wasm_heap_ptr + sizeof(WasmAllocHeader));
    g_wasm_heap_ptr += total;
    return ptr;
}

void* calloc(size_t nmemb, size_t size) {
    size_t total = nmemb * size;
    void* p = malloc(total);
    if (p) memset(p, 0, total);
    return p;
}

void* realloc(void* ptr, size_t new_size) {
    if (!ptr) return malloc(new_size);
    WasmAllocHeader* hdr = (WasmAllocHeader*)((uintptr_t)ptr - sizeof(WasmAllocHeader));
    if (new_size <= (size_t)hdr->size) return ptr;
    void* next = malloc(new_size);
    if (next) memcpy(next, ptr, (size_t)hdr->size);
    return next;
}

void free(void* ptr) {
    (void)ptr;
}

/* Seen ABI structs (must match LLVM IR layout on wasm32) */
typedef struct {
    int64_t len;
    const char* data;
} SeenString;

typedef struct {
    int64_t len;
    int64_t cap;
    int64_t elem_size;
    void* data;
} SeenArray;

/* Runtime lifecycle & safety hooks */
void seen_runtime_init(int argc, char** argv) {
    (void)argc;
    (void)argv;
    wasm_heap_init();
}

void seen_string_inline_enable(void) {
    /* 32-bit pointers on wasm32 keep heap-backed SeenString representation */
}

void seen_bounds_strict_enable(void) {}

void seen_bounds_fail(int64_t idx, int64_t len, const char* file, int64_t line) {
    (void)idx;
    (void)len;
    (void)file;
    (void)line;
    seen_wasm_abort("bounds check failed", 19);
    __builtin_trap();
}

void __seen_nullchk(void* p) {
    if (!p) {
        seen_wasm_abort("null pointer dereference", 24);
        __builtin_trap();
    }
}

void seen_null_deref_panic(void) {
    seen_wasm_abort("null pointer dereference", 24);
    __builtin_trap();
}

void seen_panic(int64_t len, const char* data) {
    seen_wasm_abort(data ? data : "panic", data ? (int32_t)len : 5);
    __builtin_trap();
}

void abort(void) {
    seen_wasm_abort("abort", 5);
    __builtin_trap();
}

void exit(int code) {
    (void)code;
    __builtin_trap();
}

/* Allocator & region hooks */
void* seen_alloc(int64_t size) {
    return calloc(1, size > 0 ? (size_t)size : 1u);
}

void seen_free(void* ptr) {
    free(ptr);
}

void* seen_region_value_alloc(int64_t bytes) {
    return calloc(1, bytes > 0 ? (size_t)bytes : 1u);
}

void seen_region_drop_now(int64_t payload, void (*cleanup)(int64_t)) {
    if (cleanup && payload != 0) cleanup(payload);
}

_Bool seen_region_defer_drop(void* payload, void (*cleanup)(int64_t)) {
    (void)payload;
    (void)cleanup;
    return 0;
}

void* seen_region_alloc(int64_t bytes) {
    return calloc(1, bytes > 0 ? (size_t)bytes : 1u);
}

void seen_region_free(void* ptr) {
    free(ptr);
}

int64_t seen_region_inline_begin_cleanup(void* address, void (*cleanup)(int64_t)) {
    (void)address;
    (void)cleanup;
    return 1;
}

void seen_region_inline_end_cleanup(void* address) {
    (void)address;
}

void* seen_inline_storage_alloc(int64_t bytes, int64_t alignment) {
    (void)alignment;
    return calloc(1, bytes > 0 ? (size_t)bytes : 1u);
}

void* seen_inline_storage_alloc_owned(int64_t bytes, int64_t alignment) {
    (void)alignment;
    return calloc(1, bytes > 0 ? (size_t)bytes : 1u);
}

void seen_inline_storage_free(void* ptr, int64_t bytes, int64_t alignment) {
    (void)bytes;
    (void)alignment;
    free(ptr);
}

/* Output (Seen IR passes %SeenString { i64, ptr } as two scalar args on wasm32) */
void print(int64_t len, const char* data) {
    if (data && len > 0) {
        seen_wasm_write(data, (int32_t)len, 0);
    }
}

void println(int64_t len, const char* data) {
    seen_wasm_write(data ? data : "", data ? (int32_t)len : 0, 1);
}

void println_str(int64_t len, const char* data) {
    println(len, data);
}

void println_cstr(const char* s) {
    if (!s) {
        seen_wasm_write("", 0, 1);
        return;
    }
    seen_wasm_write(s, (int32_t)wasm_strlen(s), 1);
}

/* String operations */
SeenString seen_cstr_to_str(const char* s) {
    SeenString out;
    if (!s) {
        out.len = 0;
        out.data = "";
        return out;
    }
    out.len = (int64_t)wasm_strlen(s);
    out.data = s;
    return out;
}

int64_t seen_str_length(int64_t len, const char* data) {
    (void)data;
    return len;
}

int64_t seen_str_eq(int64_t a_len, const char* a_data, int64_t b_len, const char* b_data) {
    if (a_len != b_len) return 0;
    if (a_len == 0) return 1;
    return memcmp(a_data, b_data, (size_t)a_len) == 0 ? 1 : 0;
}

SeenString seen_str_concat_ss(int64_t a_len, const char* a_data, int64_t b_len, const char* b_data) {
    int64_t total = a_len + b_len;
    char* buf = (char*)malloc((size_t)total + 1u);
    if (a_len > 0 && a_data) memcpy(buf, a_data, (size_t)a_len);
    if (b_len > 0 && b_data) memcpy(buf + a_len, b_data, (size_t)b_len);
    buf[total] = '\0';
    SeenString out;
    out.len = total;
    out.data = buf;
    return out;
}

SeenString seen_string_clone_owned(int64_t len, const char* data) {
    if (len <= 0 || !data) {
        SeenString empty = { 0, "" };
        return empty;
    }
    char* buf = (char*)malloc((size_t)len + 1u);
    memcpy(buf, data, (size_t)len);
    buf[len] = '\0';
    SeenString out = { len, buf };
    return out;
}

void seen_string_release_owned(int64_t len, const char* data) {
    (void)len;
    (void)data;
}

void seen_str_free_buffer(const char* data, int64_t len) {
    (void)data;
    (void)len;
}

void seen_str_free(int64_t len, const char* data) {
    (void)len;
    (void)data;
}

void seen_class_free(void* p) {
    free(p);
}

SeenString seen_int_to_string(int64_t n) {
    char tmp[32];
    int idx = 0;
    uint64_t v = 0;
    int neg = 0;
    if (n < 0) {
        neg = 1;
        v = (uint64_t)(-(n + 1)) + 1u;
    } else {
        v = (uint64_t)n;
    }
    if (v == 0) {
        tmp[idx++] = '0';
    } else {
        while (v > 0) {
            tmp[idx++] = (char)('0' + (v % 10u));
            v /= 10u;
        }
    }
    int64_t len = idx + neg;
    char* buf = (char*)malloc((size_t)len + 1u);
    int pos = 0;
    if (neg) buf[pos++] = '-';
    while (idx > 0) buf[pos++] = tmp[--idx];
    buf[pos] = '\0';
    SeenString out = { len, buf };
    return out;
}

SeenString seen_bool_to_string(int64_t b) {
    if (b) {
        SeenString t = { 4, "true" };
        return t;
    }
    SeenString f = { 5, "false" };
    return f;
}

/* Array operations */
static void wasm_arr_grow(SeenArray* arr, int64_t elem_size) {
    if (arr->elem_size <= 0) arr->elem_size = elem_size;
    if (arr->len < arr->cap) return;
    int64_t next_cap = arr->cap > 0 ? arr->cap * 2 : 8;
    arr->data = realloc(arr->data, (size_t)(next_cap * arr->elem_size));
    arr->cap = next_cap;
}

int64_t seen_arr_length(SeenArray a) { return a.len; }
int64_t seen_arr_length_ptr(SeenArray* a) { return a ? a->len : 0; }

void seen_arr_push_i64(SeenArray* arr, int64_t val) {
    wasm_arr_grow(arr, (int64_t)sizeof(int64_t));
    ((int64_t*)arr->data)[arr->len++] = val;
}

int64_t seen_arr_get_i64(SeenArray* arr, int64_t idx) {
    return ((int64_t*)arr->data)[idx];
}

void seen_arr_push_f64(SeenArray* arr, double val) {
    wasm_arr_grow(arr, (int64_t)sizeof(double));
    ((double*)arr->data)[arr->len++] = val;
}

void seen_arr_push_ptr(SeenArray* arr, void* p) {
    wasm_arr_grow(arr, (int64_t)sizeof(void*));
    ((void**)arr->data)[arr->len++] = p;
}

void seen_arr_push_str(SeenArray* arr, SeenString s) {
    wasm_arr_grow(arr, (int64_t)sizeof(SeenString));
    ((SeenString*)arr->data)[arr->len++] = s;
}

SeenString seen_arr_get_str(SeenArray a, int64_t idx) {
    return ((SeenString*)a.data)[idx];
}

SeenString seen_arr_get_str_ptr(SeenArray* a, int64_t idx) {
    return ((SeenString*)a->data)[idx];
}

void* seen_arr_get_ptr(SeenArray a, int64_t idx) {
    return ((void**)a.data)[idx];
}

void* seen_arr_get_ptr_ptr(SeenArray* a, int64_t idx) {
    return ((void**)a->data)[idx];
}

void* seen_arr_get_element(SeenArray a, int64_t idx) {
    return (unsigned char*)a.data + (size_t)(idx * a.elem_size);
}

void* seen_arr_get_element_ptr(SeenArray* a, int64_t idx) {
    return (unsigned char*)a->data + (size_t)(idx * a->elem_size);
}

void seen_arr_free(SeenArray* arr) {
    if (!arr) return;
    arr->len = 0;
    arr->cap = 0;
    arr->data = NULL;
}

int64_t seen_arr_push_typed(SeenArray* arr, const void* value, int64_t alignment) {
    (void)alignment;
    wasm_arr_grow(arr, arr->elem_size > 0 ? arr->elem_size : 8);
    unsigned char* dst = (unsigned char*)arr->data + (size_t)(arr->len * arr->elem_size);
    memcpy(dst, value, (size_t)arr->elem_size);
    arr->len++;
    return arr->len;
}

void seen_arr_free_typed(SeenArray* arr, int64_t alignment) {
    (void)alignment;
    seen_arr_free(arr);
}
