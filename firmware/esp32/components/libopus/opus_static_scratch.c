#include "custom_support.h"

#include "esp_attr.h"

#include <assert.h>
#include <stdalign.h>
#include <stdint.h>
#include <stdlib.h>

enum {
    UHURA_OPUS_PSEUDOSTACK_BYTES = 122880U /* >= GLOBAL_STACK_SIZE (120000) */
};

EXT_RAM_BSS_ATTR static alignas(16) uint8_t s_opus_pseudostack[UHURA_OPUS_PSEUDOSTACK_BYTES];

void *uhura_opus_static_alloc_scratch(size_t size) {
    assert(size <= sizeof(s_opus_pseudostack));
    if (size > sizeof(s_opus_pseudostack)) {
        abort();
    }
    return (void *)s_opus_pseudostack;
}

void *uhura_opus_forbidden_alloc(size_t size) {
    (void)size;
    abort(); /* Rule 1 proof: libopus never uses dynamic heap allocation! */
}

void *uhura_opus_forbidden_realloc(void *ptr, size_t size) {
    (void)ptr;
    (void)size;
    abort();
}

void uhura_opus_forbidden_free(void *ptr) {
    (void)ptr;
}
