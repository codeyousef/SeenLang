#include "seen_runtime.h"
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* Real separate-TU runtime linkage: these strong symbols model nominal Source
 * methods. They must coexist with the legacy weak/fallback ABI, and must not
 * intercept any new generated nullable operation. */
void* Option_unwrap(void* value) { (void)value; return (void*)(uintptr_t)123; }
bool Option_unwrap_bool(void* value) { (void)value; return false; }
int64_t Option_unwrap_int(void* value) { (void)value; return -101; }
SeenString Option_unwrap_string(void* value) { (void)value; return (SeenString){7, "nominal"}; }
double Option_unwrap_float(void* value) { (void)value; return -102.5; }
int64_t Option_unwrap_boxed(void* value) { (void)value; return -103; }

void* __seen_nullable_unwrap(void*);
bool __seen_nullable_unwrap_bool(void*);
int64_t __seen_nullable_unwrap_int(void*);
SeenString __seen_nullable_unwrap_string(void*);
double __seen_nullable_unwrap_float(void*);
int64_t __seen_nullable_unwrap_boxed(void*);

typedef struct { uint8_t present; int64_t value; } WordOption;
typedef struct { uint8_t present; void* value; } PointerOption;
typedef struct { uint8_t present; bool value; } BoolOption;
typedef struct { uint8_t present; SeenString value; } StringOption;
typedef struct { uint8_t present; double value; } FloatOption;

int main(void) {
    WordOption integer = {1, 872341};
    WordOption boxed = {1, 991827};
    int payload = 27;
    PointerOption pointer = {1, &payload};
    BoolOption boolean = {1, true};
    StringOption string = {1, {8, "nullable"}};
    FloatOption floating = {1, 12.75};
    assert(__seen_nullable_unwrap(&pointer) == &payload);
    assert(__seen_nullable_unwrap_bool(&boolean));
    assert(__seen_nullable_unwrap_int(&integer) == 872341);
    assert(__seen_nullable_unwrap_boxed(&boxed) == 991827);
    assert(__seen_nullable_unwrap_float(&floating) == 12.75);
    SeenString text = __seen_nullable_unwrap_string(&string);
    assert(text.len == 8 && memcmp(text.data, "nullable", 8) == 0);
    assert(Option_unwrap(NULL) == (void*)(uintptr_t)123);
    assert(!Option_unwrap_bool(NULL));
    assert(Option_unwrap_int(NULL) == -101);
    assert(Option_unwrap_boxed(NULL) == -103);
    assert(Option_unwrap_float(NULL) == -102.5);
    text = Option_unwrap_string(NULL);
    assert(text.len == 7 && memcmp(text.data, "nominal", 7) == 0);
    puts("PASS: native nullable helpers coexist with nominal Option symbols");
    return 0;
}
