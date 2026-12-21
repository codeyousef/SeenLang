// Seen Runtime Library for Stage2 Bootstrap
// This provides C implementations of Seen standard library functions

#ifndef SEEN_RUNTIME_H
#define SEEN_RUNTIME_H

#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>
#include <string.h>
#include <stdint.h>
#include "reactor_abi.h"
#include "sync_abi.h"
#include "src/executor_abi.h"
#include <inttypes.h>

int64_t seen_process_fork_available(void);

// ============================================================================
// Aligned memory free — must use _aligned_free on Windows (mingw-w64)
// ============================================================================
#ifdef _WIN32
#include <malloc.h>
#define seen_aligned_free(p) _aligned_free(p)
#else
#define seen_aligned_free(p) free(p)
#endif

// ============================================================================
// Core Types
// ============================================================================

/* A String is two words in one of two forms.
 *   pointer form: the length, then the address of its bytes.
 *   inline form:  up to 14 bytes of text in the words themselves, padded
 *                 with zeros, with 0x80 | length in the last byte. No
 *                 user-space address has that top bit set.
 * The same text can have either form. Two inline strings are equal exactly
 * when their words are.
 * Read the parts only through seen_str_len and seen_str_ptr. The address
 * seen_str_ptr gives for an inline string lies inside the SeenString it was
 * given: it must not outlive that variable. SEEN_STRING_FIELDS_PRIVATE
 * renames the fields, so that a compile finds every direct use.
 *
 * Runtime functions produce the inline form only after a program's main
 * called seen_string_inline_enable. Compilers that predate the form call
 * seen_string_rc_enable instead and never meet it. */
typedef struct {
#ifdef SEEN_STRING_FIELDS_PRIVATE
    int64_t private_len;
    char* private_data;
#else
    int64_t len;
    char* data;
#endif
} SeenString;

#define SEEN_STRING_INLINE_MAX 14
#if UINTPTR_MAX == 0xFFFFFFFFFFFFFFFFULL && defined(__BYTE_ORDER__) && \
    __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
#define SEEN_STRING_INLINE 1
#endif

typedef struct { int64_t first; uint64_t last; } SeenStringWords;
_Static_assert(sizeof(SeenString) == 16 && sizeof(SeenStringWords) == 16,
    "a String is two words");

static inline SeenStringWords seen_str_words(SeenString s) {
    SeenStringWords words;
    memcpy(&words, &s, sizeof(words));
    return words;
}

static inline bool seen_str_is_inline(SeenString s) {
    return (int64_t)seen_str_words(s).last < 0;
}

static inline int64_t seen_str_len(SeenString s) {
    SeenStringWords words = seen_str_words(s);
    return (int64_t)words.last < 0
        ? (int64_t)((words.last >> 56) & 0x7f) : words.first;
}

static inline char* seen_str_ptr(const SeenString* s) {
    uint64_t last = seen_str_words(*s).last;
    return (int64_t)last < 0 ? (char*)(uintptr_t)s : (char*)(uintptr_t)last;
}

/* Pointer form: `bytes` carries a header word where the runtime counts. */
static inline SeenString seen_str_make(const char* bytes, int64_t len) {
    SeenString result = { len, (char*)(uintptr_t)bytes };
    return result;
}

/* Inline form of `len` bytes, 0 <= len <= SEEN_STRING_INLINE_MAX. */
static inline SeenString seen_str_make_inline(const char* bytes, int64_t len) {
    SeenStringWords words = { 0, (uint64_t)(0x80 | len) << 56 };
    SeenString result;
    memcpy(&words, bytes, (size_t)len);
    memcpy(&result, &words, sizeof(result));
    return result;
}

typedef struct {
    int64_t len;
    int64_t cap;
    int64_t element_size;
    void* data;
} SeenArray;

/* Native map snapshots use the Array descriptor ABI, not Vec storage. */
SeenArray* seen_arr_repack_words(SeenArray* source, int64_t width, int32_t floating);
SeenArray* HashMap_keys(void* map);
SeenArray* HashMap_values(void* map);
SeenArray* HashMap_keys_str(void* map);
SeenArray* HashMap_values_str(void* map);
SeenArray* HashMap_keys_str_str(void* map);
SeenArray* HashMap_values_str_str(void* map);
SeenArray* HashMap_keys_int_str(void* map);
SeenArray* HashMap_values_int_str(void* map);
SeenArray* BTreeMap_keys(void* map);
SeenArray* BTreeMap_values(void* map);
SeenArray* BTreeMap_keys_str(void* map);
SeenArray* BTreeMap_values_str(void* map);
SeenArray* BTreeMap_keys_str_str(void* map);
SeenArray* BTreeMap_values_str_str(void* map);
SeenArray* BTreeMap_keys_int_str(void* map);
SeenArray* BTreeMap_values_int_str(void* map);

/* Internal compiler ownership observer. Events: 1 allocate, 2 reallocate,
 * 3 native free notification, 4 pool free (nonzero callback consumes it).
 * Kinds: 0 budgeted malloc, 1 pool, 2 unbudgeted C string; a negative kind
 * carries the alignment of a budgeted aligned allocation. */
/* Unsafe: slot is an exclusively owned class `C?` holding a nonnull class
 * handle (the null-pointer niche: no Option header). Returns the handle and
 * clears the slot. Not valid for borrowed views, Strings, scalars, inline
 * aggregates or boxed `T?` payloads. */
int64_t seen_option_take_owned_handle(int64_t *slot);
int64_t seen_option_box_into_niche(int64_t box);

int64_t seen_allocation_observer_install(void *context, uint64_t entry);
int64_t seen_allocation_observer_remove(void *context);

typedef struct {
    bool success;
    SeenString output;
} CommandResult;

typedef struct {
    bool success;
    SeenArray* diagnostics;
    void* program;  // Opaque pointer to parsed program
} FrontendResult;

typedef struct {
    SeenString file;
    int64_t line;
    int64_t column;
    SeenString severity;
    SeenString message;
} FrontendDiagnostic;

typedef struct {
    int64_t limitBytes;
    int64_t usedBytes;
    int64_t peakBytes;
    int64_t allocationFailures;
} SeenMemoryStats;

typedef struct {
    int64_t limitBytes;
    int64_t usedBytes;
    int64_t peakBytes;
    int64_t remainingBytes;
    int64_t allocationFailures;
} SeenMemorySnapshot;

// A step may push or finish only after its final access to state: vector
// growth can relocate it. State starts zeroed; its first word is the phase.
typedef void (*SeenDropFrameStep)(int64_t owner, void* worklist, void* state);
void seen_drop_frames_run(int64_t owner, SeenDropFrameStep step, int64_t state_bytes);
void seen_drop_frames_push(void* worklist, int64_t owner, SeenDropFrameStep step, int64_t state_bytes);
void seen_drop_frames_finish(void* worklist);
void* seen_checked_malloc(int64_t size);

// Forward declarations for generator types
typedef struct CGenerator CGenerator;

// ============================================================================
// String Functions
// ============================================================================

// Create SeenString from C string (does not copy)
SeenString seen_cstr_to_str(const char* s);

// Convert SeenString to null-terminated C string (malloc'd copy)
char* seen_str_to_cstr(SeenString s);

// Release a C string returned by seen_str_to_cstr. Null is accepted.
void seen_cstr_free(void* value);

// Create SeenString with copy
// An owned String copied from C memory, in the layout of the active
// string mode. Use it, not seen_str_copy, for strings handed to Seen code.
SeenString seen_str_owned_cstr(const char* s, const char* context);

static inline SeenString seen_str_copy(const char* s) {
    size_t len = strlen(s);
    char* data = (char*)seen_checked_malloc((int64_t)len + 1);
    memcpy(data, s, len + 1);
    SeenString result = { len, data };
    return result;
}

// String length
int64_t seen_str_length(SeenString s);
int64_t seen_length(SeenString s);  // For LLVM backend

// Array length (declared here, implemented in .c for LLVM linking)
int64_t seen_arr_length(SeenArray a);
int64_t seen_arr_length_ptr(SeenArray* a);

