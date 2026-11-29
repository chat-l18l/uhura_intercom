#include "platform/linux_hal.h"

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <unistd.h>

NODISCARD static HalError fill_os_random_bytes(uint8_t *dst, size_t len) {
    assert(dst != NULL);
    size_t done = 0U;
    for (size_t guard = 0U; (guard < 64U) && (done < len); ++guard) {
        const ssize_t r = getrandom(&dst[done], len - done, 0U);
        if (r < 0) {
            if (errno == EINTR) {
                continue;
            }
            return HAL_ERR_RNG_FAILED;
        }
        done += (size_t)r;
    }
    return (done == len) ? HAL_OK : HAL_ERR_RNG_FAILED;
}

NODISCARD HalError LinuxCryptoHal_fill_entropy32(EntropySeed32 *out_seed) {
    assert(out_seed != NULL);
    return fill_os_random_bytes(out_seed->bytes, sizeof(out_seed->bytes));
}

NODISCARD HalError LinuxCryptoHal_random_nonce24(RandomNonce24 *out_nonce) {
    assert(out_nonce != NULL);
    return fill_os_random_bytes(out_nonce->bytes, sizeof(out_nonce->bytes));
}

NODISCARD HalError LinuxCryptoHal_random_boot_salt(BootSessionSalt *out_salt) {
    assert(out_salt != NULL);
    uint8_t raw[4] = {0};
    const HalError err = fill_os_random_bytes(raw, sizeof(raw));
    if (err != HAL_OK) {
        return err;
    }
    uint32_t v = ((uint32_t)raw[0] << 24U) |
                 ((uint32_t)raw[1] << 16U) |
                 ((uint32_t)raw[2] << 8U)  |
                 (uint32_t)raw[3];
    if (v == 0U) {
        v = 1U;
    }
    out_salt->val = v;
    return HAL_OK;
}

NODISCARD HalError LinuxCryptoHal_load_or_create_identity(
    const char *keyfile_path,
    NodeKeypair_Owned *out_keypair
) {
    assert(out_keypair != NULL);
    *out_keypair = (NodeKeypair_Owned){0};

    const char *path = ((keyfile_path != NULL) && (keyfile_path[0] != '\0'))
                       ? keyfile_path
                       : "uhura_node.key";

    EntropySeed32 seed = {0};
    bool loaded_existing = false;

    const int rfd = open(path, O_RDONLY | O_CLOEXEC);
    if (rfd >= 0) {
        const ssize_t n = read(rfd, seed.bytes, sizeof(seed.bytes));
        (void)close(rfd);
        if (n == (ssize_t)sizeof(seed.bytes)) {
            loaded_existing = true;
        }
    }

    if (!loaded_existing) {
        if (LinuxCryptoHal_fill_entropy32(&seed) != HAL_OK) {
            EntropySeed32_wipe(&seed);
            return HAL_ERR_RNG_FAILED;
        }
        const int wfd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, S_IRUSR | S_IWUSR);
        if (wfd < 0) {
            EntropySeed32_wipe(&seed);
            return HAL_ERR_KEYFILE_IO;
        }
        const ssize_t written = write(wfd, seed.bytes, sizeof(seed.bytes));
        (void)close(wfd);
        if (written != (ssize_t)sizeof(seed.bytes)) {
            EntropySeed32_wipe(&seed);
            return HAL_ERR_KEYFILE_IO;
        }
    }

    *out_keypair = CryptoIdentity_keypair_from_seed(seed);
    EntropySeed32_wipe(&seed);
    return HAL_OK;
}
