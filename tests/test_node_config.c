#include "core/node_config.h"

#include <stdio.h>
#include <string.h>

#define TEST_CHECK(cond)                                                            \
    do {                                                                            \
        if (!(cond)) {                                                              \
            (void)fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);   \
            return 1;                                                               \
        }                                                                           \
    } while (0)

static ByteSlice_Loaned txt(const char *s) {
    return (ByteSlice_Loaned){ .data = (const uint8_t *)s, .len = strlen(s) };
}

int main(void) {
    NodeConfig_Owned cfg;
    NodeConfig_init_defaults(&cfg, txt("Louder-1A2B"));

    /* 1. Defaults: name, one kring "thuis" (same as Linux/Windows), no Wi-Fi, no listeners */
    TEST_CHECK(strcmp(cfg.name.text, "Louder-1A2B") == 0);
    TEST_CHECK(cfg.kring_count == 1U && strcmp(cfg.kringen[0].text, "thuis") == 0);
    TEST_CHECK(!cfg.has_wifi && cfg.allow_count == 0U);

    /* 2. Name: 1..16 printable ASCII (beacon field) */
    TEST_CHECK(NodeConfig_set_name(&cfg, txt("")) == NODE_CFG_ERR_EMPTY);
    TEST_CHECK(NodeConfig_set_name(&cfg, txt("1234567890123456")) == NODE_CFG_OK);
    TEST_CHECK(NodeConfig_set_name(&cfg, txt("12345678901234567")) == NODE_CFG_ERR_TOO_LONG);
    TEST_CHECK(NodeConfig_set_name(&cfg, txt("Oma\tKamer")) == NODE_CFG_ERR_BAD_CHAR);
    TEST_CHECK(NodeConfig_set_name(&cfg, txt("Oma Nachtkastje")) == NODE_CFG_OK);
    TEST_CHECK(strcmp(cfg.name.text, "Oma Nachtkastje") == 0);

    /* 3. Kringen: replace, add, duplicates, max 4 */
    TEST_CHECK(NodeConfig_set_single_kring(&cfg, txt("familie-jansen")) == NODE_CFG_OK);
    TEST_CHECK(cfg.kring_count == 1U && strcmp(cfg.kringen[0].text, "familie-jansen") == 0);
    TEST_CHECK(NodeConfig_add_kring(&cfg, txt("familie-jansen")) == NODE_CFG_ERR_DUPLICATE);
    TEST_CHECK(NodeConfig_add_kring(&cfg, txt("buren")) == NODE_CFG_OK);
    TEST_CHECK(NodeConfig_add_kring(&cfg, txt("zorg")) == NODE_CFG_OK);
    TEST_CHECK(NodeConfig_add_kring(&cfg, txt("vrienden")) == NODE_CFG_OK);
    TEST_CHECK(NodeConfig_add_kring(&cfg, txt("extra")) == NODE_CFG_ERR_FULL);
    TEST_CHECK(cfg.kring_count == UHURA_MAX_KRINGEN);

    /* 4. Wi-Fi: SSID 1..32, passphrase empty (open) or 8..63 */
    TEST_CHECK(NodeConfig_set_wifi(&cfg, (WifiCredentialsParams){
        .ssid = txt(""), .passphrase = txt("geheim123") }) == NODE_CFG_ERR_EMPTY);
    TEST_CHECK(NodeConfig_set_wifi(&cfg, (WifiCredentialsParams){
        .ssid = txt("Thuis"), .passphrase = txt("kort") }) == NODE_CFG_ERR_TOO_SHORT);
    TEST_CHECK(!cfg.has_wifi); /* Failed attempts change nothing */
    TEST_CHECK(NodeConfig_set_wifi(&cfg, (WifiCredentialsParams){
        .ssid = txt("Thuis"), .passphrase = txt("geheim123") }) == NODE_CFG_OK);
    TEST_CHECK(cfg.has_wifi && strcmp(cfg.wifi_ssid.text, "Thuis") == 0);
    TEST_CHECK(NodeConfig_set_wifi(&cfg, (WifiCredentialsParams){
        .ssid = txt("Gastnet"), .passphrase = txt("") }) == NODE_CFG_OK); /* open */
    TEST_CHECK(cfg.wifi_pass.text[0] == '\0');

    /* 5. Allow-listen list: add, duplicate, remove keeps order, full */
    TEST_CHECK(NodeConfig_allow_listen_add(&cfg, (NodeId){ .val = 11U }) == NODE_CFG_OK);
    TEST_CHECK(NodeConfig_allow_listen_add(&cfg, (NodeId){ .val = 22U }) == NODE_CFG_OK);
    TEST_CHECK(NodeConfig_allow_listen_add(&cfg, (NodeId){ .val = 33U }) == NODE_CFG_OK);
    TEST_CHECK(NodeConfig_allow_listen_add(&cfg, (NodeId){ .val = 22U }) == NODE_CFG_ERR_DUPLICATE);
    TEST_CHECK(NodeConfig_allows_listen(&cfg, (NodeId){ .val = 22U }));
    TEST_CHECK(NodeConfig_allow_listen_remove(&cfg, (NodeId){ .val = 22U }) == NODE_CFG_OK);
    TEST_CHECK(!NodeConfig_allows_listen(&cfg, (NodeId){ .val = 22U }));
    TEST_CHECK(cfg.allow_count == 2U && cfg.allow_listen[0].val == 11U && cfg.allow_listen[1].val == 33U);
    TEST_CHECK(NodeConfig_allow_listen_remove(&cfg, (NodeId){ .val = 99U }) == NODE_CFG_ERR_NOT_FOUND);
    for (uint64_t n = 100U; cfg.allow_count < NODE_ALLOW_LISTEN_MAX; ++n) {
        TEST_CHECK(NodeConfig_allow_listen_add(&cfg, (NodeId){ .val = n }) == NODE_CFG_OK);
    }
    TEST_CHECK(NodeConfig_allow_listen_add(&cfg, (NodeId){ .val = 7U }) == NODE_CFG_ERR_FULL);

    /* 6. Button bindings (Besluit 4): defaults unbound, one person per button */
    NodeId got = { .val = 99U };
    TEST_CHECK(cfg.channel_bound_mask == 0U);
    TEST_CHECK(!NodeConfig_channel_node(&cfg, (PersonChannel){ .index = 0U }, &got) && got.val == 0U);
    TEST_CHECK(NodeConfig_bind_channel(&cfg, (ChannelBindParams){
        .channel = { .index = 0U }, .node = { .val = 0xAAU } }) == NODE_CFG_OK);
    TEST_CHECK(NodeConfig_bind_channel(&cfg, (ChannelBindParams){
        .channel = { .index = 4U }, .node = { .val = 0xBBU } }) == NODE_CFG_OK);
    TEST_CHECK(NodeConfig_channel_node(&cfg, (PersonChannel){ .index = 4U }, &got) && got.val == 0xBBU);
    TEST_CHECK(cfg.channel_bound_mask == 0x11U);
    /* Same person on a second button: refused; re-binding the same button: allowed */
    TEST_CHECK(NodeConfig_bind_channel(&cfg, (ChannelBindParams){
        .channel = { .index = 1U }, .node = { .val = 0xAAU } }) == NODE_CFG_ERR_DUPLICATE);
    TEST_CHECK(NodeConfig_bind_channel(&cfg, (ChannelBindParams){
        .channel = { .index = 0U }, .node = { .val = 0xAAU } }) == NODE_CFG_OK);
    TEST_CHECK(NodeConfig_bind_channel(&cfg, (ChannelBindParams){
        .channel = { .index = 0U }, .node = { .val = 0xCCU } }) == NODE_CFG_OK);
    TEST_CHECK(NodeConfig_channel_node(&cfg, (PersonChannel){ .index = 0U }, &got) && got.val == 0xCCU);
    /* Range checks and unbind */
    TEST_CHECK(NodeConfig_bind_channel(&cfg, (ChannelBindParams){
        .channel = { .index = NODE_PERSON_CHANNELS_MAX }, .node = { .val = 1U } }) == NODE_CFG_ERR_BAD_CHANNEL);
    TEST_CHECK(NodeConfig_unbind_channel(&cfg, (PersonChannel){ .index = 4U }) == NODE_CFG_OK);
    TEST_CHECK(NodeConfig_unbind_channel(&cfg, (PersonChannel){ .index = 4U }) == NODE_CFG_ERR_NOT_FOUND);
    TEST_CHECK(!NodeConfig_channel_node(&cfg, (PersonChannel){ .index = 4U }, &got));
    TEST_CHECK(cfg.channel_bound_mask == 0x01U);

    /* 7. Wipe zeroes everything, including the passphrase and the bindings */
    TEST_CHECK(NodeConfig_set_wifi(&cfg, (WifiCredentialsParams){
        .ssid = txt("Thuis"), .passphrase = txt("geheim123") }) == NODE_CFG_OK);
    NodeConfig_wipe(&cfg);
    const uint8_t *raw = (const uint8_t *)&cfg;
    for (size_t i = 0U; i < sizeof(cfg); ++i) {
        TEST_CHECK(raw[i] == 0U);
    }

    (void)printf("test_node_config: all checks passed\n");
    return 0;
}