// Pointer-based array accessor variants (avoid struct-by-value ABI issues)
SeenString seen_arr_get_str_ptr(SeenArray* a, int64_t idx);
FrontendDiagnostic* seen_arr_get_diag_ptr(SeenArray* a, int64_t idx);
void* seen_arr_get_ptr_ptr(SeenArray* a, int64_t idx);
void* seen_arr_get_element_ptr(SeenArray* a, int64_t idx);

// Generic length macro for C code
#define seen_length_generic(x) _Generic((x), \
    SeenString: seen_str_length, \
    SeenArray: seen_arr_length)(x)

// String concatenation (SeenString + char*)
static inline SeenString seen_str_concat(SeenString a, const char* b) {
    size_t blen = strlen(b);
    char* newdata = (char*)seen_checked_malloc(seen_str_len(a) + (int64_t)blen + 1);
    memcpy(newdata, seen_str_ptr(&a), seen_str_len(a));
    memcpy(newdata + seen_str_len(a), b, blen + 1);
    SeenString result = { seen_str_len(a) + blen, newdata };
    return result;
}

// String concatenation (SeenString + SeenString)
SeenString seen_str_concat_ss(SeenString a, SeenString b);

// Value-semantics strings (refcount header in front of the data; active only
// in programs built with automatic drop, see seen_runtime.c).
extern int32_t seen_string_rc_mode;
void seen_str_retain(SeenString s);
void seen_str_release(SeenString s);
void seen_str_free_buffer(char* data, int64_t len);
// Reference-count header word in front of a value object or String data.
// One definition for the C runtime; compiled code repeats these numbers in
// compiler_seen/src/codegen/ir_drop_glue.seen and ir_string_emit.seen, and
// tests/misc_root_tests/seen_rc_header_sync.sh fails if the two drift.
//   SEEN_RC_HEADER_STATIC  literal or runtime constant: never freed
//   SEEN_RC_HEADER_REGION  region-owned: released with its region
//   SEEN_RC_HEADER_VIEW    non-owning view (String only): retain and release
//                          skip it; a consumer that keeps it takes a copy
//   >= 1                   heap reference count
#define SEEN_RC_HEADER_STATIC INT64_MIN
#define SEEN_RC_HEADER_REGION (INT64_MIN + 1)
#define SEEN_RC_HEADER_VIEW (INT64_MIN + 2)

int64_t seen_str_header(SeenString s);
int32_t seen_str_rc_mode_active(void);
void seen_string_rc_enable(void);
void seen_string_inline_enable(void);
SeenString seen_str_own_view(SeenString s);
SeenString seen_str_take(SeenString s);
SeenString seen_str_transfer_owned(SeenString s);
void seen_str_mark_view_buffer(char* data);

// Fallible allocation and memory-budget ABI
void seen_memory_set_limit_bytes(int64_t bytes);
int64_t seen_memory_limit_bytes(void);
int64_t seen_memory_used_bytes(void);
int64_t seen_memory_reserved_bytes(void);
int64_t seen_memory_peak_bytes(void);
int64_t seen_memory_allocation_failures(void);
int64_t seen_memory_remaining_bytes(void);
int64_t seen_memory_try_reserve_bytes(int64_t size);
void seen_memory_release_bytes(int64_t size);
SeenMemoryStats seen_memory_stats(void);
SeenMemorySnapshot seen_memory_snapshot(void);
void seen_result_release_boxed_aggregate(void* result, int64_t ok_size,
    int64_t err_size);
void* seen_inline_storage_alloc(int64_t bytes, int64_t alignment);
void* seen_inline_storage_alloc_owned(int64_t bytes, int64_t alignment);
void seen_inline_storage_free(void* storage, int64_t bytes, int64_t alignment);
void* seen_try_malloc(int64_t size);
// seen_try_malloc for a value the program will own: served from the innermost
// routed region inside `region { }` (seen_link.h), else from the heap.
void* seen_value_try_malloc(int64_t size);
void* seen_try_calloc(int64_t count, int64_t size);
void* seen_try_realloc(void* old, int64_t old_size, int64_t new_size);
void* seen_checked_malloc(int64_t size);
void* seen_checked_realloc(void* old, int64_t old_size, int64_t new_size);
void* seen_checked_aligned_alloc(int64_t alignment, int64_t size);
void* seen_try_aligned_realloc(void* old, int64_t old_size, int64_t new_size, int64_t alignment);
void seen_aligned_buffer_free(void* ptr, int64_t size, int64_t alignment);
void seen_result_release_boxed_string_ok(void* result);
void seen_result_free_string_ok_owned(int64_t result);

// String equality (SeenString == char*)
static inline bool seen_str_eq(SeenString a, const char* b) {
    size_t blen = strlen(b);
    if (seen_str_len(a) != (int64_t)blen) return false;
    return memcmp(seen_str_ptr(&a), b, blen) == 0;
}

// String equality (SeenString == SeenString) - exported for LLVM backend
bool seen_str_eq_ss(SeenString a, SeenString b);
int64_t seen_str_compare(SeenString a, SeenString b);
bool seen_str_ne_ss(SeenString a, SeenString b);
bool seen_arr_contains_str(SeenArray* arr, SeenString needle);
bool seen_arr_contains_i64(SeenArray* arr, int64_t needle);
int64_t seen_arr_index_of_i64(SeenArray* arr, int64_t needle);
int64_t seen_arr_index_of_f64(SeenArray* arr, double needle);
int64_t seen_arr_index_of_str(SeenArray* arr, SeenString needle);
void seen_arr_sort_i64(SeenArray* arr);
void seen_arr_sort_f64(SeenArray* arr);
void seen_arr_sort_str(SeenArray* arr);
void Array_reverse(SeenArray* arr);

// Check if string ends with suffix
static inline bool seen_ends_with(SeenString s, const char* suffix) {
    size_t slen = strlen(suffix);
    if ((int64_t)slen > seen_str_len(s)) return false;
    return memcmp(seen_str_ptr(&s) + seen_str_len(s) - slen, suffix, slen) == 0;
}

// Check if string starts with prefix
static inline bool seen_starts_with(SeenString s, const char* prefix) {
    size_t plen = strlen(prefix);
    if ((int64_t)plen > seen_str_len(s)) return false;
    return memcmp(seen_str_ptr(&s), prefix, plen) == 0;
}

// Substring
SeenString seen_substring(SeenString s, int64_t start, int64_t end);

// Integer to string
SeenString seen_int_to_string(int64_t n);
SeenString seen_uint_to_string(uint64_t n);

// Bool to string
SeenString seen_bool_to_string(bool b);

// ============================================================================
// Shared Error State
// ============================================================================

int64_t seen_error_code(void);
int64_t seen_error_subsystem(void);
void seen_error_clear(void);
int64_t seen_error_message_ptr(void);
int64_t seen_error_message_len(void);
void seen_error_set_cstr(int64_t subsystem, int64_t code, const char* message);
double seen_ptr_deref_f64(int64_t ptr);

// Wrapping integer arithmetic (never traps); the compiler lowers these inline.
int64_t seen_int_wrapping_add(int64_t a, int64_t b);
int64_t seen_int_wrapping_sub(int64_t a, int64_t b);
int64_t seen_int_wrapping_mul(int64_t a, int64_t b);

// Math helpers used by the stdlib wrappers.
double seen_math_positive_infinity(void);
double seen_math_negative_infinity(void);
double seen_math_nan(void);
double seen_math_sqrt(double x);
double seen_math_sin(double x);
double seen_math_cos(double x);
double seen_math_tan(double x);
double seen_math_asin(double x);
double seen_math_acos(double x);
double seen_math_atan(double x);
double seen_math_atan2(double y, double x);
double seen_math_floor(double x);
double seen_math_ceil(double x);
double seen_math_pow(double x, double y);
double seen_math_exp(double x);
double seen_math_exp2(double x);
double seen_math_log(double x);
double seen_math_log2(double x);
double seen_math_log10(double x);
double seen_math_fmod(double x, double y);
double seen_math_cbrt(double x);
double seen_math_hypot(double x, double y);
double seen_math_sinh(double x);
double seen_math_cosh(double x);
double seen_math_tanh(double x);
double seen_math_round(double x);
double seen_math_asinh(double x);
double seen_math_acosh(double x);
double seen_math_atanh(double x);
double seen_math_copysign(double x, double y);
int64_t seen_math_popcount_i64(int64_t x);
int64_t seen_math_clz_i64(int64_t x);
int64_t seen_math_ctz_i64(int64_t x);
int64_t seen_math_rotate_left_i64(int64_t x, int64_t shift);
int64_t seen_math_rotate_right_i64(int64_t x, int64_t shift);
int64_t seen_math_byteswap_i64(int64_t x);
double seen_parse_float_range(SeenString text, int64_t start, int64_t end);

