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

    (void)printf("test_tas5805m_regs: all checks passed\n");
    return 0;
}
