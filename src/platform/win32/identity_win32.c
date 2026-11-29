#include "platform/win32_hal.h"

#include <bcrypt.h>
#include <string.h>

NODISCARD static WinHalError win_fill_random_bytes(uint8_t *dst, size_t len) {
    assert(dst != NULL);
    const NTSTATUS st = BCryptGenRandom(
        NULL,
        (PUCHAR)dst,
        (ULONG)len,
        BCRYPT_USE_SYSTEM_PREFERRED_RNG
    );
    return (st >= 0) ? WIN_HAL_OK : WIN_HAL_ERR_RNG_FAILED;
}

static void resolve_default_keyfile_next_to_exe(char out_path[MAX_PATH]) {
    memset(out_path, 0, (size_t)MAX_PATH);
    const DWORD n = GetModuleFileNameA(NULL, out_path, (DWORD)(MAX_PATH - 24U));
    if (n == 0U) {
        memcpy(out_path, "uhura_node.key", 15U);
        return;
    }

    char *sep = strrchr(out_path, '\\');
    if (sep == NULL) {
        sep = strrchr(out_path, '/');
    }
    if (sep != NULL) {
        memcpy(sep + 1, "uhura_node.key", 15U);
    } else {
        memcpy(out_path, "uhura_node.key", 15U);
    }
}

NODISCARD WinHalError WinCryptoHal_fill_entropy32(EntropySeed32 *out_seed) {
    assert(out_seed != NULL);
    return win_fill_random_bytes(out_seed->bytes, sizeof(out_seed->bytes));
}

NODISCARD WinHalError WinCryptoHal_random_nonce24(RandomNonce24 *out_nonce) {
    assert(out_nonce != NULL);
    return win_fill_random_bytes(out_nonce->bytes, sizeof(out_nonce->bytes));
}

NODISCARD WinHalError WinCryptoHal_random_boot_salt(BootSessionSalt *out_salt) {
    assert(out_salt != NULL);
    uint8_t raw[4] = {0};
    const WinHalError err = win_fill_random_bytes(raw, sizeof(raw));
    if (err != WIN_HAL_OK) {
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
    return WIN_HAL_OK;
}

NODISCARD WinHalError WinCryptoHal_load_or_create_identity(
    const char *custom_keyfile_path,
    NodeKeypair_Owned *out_keypair
) {
    assert(out_keypair != NULL);
    *out_keypair = (NodeKeypair_Owned){0};

    char resolved_path[MAX_PATH];
    const char *target_path = custom_keyfile_path;
    if ((target_path == NULL) || (target_path[0] == '\0')) {
        resolve_default_keyfile_next_to_exe(resolved_path);
        target_path = resolved_path;
    }

    EntropySeed32 seed = {0};
    bool loaded_existing = false;

    HANDLE hRead = CreateFileA(
        target_path,
        GENERIC_READ,
        FILE_SHARE_READ,
        NULL,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        NULL
    );
    if (hRead != INVALID_HANDLE_VALUE) {
        DWORD bytes_read = 0U;
        const BOOL ok = ReadFile(hRead, seed.bytes, (DWORD)sizeof(seed.bytes), &bytes_read, NULL);
        (void)CloseHandle(hRead);
        if (ok && (bytes_read == (DWORD)sizeof(seed.bytes))) {
            loaded_existing = true;
        }
    }

    if (!loaded_existing) {
        if (WinCryptoHal_fill_entropy32(&seed) != WIN_HAL_OK) {
            EntropySeed32_wipe(&seed);
            return WIN_HAL_ERR_RNG_FAILED;
        }

        HANDLE hWrite = CreateFileA(
            target_path,
            GENERIC_WRITE,
            0U,
            NULL,
            CREATE_ALWAYS,
            FILE_ATTRIBUTE_NORMAL,
            NULL
        );
        if (hWrite == INVALID_HANDLE_VALUE) {
            EntropySeed32_wipe(&seed);
            return WIN_HAL_ERR_KEYFILE_IO;
        }
        DWORD bytes_written = 0U;
        const BOOL ok = WriteFile(
            hWrite,
            seed.bytes,
            (DWORD)sizeof(seed.bytes),
            &bytes_written,
            NULL
        );
        (void)CloseHandle(hWrite);
        if (!ok || (bytes_written != (DWORD)sizeof(seed.bytes))) {
            EntropySeed32_wipe(&seed);
            return WIN_HAL_ERR_KEYFILE_IO;
        }
    }

    *out_keypair = CryptoIdentity_keypair_from_seed(seed);
    EntropySeed32_wipe(&seed);
    return WIN_HAL_OK;
}