// Char (Unicode code point) to string
SeenString seen_char_to_str(int64_t c);
SeenString seen_char_to_owned_string(int64_t c);

// Get character at index (returns code point)
int64_t seen_char_at(SeenString s, int64_t index);
int64_t seen_char_at_checked(SeenString s, int64_t index, const char* file, int64_t line);
void seen_bounds_fail(int64_t idx, int64_t len, const char* file, int64_t line);
void seen_arr_bounds_guard(SeenArray* arr, int64_t idx, const char* file, int64_t line);
void seen_bounds_strict_enable(void);

// Char to Int conversion (identity since Char is stored as i64)
int64_t Char_toInt(int64_t c);

// Create a string from an integer character code (Unicode code point)
// JavaScript-like String.fromCharCode functionality
SeenString String_fromCharCode(int64_t code);

// ============================================================================
// Char Classification & Conversion Functions (ASCII)
// ============================================================================

int64_t Char_isDigit(int64_t c);
int64_t Char_isAlpha(int64_t c);
int64_t Char_isAlphanumeric(int64_t c);
int64_t Char_isUpperCase(int64_t c);
int64_t Char_isLowerCase(int64_t c);
int64_t Char_isWhitespace(int64_t c);
int64_t Char_toUpperCase(int64_t c);
int64_t Char_toLowerCase(int64_t c);

// ============================================================================
// String Case Conversion, Parsing & Utility Functions
// ============================================================================

SeenString String_toUpperCase(SeenString s);
SeenString String_toLowerCase(SeenString s);
int64_t String_toInt(SeenString s);
double  String_toFloat(SeenString s);
SeenString String_reverse(SeenString s);
int64_t String_isEmpty(SeenString s);
int64_t String_count(SeenString s, SeenString needle);
SeenString seen_str_repeat(SeenString text, int64_t times);
int64_t seen_vec_try_with_capacity(int64_t capacity);
int64_t seen_vec_try_with_capacity_str(int64_t capacity);
int64_t seen_vec_try_with_capacity_float(int64_t capacity);

// Unwrap functions for optional types
int64_t Int_unwrap(int64_t val);
void* Optional_unwrap(void* ptr);

// Runtime-backed Vec conversion helpers.
void* Vec_toArray(void* vecPtr);
void* Vec_toArray_str(void* vecPtr);
void* Vec_toArray_float(void* vecPtr);
int64_t Vec_tryPush(void* vecPtr, int64_t value);
int64_t Vec_tryPushOwned(void* vecPtr, int64_t value, void (*drop_value)(int64_t));
int64_t Vec_tryPush_str(void* vecPtr, SeenString value);
int64_t Vec_tryPush_float(void* vecPtr, double value);
int64_t Vec_tryEnsureCapacity(void* vecPtr, int64_t capacity);
int64_t Vec_tryEnsureCapacity_str(void* vecPtr, int64_t capacity);
int64_t Vec_tryEnsureCapacity_float(void* vecPtr, int64_t capacity);
int64_t Vec_tryToArray(void* vecPtr);
int64_t Vec_tryToArray_str(void* vecPtr);
int64_t Vec_tryToArray_float(void* vecPtr);

int64_t HashMap_getUnchecked(void* mapPtr, int64_t key);
int64_t HashMap_getUnchecked_str(void* mapPtr, SeenString key);
SeenString HashMap_getUnchecked_str_str(void* mapPtr, SeenString key);
SeenString HashMap_getUnchecked_int_str(void* mapPtr, int64_t key);

// Alias for compatibility
static inline char* seen_to_string(int64_t n) {
    char* buf = (char*)seen_checked_malloc(32);
    sprintf(buf, "%" PRId64, n);
    return buf;
}

// Check if string contains substring
static inline bool seen_contains(SeenString s, const char* needle) {
    size_t nlen = strlen(needle);
    if (nlen == 0) return true;
    if ((int64_t)nlen > seen_str_len(s)) return false;
    for (int64_t i = 0; i <= seen_str_len(s) - (int64_t)nlen; i++) {
        if (memcmp(seen_str_ptr(&s) + i, needle, nlen) == 0) return true;
    }
    return false;
}

// ============================================================================
// Array Functions (exported for LLVM linking)
// ============================================================================

// Get string from array
SeenString seen_arr_get_str(SeenArray a, int64_t idx);

// Create empty string array
SeenArray seen_arr_new_str(void);

// Create empty pointer array
SeenArray seen_arr_new_ptr(void);

// Create heap-allocated string array
SeenArray* seen_arr_new_str_ptr(void);

// Create heap-allocated pointer array
SeenArray* seen_arr_new_ptr_ptr(void);

// Create array with custom element_size (for data types)
SeenArray* seen_arr_new_with_size_ptr(int64_t element_size);
SeenArray* seen_arr_new_typed_ptr(int64_t element_size, int64_t alignment);
SeenArray* seen_arr_new_typed_zero(int64_t size, int64_t alignment, int64_t count);
SeenArray* seen_arr_new_typed_filled(int64_t size, int64_t alignment,
    int64_t count, const void* value, void (*retain_element)(int64_t));
int64_t seen_arr_try_reserve_typed(SeenArray* arr, int64_t additional, int64_t alignment);
void seen_arr_reserve_typed(SeenArray* arr, int64_t additional, int64_t alignment);
void seen_arr_insert_typed(SeenArray* arr, int64_t index, const void* value,
    int64_t size, int64_t alignment);
int64_t seen_arr_push_typed(SeenArray* arr, const void* value, int64_t alignment);
SeenArray* seen_arr_take_typed(SeenArray* arr, int64_t alignment);
SeenArray* seen_arr_clone_typed(SeenArray* source, int64_t alignment,
    void (*retain_element)(int64_t));
void seen_arr_free_typed(SeenArray* arr, int64_t alignment);


// Create numeric arrays pre-filled with a scalar value
SeenArray* seen_arr_new_filled_i64(int64_t count, int64_t value);
SeenArray* seen_arr_new_filled_double(int64_t count, double value);

// Push string to array
void seen_arr_push_str(SeenArray* arr, SeenString s);

// Push i64 by value (not pointer) - for Array<Int>
void seen_arr_push_i64(SeenArray* arr, int64_t val);

// Push f64 by value - for Array<Float>
void seen_arr_push_f64(SeenArray* arr, double val);

// Generic push for pointer types
void seen_arr_push_ptr(SeenArray* arr, void* p);

// Clear array (reset length to 0 without freeing buffer)
void seen_arr_clear(SeenArray* arr);

// Relocation primitives: insert/remove shift elements by memmove; truncate
// forgets the tail; drop_range drops a tail in automatic-drop programs.
// Reference-counted immutable value object payloads.
void* seen_value_alloc(int64_t bytes, int64_t alignment);
void* seen_value_alloc_owned(int64_t bytes, int64_t alignment);
void* seen_region_value_alloc(int64_t bytes);
void seen_value_region_cleanup(void* payload, void (*destroy_fields)(int64_t));
/* True: queued once in the owning region; false: caller destroys heap value. */
bool seen_region_defer_drop(void* payload, void (*destroy_owned)(int64_t));
void seen_region_drop_now(int64_t payload, void (*cleanup)(int64_t));
int64_t seen_region_inline_begin_cleanup(void* address, void (*cleanup)(int64_t));
void seen_value_retain(void* payload);
bool seen_value_release(void* payload);
void seen_value_free(void* payload, int64_t bytes, int64_t alignment);
void seen_value_track_global(void* slot, void (*drop_slot)(int64_t), int64_t thread_local_slot);

