#include "platform/esp32/tas5805m_regs.h"

#include <stdio.h>
#include <string.h>

#define TEST_CHECK(cond)                                                            \
    do {                                                                            \
        if (!(cond)) {                                                              \
            (void)fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);   \
            return 1;                                                               \
        }                                                                           \
    } while (0)

static I2cScanResult make_scan(const uint8_t *addrs, uint8_t count) {
    I2cScanResult r = {0};
    for (uint8_t i = 0U; i < count; ++i) {
        r.found[i] = (I2cAddr7){ .addr7 = addrs[i] };
    }
    r.count = count;
    return r;
}

int main(void) {
    const I2cAddr7 expected = { .addr7 = 0x2DU };
    I2cAddr7 picked = { .addr7 = 0xFFU };

    /* 1. Empty bus (PDN# still LOW): no amp, output cleared */
    {
        const I2cScanResult scan = make_scan(NULL, 0U);
        TEST_CHECK(!Tas5805m_pick_addr(&scan, expected, &picked));
        TEST_CHECK(picked.addr7 == 0U);
    }

    /* 2. Expected address wins even if another candidate answers first */
    {
        const uint8_t a[] = { 0x20U, 0x2CU, 0x2DU, 0x3CU };
        const I2cScanResult scan = make_scan(a, 4U);
        TEST_CHECK(Tas5805m_pick_addr(&scan, expected, &picked));
        TEST_CHECK(picked.addr7 == 0x2DU);
    }

    /* 3. Strap differs from board profile: first candidate in 0x2C..0x2F is used */
    {
        const uint8_t a[] = { 0x20U, 0x2FU, 0x2EU };
        const I2cScanResult scan = make_scan(a, 3U);
        TEST_CHECK(Tas5805m_pick_addr(&scan, expected, &picked));
        TEST_CHECK(picked.addr7 == 0x2FU);
    }

    /* 4. Only non-amp devices (MCP23017 0x20, OLED 0x3C): no amp */
    {
        const uint8_t a[] = { 0x20U, 0x3CU };
        const I2cScanResult scan = make_scan(a, 2U);
        TEST_CHECK(!Tas5805m_pick_addr(&scan, expected, &picked));
    }

    /* 5. Candidate range boundaries */
    TEST_CHECK(!Tas5805m_is_candidate_addr((I2cAddr7){ .addr7 = 0x2BU }));
    TEST_CHECK(Tas5805m_is_candidate_addr((I2cAddr7){ .addr7 = 0x2CU }));
    TEST_CHECK(Tas5805m_is_candidate_addr((I2cAddr7){ .addr7 = 0x2FU }));
    TEST_CHECK(!Tas5805m_is_candidate_addr((I2cAddr7){ .addr7 = 0x30U }));

    /* 6. DIE_ID check */
    TEST_CHECK(Tas5805m_is_expected_die_id((I2cRegVal){ .val = 0x00U }));
    TEST_CHECK(!Tas5805m_is_expected_die_id((I2cRegVal){ .val = 0x95U })); /* TAS5825M */
    TEST_CHECK(!Tas5805m_is_expected_die_id((I2cRegVal){ .val = 0xFFU }));

    /* 6b. Reset-default fingerprint as measured on Louder-ESP32 H9 */
    {
        Tas5805mRegSnapshot snap = {0};
        snap.device_ctrl_2 = (I2cRegVal){ .val = 0x10U };
        snap.sap_ctrl1     = (I2cRegVal){ .val = 0x02U };
        snap.dig_vol       = (I2cRegVal){ .val = 0x30U };
        TEST_CHECK(Tas5805m_snapshot_is_reset_default(&snap));
        snap.dig_vol = (I2cRegVal){ .val = TAS5805M_PDN_PROBE_DIG_VOL };
        TEST_CHECK(!Tas5805m_snapshot_is_reset_default(&snap));
    }

    /* 7. POWER_STATE decode ignores reserved upper bits */
    TEST_CHECK(Tas5805m_decode_power_state((I2cRegVal){ .val = 0x00U }) == TAS5805M_POWER_DEEP_SLEEP);
    TEST_CHECK(Tas5805m_decode_power_state((I2cRegVal){ .val = 0x01U }) == TAS5805M_POWER_SLEEP);
    TEST_CHECK(Tas5805m_decode_power_state((I2cRegVal){ .val = 0x02U }) == TAS5805M_POWER_HI_Z);
    TEST_CHECK(Tas5805m_decode_power_state((I2cRegVal){ .val = 0xF3U }) == TAS5805M_POWER_PLAY);
    TEST_CHECK(strcmp(Tas5805m_power_state_name(TAS5805M_POWER_DEEP_SLEEP), "DEEP SLEEP") == 0);

    /* 8. Fault detection */
    {
        Tas5805mRegSnapshot snap = {0};
        TEST_CHECK(!Tas5805m_snapshot_has_fault(&snap));
        snap.global_fault1 = (I2cRegVal){ .val = 0x04U };
        TEST_CHECK(Tas5805m_snapshot_has_fault(&snap));
        snap = (Tas5805mRegSnapshot){0};
        snap.chan_fault = (I2cRegVal){ .val = 0x01U };
        TEST_CHECK(Tas5805m_snapshot_has_fault(&snap));
    }

    /* 9. Volume mapping (USB-C ceiling 25 % -> -24 dB) */
    {
        const VolumePercent full = { .pct = 100U };
        TEST_CHECK(Tas5805m_volume_to_dig_vol((Tas5805mVolumeRequest){
            .requested = { .pct = 100U }, .ceiling = full }).val == 0x30U);
        TEST_CHECK(Tas5805m_volume_to_dig_vol((Tas5805mVolumeRequest){
            .requested = { .pct = 25U }, .ceiling = full }).val == 0x60U);
        TEST_CHECK(Tas5805m_volume_to_dig_vol((Tas5805mVolumeRequest){
            .requested = { .pct = 0U }, .ceiling = full }).val == 0xFFU);
        TEST_CHECK(Tas5805m_volume_to_dig_vol((Tas5805mVolumeRequest){
            .requested = { .pct = 1U }, .ceiling = full }).val == 0x6FU);
        /* Ceiling wins over the request (USB-C protection) */
        TEST_CHECK(Tas5805m_volume_to_dig_vol((Tas5805mVolumeRequest){
            .requested = { .pct = 80U }, .ceiling = { .pct = 25U } }).val == 0x60U);
        /* Out-of-range values are clamped, never positive gain (< 0x30) */
        TEST_CHECK(Tas5805m_volume_to_dig_vol((Tas5805mVolumeRequest){
            .requested = { .pct = 250U }, .ceiling = { .pct = 200U } }).val == 0x30U);
        /* Strictly monotonic: louder percent -> lower register code */
        uint8_t prev = 0xFFU;
        for (uint8_t pct = 1U; pct <= 100U; ++pct) {
            const I2cRegVal r = Tas5805m_volume_to_dig_vol((Tas5805mVolumeRequest){
                .requested = { .pct = pct }, .ceiling = full });
            TEST_CHECK(r.val <= prev);
            TEST_CHECK(r.val >= 0x30U);
            prev = r.val;
        }
    }

    /* 10. Clock monitors as measured on H9: FS_MON 0x09 (48 kHz), BCK_MON 0x40 (64 fs) */
    {
        Tas5805mRegSnapshot snap = {0};
        snap.fs_mon  = (I2cRegVal){ .val = 0x09U };
        snap.bck_mon = (I2cRegVal){ .val = 0x40U };
        TEST_CHECK(Tas5805m_fs_is_48k(&snap));
        TEST_CHECK(Tas5805m_bclk_ratio(&snap) == 64U);
        snap.fs_mon = (I2cRegVal){ .val = 0x19U }; /* ratio MSBs = 01 -> 256 + 64 */
        TEST_CHECK(Tas5805m_bclk_ratio(&snap) == 320U);
        TEST_CHECK(Tas5805m_fs_is_48k(&snap));
        snap.fs_mon = (I2cRegVal){ .val = 0x00U };
        TEST_CHECK(!Tas5805m_fs_is_48k(&snap));
    }

    (void)printf("test_tas5805m_regs: all checks passed\n");
    return 0;
}
