#!/usr/bin/env bash
# Zet de UHURA bring-up stap (Kconfig choice UHURA_BRINGUP_STAGE) in een BESTAANDE
# build-sdkconfig. Nodig omdat sdkconfig.defaults een al gegenereerde sdkconfig
# niet overschrijft. De volgende 'idf.py build' regenereert sdkconfig.h.
#
# Gebruik: set_stage.sh <pad/naar/sdkconfig> <B1|B2|B3|B4>
set -euo pipefail

if [[ $# -ne 2 ]]; then
    echo "Gebruik: $0 <sdkconfig> <B1|B2|B3|B4>" >&2
    exit 2
fi

cfg="$1"
stage="${2^^}"

declare -A keys=(
    [B1]=CONFIG_UHURA_STAGE_B1_BOOT_BENCH
    [B2]=CONFIG_UHURA_STAGE_B2_SOUND_CHIP
    [B3]=CONFIG_UHURA_STAGE_B3_INPUT_CAPTURE
    [B4]=CONFIG_UHURA_STAGE_B4_FULL_INTERCOM
)

if [[ -z "${keys[$stage]:-}" ]]; then
    echo "Onbekende stap '$2' (kies B1, B2, B3 of B4)" >&2
    exit 2
fi
if [[ ! -f "$cfg" ]]; then
    echo "sdkconfig ontbreekt: $cfg (draai eerst één keer de build)" >&2
    exit 1
fi

for s in B1 B2 B3 B4; do
    key="${keys[$s]}"
    sed -i -E "/^(# )?${key}(=y| is not set)\$/d" "$cfg"
    if [[ "$s" == "$stage" ]]; then
        echo "${key}=y" >> "$cfg"
    else
        echo "# ${key} is not set" >> "$cfg"
    fi
done

echo "Bring-up stap ingesteld op ${stage} in ${cfg}"
grep -E "^CONFIG_UHURA_STAGE_.*=y$" "$cfg"