void seen_arr_insert_from(SeenArray* arr, int64_t idx, const void* value, int64_t size);
void seen_arr_remove_into(SeenArray* arr, int64_t idx, void* out, int64_t size);
void seen_arr_insert_i64(SeenArray* arr, int64_t idx, int64_t val);
void seen_arr_insert_f64(SeenArray* arr, int64_t idx, double val);
void seen_arr_insert_str(SeenArray* arr, int64_t idx, SeenString s);
int64_t seen_arr_remove_at_i64(SeenArray* arr, int64_t idx);
double seen_arr_remove_at_f64(SeenArray* arr, int64_t idx);
SeenString seen_arr_remove_at_str(SeenArray* arr, int64_t idx);
void seen_arr_truncate(SeenArray* arr, int64_t new_len);
void seen_arr_reserve(SeenArray* arr, int64_t additional);
int64_t seen_arr_try_reserve(SeenArray* arr, int64_t additional);
void seen_arr_drop_range(SeenArray* arr, int64_t from, void (*drop_value)(int64_t));
void seen_arr_drop_range_typed(SeenArray* arr, int64_t from, int64_t element_size, void (*drop_element)(int64_t));
void seen_arr_drop_drained_typed(SeenArray* arr, int64_t from, int64_t element_size, int64_t alignment, void (*drop_element)(int64_t));
SeenArray* seen_arr_take(SeenArray* arr);
void seen_arr_forget_at(SeenArray* arr, int64_t idx);

// Release array backing storage while keeping the array handle usable.
void seen_arr_release(SeenArray* arr);
void seen_arr_release_i64(SeenArray* arr);
void seen_arr_release_f64(SeenArray* arr);
void seen_arr_release_str(SeenArray* arr);

// Release array backing storage and the heap-allocated array header.
void seen_arr_free(SeenArray* arr);

// Generic Array_push (for generated code)
int64_t Array_push(SeenArray* arr, void* element);
// Generic Array_set (for generated code)
void Array_set(SeenArray* arr, int64_t index, void* element);

// Get FrontendDiagnostic from array
FrontendDiagnostic* seen_arr_get_diag(SeenArray a, int64_t idx);

// Generic get for pointer types (arrays of pointers - class types)
void* seen_arr_get_ptr(SeenArray a, int64_t idx);

// Generic get for inline elements (data types stored by value)
void* seen_arr_get_element(SeenArray a, int64_t idx);

// Get i64 value from array at index (for @derive(Deserialize))
int64_t seen_arr_get_i64(SeenArray* arr, int64_t idx);

// JSON derive helpers
void seen_json_key_int(int64_t jb_handle, SeenString key, int64_t val);
void seen_json_key_str(int64_t jb_handle, SeenString key, SeenString val);
void seen_json_key_float(int64_t jb_handle, SeenString key, double val);
void seen_json_key_bool(int64_t jb_handle, SeenString key, int64_t val);
void seen_json_key_null(int64_t jb_handle, SeenString key);
SeenString seen_json_end_object(int64_t jb_handle);
int64_t seen_json_start_object(int64_t unused);
SeenString seen_json_object_get(SeenString json, SeenString key);
int64_t seen_json_decode_int(SeenString raw);
double seen_json_decode_float(SeenString raw);
SeenString seen_json_encode_float(double value);
SeenString seen_json_decode_string(SeenString raw);
int64_t seen_json_decode_bool(SeenString raw);

// ============================================================================
// Print Functions
// ============================================================================

void println_cstr(const char* s);
void println_str(SeenString s);
void println(SeenString s);  // For LLVM backend
void print(SeenString s);    // Print without newline
void eprintln(SeenString s); // The same two on standard error
void eprint(SeenString s);

#define println_generic(x) _Generic((x), \
    char*: println_cstr, \
    const char*: println_cstr, \
    SeenString: println_str)(x)

// ============================================================================
// File I/O Functions
// ============================================================================

// Read entire file to string
SeenString readText(SeenString path);

// Write string to file
bool writeText(SeenString path, SeenString content);

// Move an open file descriptor to an absolute byte offset
bool seen_file_seek(int64_t fd, int64_t offset);
bool __FileSeek(int64_t fd, int64_t offset);

// Atomically replace destination with a same-filesystem temporary file.
bool seen_replace_file(SeenString source, SeenString destination);

// Durably write a complete text value to an exclusive same-directory
// temporary file and atomically replace destination. Existing symlink/reparse
// destinations are rejected rather than followed.
bool seen_write_text_atomic(SeenString destination, SeenString content);

// Stable filesystem/direct-I/O status ABI. Higher-level validation, policy,
// traversal, fallback decisions, and cleanup sequencing remain native Seen.
enum {
    SEEN_FS_OK = 0,
    SEEN_FS_INVALID = 1,
    SEEN_FS_UNSUPPORTED = 2,
    SEEN_FS_OPEN_FAILED = 3,
    SEEN_FS_IO_FAILED = 4,
    SEEN_FS_NOT_FOUND = 5,
    SEEN_FS_EXISTS = 6,
    SEEN_FS_RANGE = 7,
    SEEN_FS_BUSY = 8,
    SEEN_FS_CROSS_DEVICE = 9,
    SEEN_FS_NOT_DIRECTORY = 10,
    SEEN_FS_SYMLINK = 11,
    SEEN_FS_NO_SPACE = 12,
    SEEN_FS_ALIGNMENT = 13,
    SEEN_FS_END = 14
};

/* flags: read=1, write=2, create=4, truncate=8, append=16, exclusive=32,
   directory=64, no-follow=128, nonblocking=256 (unsupported if unavailable).
   Post-open failure removes only a successfully exclusive-created path,
   closes the descriptor once, and preserves the primary native status. */
int32_t seen_fs_open(int64_t path_len, const char *path_data, int32_t flags,
                     int32_t direct_mode, uint64_t *out_handle,
                     uint64_t *out_alignment, int32_t *out_direct_active,
                     uint64_t *out_fallback_count);
/* POSIX close consumes and clears the opaque owner even on failure; never retry
   the underlying descriptor. The value form has the same consumption contract. */
int32_t seen_fs_close(uint64_t *handle);
int32_t seen_fs_close_value(uint64_t handle);
int32_t seen_fs_metadata(uint64_t handle, uint64_t *out_size,
                         int32_t *out_kind, uint64_t *out_mode,
                         int64_t *out_mtime_ns, uint64_t *out_device,
                         uint64_t *out_inode, uint64_t *out_links);
int32_t seen_fs_read_at(uint64_t handle, uint64_t file_offset, void *buffer,
                        uint64_t buffer_length, uint64_t buffer_offset,
                        uint64_t count, uint64_t *out_read);
int32_t seen_fs_write_at(uint64_t handle, uint64_t file_offset,
                         const void *buffer, uint64_t buffer_length,
                         uint64_t buffer_offset, uint64_t count,
                         uint64_t *out_written);
int32_t seen_fs_pread_array(uint64_t handle, uint64_t file_offset,
                            SeenArray *bytes, int64_t array_offset,
                            int64_t count, uint64_t *out_read);
int32_t seen_fs_pwrite_array(uint64_t handle, uint64_t file_offset,
                             SeenArray *bytes, int64_t array_offset,
                             int64_t count, uint64_t *out_written);
// Result-returning forms avoid requiring foreign out-pointer writes to be
// observed by bootstrap-generated Seen code. Nonnegative values are byte
// counts; negative values are negated SEEN_FS_* status codes.
int64_t seen_fs_pread_array_result(uint64_t handle, uint64_t file_offset,
                                  SeenArray *bytes, int64_t array_offset,
                                  int64_t count);
int64_t seen_fs_pwrite_array_result(uint64_t handle, uint64_t file_offset,
                                   SeenArray *bytes, int64_t array_offset,
                                   int64_t count);
int32_t seen_fs_sync(uint64_t handle, int32_t data_only);
int32_t seen_fs_preallocate(uint64_t handle, uint64_t offset, uint64_t length);
int32_t seen_fs_truncate(uint64_t handle, uint64_t length);
int32_t seen_fs_punch_hole(uint64_t handle, uint64_t offset, uint64_t length);
int32_t seen_fs_space(uint64_t handle, uint64_t *out_available,
                      uint64_t *out_total, uint64_t *out_block_size);
int32_t seen_fs_lock(uint64_t handle, int32_t exclusive, int32_t wait);
int32_t seen_fs_unlock(uint64_t handle);
int32_t seen_fs_random_u64(uint64_t *out_value);
int32_t seen_fs_create_directory(int64_t path_len, const char *path_data,
                                 uint64_t mode);
