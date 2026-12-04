#ifndef UHURA_OPUS_CUSTOM_SUPPORT_H
#define UHURA_OPUS_CUSTOM_SUPPORT_H

#include <stddef.h>

/* =========================================================================
 * Zero-Malloc, Zero-VLA Static Scratch Arena for libopus on ESP32 (Rule 1)
 *
 * Replaces C99 VLAs (~35-120 KB on FreeRTOS stacks!) and heap malloc() with
 * a single bounded 120 KB static PSRAM pseudostack owned exclusively by
 * uhura_core_task. Any unexpected heap call traps immediately.
 * ========================================================================= */

#define OVERRIDE_OPUS_ALLOC         1
#define OVERRIDE_OPUS_REALLOC       1
#define OVERRIDE_OPUS_FREE          1
#define OVERRIDE_OPUS_ALLOC_SCRATCH 1

void *uhura_opus_static_alloc_scratch(size_t size);
void *uhura_opus_forbidden_alloc(size_t size);
void *uhura_opus_forbidden_realloc(void *ptr, size_t size);
void  uhura_opus_forbidden_free(void *ptr);

static inline void *opus_alloc_scratch(size_t size) {
    return uhura_opus_static_alloc_scratch(size);
}

static inline void *opus_alloc(size_t size) {
    return uhura_opus_forbidden_alloc(size);
}

static inline void *opus_realloc(void *ptr, size_t size) {
    return uhura_opus_forbidden_realloc(ptr, size);
}

static inline void opus_free(void *ptr) {
    uhura_opus_forbidden_free(ptr);
}

#endif /* UHURA_OPUS_CUSTOM_SUPPORT_H */
