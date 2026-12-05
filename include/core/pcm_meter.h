#ifndef UHURA_CORE_PCM_METER_H
#define UHURA_CORE_PCM_METER_H

#include "core/types.h"

/* =========================================================================
 * Integer PCM Level Meter (peak / RMS in dBFS) & ASCII VU Bar (Rule 1, 3, 4)
 *
 * Pure, zero floating point and zero libm: levels are found with a 97-entry
 * threshold table (0 .. -96 dBFS in 1 dB steps, 0 dBFS = 32767). Used by the
 * ESP32 bring-up VU meter (Step B3) and unit-tested on the Linux host.
 * ========================================================================= */

enum {
    PCM_METER_FLOOR_DB   = 96U, /* Digital silence is reported as -96 dBFS */
    PCM_METER_BAR_CHARS  = 32U  /* Bar spans -64 .. 0 dBFS, 2 dB per character */
};

typedef struct { int16_t db; } DbfsLevel; /* 0 = full scale, -96 = floor/silence */

typedef struct {
    DbfsLevel peak;
    DbfsLevel rms;
} PcmLevels;

/* Fixed-size, NUL-terminated ASCII bar: '#' for level, '.' for headroom */
typedef struct {
    char text[PCM_METER_BAR_CHARS + 1U];
} VuBar_Owned;

NODISCARD PcmLevels PcmMeter_measure(PcmMonoSlice_Loaned pcm);

NODISCARD VuBar_Owned PcmMeter_format_bar(DbfsLevel level);

#endif /* UHURA_CORE_PCM_METER_H */