int32_t seen_fs_path_kind(int64_t path_len, const char *path_data,
                          int32_t *out_kind);
int64_t seen_fs_path_kind_result(int64_t path_len, const char *path_data);
int32_t seen_fs_remove_path(int64_t path_len, const char *path_data,
                            int32_t directory);
int32_t seen_fs_rename(int64_t source_len, const char *source_data,
                       int64_t destination_len, const char *destination_data,
                       int32_t no_replace);
int32_t seen_fs_symlink(int64_t target_len, const char *target_data,
                        int64_t link_len, const char *link_data);
SeenString seen_fs_readlink(int64_t path_len, const char *path_data,
                            int32_t *out_status);
int32_t seen_fs_directory_open(int64_t path_len, const char *path_data,
                               uint64_t *out_handle);
SeenString seen_fs_directory_next(uint64_t handle, int32_t *out_kind,
                                  int32_t *out_status);
int64_t seen_fs_directory_advance(uint64_t handle);
SeenString seen_fs_directory_current_name(uint64_t handle);
int32_t seen_fs_directory_close(uint64_t *handle);
int32_t seen_fs_directory_close_value(uint64_t handle);
int32_t seen_fs_filesystem_kind(int64_t path_len, const char *path_data,
                                int32_t *out_kind);
int64_t seen_fs_filesystem_kind_result(int64_t path_len,
                                       const char *path_data);

#if defined(SEEN_TEST_ATOMIC_IO_FAILURE_INJECTION)
enum {
    SEEN_ATOMIC_IO_FAIL_NONE = 0,
    SEEN_ATOMIC_IO_FAIL_WRITE = 1,
    SEEN_ATOMIC_IO_FAIL_SYNC = 2,
    SEEN_ATOMIC_IO_FAIL_CLOSE = 3,
    SEEN_ATOMIC_IO_FAIL_RENAME = 4
};

// Focused runtime-test hook; never present in production runtime builds.
void seen_test_atomic_write_fail_stage(int64_t stage);
void seen_test_atomic_write_force_collisions(int64_t attempts);
#endif

// ============================================================================
// Process Functions
// ============================================================================

// Run shell command
CommandResult runCommand(SeenString cmd);

// Execute a version-coupled helper without shell parsing. The helper receives
// exactly "--request <request_path>".
int64_t __ExecuteProgramRequest(SeenString path, SeenString request_path);

// Absolute path of the running Seen executable, or an empty string when the
// platform cannot determine it.
SeenString __CurrentExecutablePath(void);

// Absolute current working directory, or an empty string on failure.
SeenString __CurrentWorkingDirectory(void);

// Check if command was successful
bool commandWasSuccessful(CommandResult result);

// ============================================================================
// Environment Functions
// ============================================================================

// Get command line arguments
SeenArray args(void);
SeenArray* __GetCommandLineArgs(void);
void seen_args_release_strings(SeenArray* arguments);

// Initialize runtime with argc/argv (call from main).  When deterministic
// execution is enabled, invalid or over-bound launch inputs fail closed with
// exit status 70 before this function returns.
void seen_runtime_init(int argc, char** argv);

// ============================================================================
// Panic Functions
// ============================================================================

// Called when integer overflow is detected (with --panic-on-overflow flag)
void seen_panic_overflow(const char* op, int64_t left, int64_t right);
void seen_null_deref_panic(const char* module, int64_t line, int64_t kind);
void seen_div_zero_panic(const char* module, int64_t line);
void seen_panic_overflow_kind(int64_t kind, int64_t left, int64_t right);

// ============================================================================
// StringBuilder
// ============================================================================

// One growable contiguous byte buffer. `parts` is a byte array
// (element_size == 1) whose len is the authoritative length and whose cap is
// the allocation size; the bytes start 32 bytes in, behind an 8-byte word
// holding the non-owning view marker SEEN_RC_HEADER_VIEW. totalLength mirrors len
// after every runtime call.
// The 16-byte shape is fixed: compiled Seen code allocates and reads it.
typedef struct {
    SeenArray* parts;
    int64_t totalLength;
} StringBuilder;

// LLVM backend uses pointer-based calling convention - these are declared
// as external functions implemented in seen_runtime.c
void* StringBuilder_new(void);
// Consumes the mutable builder and its storage. Regional owners defer until
// region exit, preserving aliases; NULL and an already-detached parts field
// need no storage cleanup. The public 16-byte header shape is unchanged.
void seen_sb_free(void* sb);
// Source foreign calls use the established i64 class-handle ABI; generated
// glue uses the pointer entry above. Keep the two LLVM declarations distinct.
void seen_sb_free_owned(int64_t sb);
void* StringBuilder_new_with_capacity(int64_t cap);
int64_t StringBuilder_append(void* sb, SeenString text);
SeenString StringBuilder_toString(void* sb);
SeenString seen_string_builder_flatten(SeenArray* parts, int64_t totalLength);
SeenString seen_string_builder_flatten_owned(SeenArray* parts, int64_t totalLength);
SeenString seen_string_clone_owned(SeenString value);
void seen_string_release_owned(SeenString value);
SeenString seen_string_view_bytes(const uint8_t* data, int64_t length);

void* seen_byte_array_new(int64_t capacity);
int64_t seen_byte_array_len(void* handle);
int64_t seen_byte_array_capacity(void* handle);
bool seen_byte_array_try_reserve(void* handle, int64_t required);
void seen_byte_array_clear(void* handle);
void seen_byte_array_release(void* handle);
void seen_byte_array_push(void* handle, int64_t value);
void seen_byte_array_append(void* handle, void* other_handle);
int64_t seen_byte_array_get(void* handle, int64_t index);
void seen_byte_array_set(void* handle, int64_t index, int64_t value);
void seen_byte_array_fill(void* handle, int64_t value);
void* seen_byte_array_slice(void* handle, int64_t start, int64_t end);
void seen_byte_array_reverse(void* handle);
SeenArray* seen_byte_array_to_int_array(void* handle);

void* seen_i32_buffer_new(int64_t capacity);
int64_t seen_primitive_buffer_capacity(void* handle);
bool seen_primitive_buffer_try_reserve(void* handle, int64_t required);
void seen_primitive_buffer_release(void* handle);
int64_t seen_i32_buffer_len(void* handle);
void seen_i32_buffer_clear(void* handle);
void seen_i32_buffer_push(void* handle, int64_t value);
int64_t seen_i32_buffer_get(void* handle, int64_t index);
void seen_i32_buffer_set(void* handle, int64_t index, int64_t value);
void* seen_i64_buffer_new(int64_t capacity);
int64_t seen_i64_buffer_len(void* handle);
void seen_i64_buffer_clear(void* handle);
void seen_i64_buffer_push(void* handle, int64_t value);
int64_t seen_i64_buffer_get(void* handle, int64_t index);
void seen_i64_buffer_set(void* handle, int64_t index, int64_t value);
void* seen_f32_buffer_new(int64_t capacity);
int64_t seen_f32_buffer_len(void* handle);
void seen_f32_buffer_clear(void* handle);
void seen_f32_buffer_push(void* handle, double value);
double seen_f32_buffer_get(void* handle, int64_t index);
void seen_f32_buffer_set(void* handle, int64_t index, double value);
SeenArray* seen_f32_array_from_le_bytes(SeenArray* bytes, int64_t offset, int64_t count);
SeenArray* seen_f32_array_to_le_bytes(SeenArray* values);
bool seen_f32_array_copy_from_le_bytes(SeenArray* bytes, int64_t offset, int64_t count, SeenArray* target);
bool seen_f32_array_append_le_bytes(SeenArray* bytes, SeenArray* values);
void* seen_f64_buffer_new(int64_t capacity);
int64_t seen_f64_buffer_len(void* handle);
void seen_f64_buffer_clear(void* handle);
void seen_f64_buffer_push(void* handle, double value);
double seen_f64_buffer_get(void* handle, int64_t index);
void seen_f64_buffer_set(void* handle, int64_t index, double value);
bool StringBuilder_writeToFile_impl(void* sb, SeenString path);
int64_t StringBuilder_length(void* sb);
void StringBuilder_clear_impl(void* sb);
int64_t StringBuilder_appendFloat(void* sb, double f);
int64_t StringBuilder_appendInt(void* sb, int64_t n);
int64_t StringBuilder_appendChar(void* sb, int64_t ch);
// Direct byte access for seen_std's StringBuilder methods. Each function takes
// the builder's `parts` buffer; the ones that change the length return the new
// length. seen_sb_view borrows the bytes without copying; the view is valid
// until the builder is next modified or freed.
SeenString seen_sb_view(SeenArray* bytes);
SeenString StringBuilder_view(void* sb);
int64_t seen_sb_capacity(SeenArray* bytes);
void seen_sb_reserve(SeenArray* bytes, int64_t additional);
int64_t seen_sb_byte_at(SeenArray* bytes, int64_t index);
void seen_sb_set_byte(SeenArray* bytes, int64_t index, int64_t value);
int64_t seen_sb_append_byte(SeenArray* bytes, int64_t value);
int64_t seen_sb_append_slice(SeenArray* bytes, SeenString text, int64_t start,
    int64_t end);
int64_t seen_sb_truncate(SeenArray* bytes, int64_t length);
void seen_sb_shrink(SeenArray* bytes);
bool seen_sb_contains(SeenArray* bytes, SeenString needle);
int64_t seen_sb_index_of(SeenArray* bytes, SeenString needle, int64_t start);
bool seen_sb_line_contains(SeenArray* bytes, SeenString needle,
    SeenString alternatives);

// Compatibility helpers for C code written against the value-based builder.
static inline StringBuilder StringBuilder_new_value(void) {
    StringBuilder sb = { NULL, 0 };
    return sb;
}

// Fast-path push for string arrays (skips validation, relies on LTO inlining)
static inline void seen_arr_push_str_fast(SeenArray* arr, SeenString s) {
    if (__builtin_expect(arr->len >= arr->cap, 0)) {
        if (arr->cap > INT64_MAX / 2) return;
        int64_t new_cap = arr->cap == 0 ? 8 : arr->cap * 2;
        if (new_cap > INT64_MAX / (int64_t)sizeof(SeenString)) return;
        void* new_data = seen_try_realloc(arr->data,
            arr->cap * (int64_t)sizeof(SeenString),
            new_cap * (int64_t)sizeof(SeenString));
        if (!new_data) return;
        arr->cap = new_cap;
        arr->data = new_data;
    }
    ((SeenString*)arr->data)[arr->len++] = s;
}

static inline bool StringBuilder_tryAppend_value(StringBuilder* sb, SeenString text) {
    if (!sb || seen_str_len(text) < 0) return false;
    (void)StringBuilder_append(sb, text);
    return true;
}

static inline void StringBuilder_append_value(StringBuilder* sb, SeenString text) {
    (void)StringBuilder_append(sb, text);
}

static inline void StringBuilder_appendLine(StringBuilder* sb, SeenString text) {
    (void)StringBuilder_append(sb, text);
    (void)StringBuilder_append(sb, seen_cstr_to_str("\n"));
}

static inline void StringBuilder_clear(StringBuilder* sb) {
    StringBuilder_clear_impl(sb);
}

static inline SeenString StringBuilder_toString_value(StringBuilder* sb) {
    return StringBuilder_toString(sb);
}

// ============================================================================
// String Utility Functions (from str.string module)
// ============================================================================

// Split string by delimiter
SeenArray split(SeenString text, SeenString delimiter);

// Trim whitespace
SeenString trim(SeenString text);

// Check if starts with prefix
bool startsWith(SeenString text, SeenString prefix);

// Check if ends with suffix
bool endsWith(SeenString text, SeenString suffix);

// Check if contains substring
bool contains(SeenString text, SeenString needle);
bool seen_string_contains_fast(SeenString text, SeenString needle);
bool seen_string_starts_with_fast(SeenString text, SeenString prefix);
bool seen_string_ends_with_fast(SeenString text, SeenString suffix);
int64_t seen_string_index_of_fast(SeenString text, SeenString needle, int64_t start);
int64_t seen_string_last_index_of_fast(SeenString text, SeenString needle);

// Find index of substring
int64_t indexOf(SeenString text, SeenString needle, int64_t start);

// Find last index of substring
int64_t lastIndexOf(SeenString text, SeenString needle, int64_t start);

// The same, for the methods of String.
SeenString seen_text_trim(SeenString text);
bool seen_text_startsWith(SeenString text, SeenString prefix);
bool seen_text_endsWith(SeenString text, SeenString suffix);
bool seen_text_contains(SeenString text, SeenString needle);
int64_t seen_text_indexOf(SeenString text, SeenString needle, int64_t start);
int64_t seen_text_lastIndexOf(SeenString text, SeenString needle, int64_t start);

// ============================================================================
// Stdin/Stdout Functions (for LSP and interactive programs)
// ============================================================================

// Read a single line from stdin (blocking, includes newline if present)
SeenString __ReadStdinLine(void);

// Read exactly N bytes from stdin (blocking)
SeenString __ReadStdinBytes(int64_t count);

// Flush stdout buffer
void __FlushStdout(void);

// Print string to stdout without newline (for LSP Content-Length headers)
void __PrintRaw(SeenString s);

// ============================================================================
// Profiling Runtime Functions (for @profile decorator)
// ============================================================================

// Profile entry for tracking function call statistics
typedef struct {
    const char* name;           // Function name
    uint64_t call_count;        // Number of times called
    uint64_t total_ns;          // Total time spent in nanoseconds
    uint64_t start_ns;          // Start time of current call (for nested tracking)
    uint64_t self_ns;           // Time excluding children
    int depth;                  // Current call depth (for recursion)
} SeenProfileEntry;

// Called when entering a profiled function
void __seen_profile_enter(const char* func_name);

// Called when exiting a profiled function
void __seen_profile_exit(const char* func_name);

// Print profiling report (called automatically at program exit)
void __seen_profile_report(void);

// Initialize profiling system
void __seen_profile_init(void);

// ============================================================================
// Component Framework Runtime (for @component decorator)
// ============================================================================

// Register a component with the global registry
// Returns the component ID, or -1 on failure
int64_t __seen_component_register(SeenString name, int64_t parent_id);

// Unregister a component and remove from registry
void __seen_component_unregister(int64_t id);

// Set component state (0=Uninitialized, 1=Initialized, 2=Mounted, 3=Unmounted, 4=Destroyed)
void __seen_component_set_state(int64_t id, int64_t state);

// Get children of a component as an Array<Int>
SeenArray* __seen_component_get_children(int64_t id);

// Mount component tree recursively (depth-first)
void __seen_component_mount_tree(int64_t id);

// Unmount component tree recursively (reverse order)
void __seen_component_unmount_tree(int64_t id);

// Destroy component tree recursively (reverse order)
void __seen_component_destroy_tree(int64_t id);

// ============================================================================
// Store Framework Runtime (for @store decorator)
// ============================================================================

// Log a store mutation
void __seen_store_log_mutation(SeenString method_name, SeenString field_name);

// Take a store snapshot
void __seen_store_take_snapshot(void);

// Get total mutation count
int64_t __seen_store_get_mutation_count(void);

// Set current frame for mutation tracking
void __seen_store_set_frame(int64_t frame);

// ============================================================================
// Middleware Framework Runtime (for @middleware_stack decorator)
// ============================================================================

// Increment middleware invocation counter
void __seen_middleware_increment_count(void);

// Get middleware invocation count
int64_t __seen_middleware_get_count(void);

// ============================================================================
// CPU Feature Detection (for SIMD multi-versioned codegen)
// ============================================================================

// Detect CPU features (called automatically at startup)
void seen_cpu_detect(void);

// Check if a specific CPU feature is available (e.g., "avx2", "sse4.2", "neon", "riscv64", "rvv")
int64_t seen_cpu_has_feature(SeenString name);

// Returns SIMD tier: 0=scalar, 1=SSE4.2, 2=AVX2, 3=AVX-512, 4=NEON, 5=SVE
int64_t seen_cpu_simd_tier(void);

// ============================================================================
// Perf Dashboard JSON Export
// ============================================================================

// Export runtime performance stats (CPU features, SIMD tier) as JSON to a file
void seen_perf_export_json(SeenString path);

// ============================================================================
// SIMD Vector Runtime Functions
// ============================================================================

// 4-wide float (SSE)
void* seen_simd_f4_splat(double val);
void* seen_simd_f4_add(void* a, void* b);
void* seen_simd_f4_sub(void* a, void* b);
void* seen_simd_f4_mul(void* a, void* b);
void* seen_simd_f4_div(void* a, void* b);
void* seen_simd_f4_min(void* a, void* b);
void* seen_simd_f4_max(void* a, void* b);
double seen_simd_f4_sum(void* a);
double seen_simd_f4_dot(void* a, void* b);
void* seen_simd_f4_load(void* ptr);
void seen_simd_f4_store(void* vec, void* ptr);
void seen_simd_f4_splat_into(void* out, double val);
void seen_simd_f4_add_into(void* out, void* a, void* b);
void seen_simd_f4_sub_into(void* out, void* a, void* b);
void seen_simd_f4_mul_into(void* out, void* a, void* b);
void seen_simd_f4_div_into(void* out, void* a, void* b);
void seen_simd_f4_min_into(void* out, void* a, void* b);
void seen_simd_f4_max_into(void* out, void* a, void* b);
void seen_simd_f4_load_into(void* out, void* ptr);

// 8-wide float (AVX2)
void* seen_simd_f8_splat(double val);
void* seen_simd_f8_add(void* a, void* b);
void* seen_simd_f8_sub(void* a, void* b);
void* seen_simd_f8_mul(void* a, void* b);
void* seen_simd_f8_div(void* a, void* b);
void* seen_simd_f8_min(void* a, void* b);
void* seen_simd_f8_max(void* a, void* b);
double seen_simd_f8_sum(void* a);
double seen_simd_f8_dot(void* a, void* b);
void* seen_simd_f8_load(void* ptr);
void seen_simd_f8_store(void* vec, void* ptr);
void seen_simd_f8_splat_into(void* out, double val);
void seen_simd_f8_add_into(void* out, void* a, void* b);
void seen_simd_f8_sub_into(void* out, void* a, void* b);
void seen_simd_f8_mul_into(void* out, void* a, void* b);
void seen_simd_f8_div_into(void* out, void* a, void* b);
void seen_simd_f8_min_into(void* out, void* a, void* b);
void seen_simd_f8_max_into(void* out, void* a, void* b);
void seen_simd_f8_load_into(void* out, void* ptr);

// Auto-dispatch SIMD array operations
double seen_simd_reduce_sum(void* arr_data, int64_t len);
double seen_simd_dot_product(void* a_data, void* b_data, int64_t len);
double seen_simd_reduce_min(void* arr_data, int64_t len);
double seen_simd_reduce_max(void* arr_data, int64_t len);
void seen_simd_prefix_sum(void* arr_data, int64_t len);

// Seen stdlib compatibility wrappers over Array<Float> (double storage).
int64_t __simd_f4_splat(double val);
int64_t __simd_f4_load(int64_t ptr);
void __simd_f4_store(int64_t vec, int64_t ptr);
int64_t __simd_f4_add(int64_t a, int64_t b);
int64_t __simd_f4_sub(int64_t a, int64_t b);
int64_t __simd_f4_mul(int64_t a, int64_t b);
int64_t __simd_f4_div(int64_t a, int64_t b);
int64_t __simd_f4_min(int64_t a, int64_t b);
int64_t __simd_f4_max(int64_t a, int64_t b);
double __simd_f4_sum(int64_t a);
double __simd_f4_dot(int64_t a, int64_t b);
int64_t __simd_f8_splat(double val);
int64_t __simd_f8_load(int64_t ptr);
void __simd_f8_store(int64_t vec, int64_t ptr);
int64_t __simd_f8_add(int64_t a, int64_t b);
int64_t __simd_f8_sub(int64_t a, int64_t b);
int64_t __simd_f8_mul(int64_t a, int64_t b);
int64_t __simd_f8_div(int64_t a, int64_t b);
int64_t __simd_f8_min(int64_t a, int64_t b);
int64_t __simd_f8_max(int64_t a, int64_t b);
double __simd_f8_sum(int64_t a);
double __simd_f8_dot(int64_t a, int64_t b);
double __simd_reduce_sum(SeenArray* arr, int64_t len);
double __simd_dot_product(SeenArray* a, SeenArray* b, int64_t len);
double __simd_reduce_min(SeenArray* arr, int64_t len);
double __simd_reduce_max(SeenArray* arr, int64_t len);
void __simd_prefix_sum(SeenArray* arr, int64_t len);

// ============================================================================
// 32-bit Index Arena Allocator
// ============================================================================

// Create a new arena with given capacity in bytes
void* seen_arena_new(int64_t capacity);

// Allocate size bytes from arena, returns 32-bit index (0xFFFFFFFF on failure)
int64_t seen_arena_alloc(void* arena, int64_t size);

// Convert 32-bit index to pointer
void* seen_arena_get(void* arena, int64_t index);

// Reset arena (bulk free, offset back to 0)
void seen_arena_reset(void* arena);

// Free arena and backing memory
void seen_arena_free(void* arena);

// Get bytes used in arena
int64_t seen_arena_used(void* arena);

// Get remaining capacity in arena
int64_t seen_arena_remaining(void* arena);

// ============================================================================
// Cache-Oblivious Layout Probes
// ============================================================================

// Create a new layout probe with a tag name
void* seen_probe_new(SeenString tag);

// Record an access at the given address
void seen_probe_access(void* probe, void* addr);

// Print probe report to stderr
void seen_probe_report(void* probe);

// Free probe resources
void seen_probe_free(void* probe);

// ============================================================================
// Runtime container destroy functions
// Each frees the container's storage and header and returns the bytes to the
// Seen memory budget. For a container that lives in a routed region
// (seen_link.h) each is a no-op: the region releases it when it ends.
// ============================================================================

void* Vec_drain(void* vec);
void* Vec_drain_str(void* vec);
void* Vec_drain_float(void* vec);
void* Vec_drain_layout(void* vec, int64_t width, int32_t floating);
void* Vec_toArray_layout(void* vec, int64_t width, int32_t floating);
int64_t Vec_tryToArray_layout(void* vec, int64_t width, int32_t floating);
void Vec_free(void* vec);
void Vec_free_str(void* vec);
void Vec_free_float(void* vec);
void HashMap_setDropCallbacks(void* map, void (*drop_key)(int64_t), void (*drop_value)(int64_t));
void HashMap_free(void* map);
void HashMap_free_str(void* map);
void HashMap_free_str_str(void* map);
void HashMap_free_int_str(void* map);
void BTreeMap_setDropCallbacks(void* map, void (*drop_key)(int64_t), void (*drop_value)(int64_t));
void BTreeMap_free(void* map);
void BTreeMap_free_str(void* map);
void BTreeMap_free_str_str(void* map);
void BTreeMap_free_int_str(void* map);
/* Removal transfers a native pair into caller-provided transport storage. */
int64_t seen_btree_native_insertionIndex(void* map, int64_t found_index);
#define SEEN_DECLARE_BTREE_SOURCE_HELPERS(SUFFIX, KEY, VALUE) \
int64_t seen_btree_native_findIndex##SUFFIX(void* map, KEY key); \
int64_t seen_btree_native_compareKeys##SUFFIX(void* map, KEY left, KEY right); \
void seen_btree_native_insertEntryAt##SUFFIX(void* map, int64_t index, KEY key, VALUE value); \
void seen_btree_native_removeEntryAt##SUFFIX(void* map, int64_t index, void* output);
SEEN_DECLARE_BTREE_SOURCE_HELPERS(, int64_t, int64_t)
SEEN_DECLARE_BTREE_SOURCE_HELPERS(_str, SeenString, int64_t)
SEEN_DECLARE_BTREE_SOURCE_HELPERS(_str_str, SeenString, SeenString)
SEEN_DECLARE_BTREE_SOURCE_HELPERS(_int_str, int64_t, SeenString)
#undef SEEN_DECLARE_BTREE_SOURCE_HELPERS
void LinkedList_free(void* list);
void LinkedList_free_str(void* list);
void Map_free(void* map);
void seen_small_vec_free(int64_t handle);

// ============================================================================
// Region Runtime (for @preallocate decorator)
// Full declarations in seen_region.h
// ============================================================================

#include "seen_region.h"

// ============================================================================
// Stack Region Allocator
// ============================================================================
int64_t seen_stack_region_new(int64_t capacity);
int64_t seen_stack_region_alloc(int64_t handle, int64_t size);
void    seen_stack_region_pop(int64_t handle, int64_t size);
void    seen_stack_region_reset(int64_t handle);
void    seen_stack_region_destroy(int64_t handle);
int64_t seen_stack_region_remaining(int64_t handle);

// ============================================================================
// Pool Region Allocator
// ============================================================================
int64_t seen_pool_region_new(int64_t block_size, int64_t count);
int64_t seen_pool_region_alloc(int64_t handle);
void    seen_pool_region_free(int64_t handle, int64_t ptr);
void    seen_pool_region_destroy(int64_t handle);
void    seen_pool_region_reset(int64_t handle);
int64_t seen_pool_region_available(int64_t handle);

// ============================================================================
// Memory-Mapped Region
// ============================================================================
int64_t seen_mapped_new(int64_t path_len, char *path_data, int64_t size, int64_t flags);
int64_t seen_mapped_data(int64_t handle);
void    seen_mapped_sync(int64_t handle);
void    seen_mapped_free(int64_t handle);
int64_t seen_mapped_length(int64_t handle);

// Read-only, large-file-safe mapping ownership. The file handle owns the
// descriptor; each window owns one mapping and must be closed before the file.
// Every operation returns a stable status instead of raising or aborting.
enum {
    SEEN_MMAP_OK = 0,
    SEEN_MMAP_INVALID = 1,
    SEEN_MMAP_OPEN_FAILED = 2,
    SEEN_MMAP_STAT_FAILED = 3,
    SEEN_MMAP_RANGE = 4,
    SEEN_MMAP_MAP_FAILED = 5,
    SEEN_MMAP_TRUNCATED = 6,
    SEEN_MMAP_BUSY = 7,
    SEEN_MMAP_UNSUPPORTED = 8,
    SEEN_MMAP_LOCK_FAILED = 9,
    SEEN_MMAP_NUMA_FAILED = 10
};
int32_t seen_mapped_file_open_readonly(int64_t path_len, const char *path_data,
                                       uint64_t *out_handle,
                                       uint64_t *out_length);
int32_t seen_mapped_file_open_readonly_string(SeenString path,
                                              uint64_t *out_handle,
                                              uint64_t *out_length);
int32_t seen_mapped_file_length(uint64_t handle, uint64_t *out_length);
int32_t seen_mapped_file_window(uint64_t file_handle, uint64_t offset,
                                uint64_t length, uint64_t *out_window,
                                const uint8_t **out_data);
int32_t seen_mapped_window_validate(uint64_t window_handle);
int32_t seen_mapped_window_advise(uint64_t window_handle, int32_t advice);
int32_t seen_mapped_window_lock(uint64_t window_handle);
int32_t seen_mapped_window_unlock(uint64_t window_handle);
int32_t seen_mapped_window_bind_numa(uint64_t window_handle, int32_t node);
int32_t seen_mapped_window_close(uint64_t *window_handle);
int32_t seen_mapped_file_close(uint64_t *file_handle);
#ifdef SEEN_RUNTIME_TESTING
void seen_mapped_test_set_close_failures(int32_t unlock_failures,
                                         int32_t unmap_failures,
                                         int32_t file_close_failures);
#endif

// ============================================================================
// Time — narrow OS normalization ABI; scheduling policy remains in Seen
// ============================================================================
int64_t seen_time_monotonic_nanos(void);
int64_t seen_time_system_nanos(void);
int32_t seen_time_sleep_nanos(int64_t nanoseconds);
// 0 means deterministic launch capture is disabled; 1 means enabled and
// valid. Invalid enabled input terminates from seen_runtime_init before user
// code. POSIX path containment returns 1 for equal/beneath, 0 for outside,
// and -1 when either existing path cannot be canonicalized. Windows returns
// -2 until native Seen defines deterministic drive and UNC root policy.
int32_t seen_deterministic_runtime_status(void);
// Allocation-free views into the immutable launch snapshot. The returned
// strings remain valid for the process lifetime and must not be modified/freed.
// out_status is required: 0 = present, 1 = missing, -1 = invalid request or
// unavailable/disabled snapshot. Argument indexes include argv[0].
SeenString seen_deterministic_argument_view(int64_t index, int32_t *out_status);
SeenString seen_deterministic_environment_view(SeenString name,
                                               int32_t *out_status);
// Re-exec the current compiler process after deterministic launch variables
// have been validated and published. Success never returns. A negative result
// is a stable unsupported/failure status and callers must fail closed.
int32_t seen_reexec_current_process(void);
int32_t seen_deterministic_path_beneath(SeenString root, SeenString path);

// ============================================================================
// Parallel For
// ============================================================================
typedef int64_t (*SeenPForBodyV2)(int64_t index, void *environment);
typedef void (*SeenPForDropErrorV2)(int64_t owned_error);

int64_t seen_parallel_for_v2(int64_t start, int64_t end,
    SeenPForBodyV2 body, void *environment,
    SeenPForDropErrorV2 drop_error, int64_t nthreads);
void seen_parallel_for_fail_closed(int64_t status);

// 0.10 callback ABI retained while old objects are rebuilt.
void seen_parallel_for(int64_t start, int64_t end, int64_t function_pointer,
    int64_t nthreads);

// ============================================================================
// VSD Pinning Runtime (for @preallocate pinning extensions)
// Full declarations in seen_pinning.h
// ============================================================================

#include "seen_pinning.h"

// ============================================================================
// Trusted Execution Environment Runtime (for @enclave decorator)
// Full declarations in seen_tee.h
// ============================================================================

#include "seen_tee.h"

// ============================================================================
// Hot Reload Runtime (for @hot_reload decorator)
// Full declarations in seen_hotreload.h
// ============================================================================

#include "seen_hotreload.h"

// ============================================================================
// : Tuple structs for variadic generics (arities 1-8)
// ============================================================================

typedef struct { int64_t _0; } SeenTuple1;
typedef struct { int64_t _0; int64_t _1; } SeenTuple2;
typedef struct { int64_t _0; int64_t _1; int64_t _2; } SeenTuple3;
typedef struct { int64_t _0; int64_t _1; int64_t _2; int64_t _3; } SeenTuple4;
typedef struct { int64_t _0; int64_t _1; int64_t _2; int64_t _3; int64_t _4; } SeenTuple5;
typedef struct { int64_t _0; int64_t _1; int64_t _2; int64_t _3; int64_t _4; int64_t _5; } SeenTuple6;
typedef struct { int64_t _0; int64_t _1; int64_t _2; int64_t _3; int64_t _4; int64_t _5; int64_t _6; } SeenTuple7;
typedef struct { int64_t _0; int64_t _1; int64_t _2; int64_t _3; int64_t _4; int64_t _5; int64_t _6; int64_t _7; } SeenTuple8;

// ============================================================================
// SmallVec — inline storage with heap fallback
// ============================================================================
typedef struct {
    int64_t *data;      // heap data (NULL when using inline storage)
    int64_t  inline_buf[8]; // inline storage (up to 8 elements)
    int64_t  length;
    int64_t  capacity;
    int64_t  inline_cap; // threshold for heap fallback
} SeenSmallVec;

int64_t  seen_small_vec_new(int64_t inline_capacity);
void     seen_small_vec_push_i64(int64_t handle, int64_t value);
void     seen_small_vec_push_f64(int64_t handle, int64_t value);
void     seen_small_vec_push_str(int64_t handle, int64_t value);
int64_t  seen_small_vec_get_i64(int64_t handle, int64_t index);
int64_t  seen_small_vec_get_f64(int64_t handle, int64_t index);
int64_t  seen_small_vec_get_str(int64_t handle, int64_t index);
int64_t  seen_small_vec_length(int64_t handle);
void     seen_small_vec_clear(int64_t handle);

/* Explicit official SPIRV-Tools validation: 0 valid, vendor error otherwise;
   -1000 means unavailable SDK/platform, -2 means validator allocation failure.
   Borrows the aligned binary String span synchronously without a byte copy;
   never opens a GPU device. Embedded zero bytes are preserved by its length. */
int32_t seen_spirv_validate_binary(SeenString binary, int32_t vulkan_version);

#endif // SEEN_RUNTIME_H
