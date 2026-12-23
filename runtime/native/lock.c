/* The machine lock (lock.h). machine_lock.h holds a salt and SHA-256(salt + MachineGuid), written for one PC by
 * tools/pcbuild/places.py: native/build.ps1 runs it on every r3 build, and the player's installer runs it and compiles
 * this file on their PC. Only this file may include it; every other object is compiled elsewhere. There is no way to
 * build without it. The hash is CryptoAPI's (advapi32): the player's link has no import library for bcrypt. */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <wincrypt.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lock.h"
#include "machine_lock.h"

#ifdef _MSC_VER
#pragma comment(lib, "advapi32.lib") /* here, not in build.ps1: several gates link r3's objects themselves */
#endif

static int blank(wchar_t c) { return c == L' ' || (c >= L'\t' && c <= L'\r'); }

/* Windows' MachineGuid as places.py hashes it: trimmed, lower case, ASCII. Its length, or 0. */
static DWORD machine_id(BYTE *id, size_t cap) {
    wchar_t raw[128], *p = raw;
    DWORD size = sizeof raw, n = 0;
    if (RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Cryptography", L"MachineGuid",
                     RRF_RT_REG_SZ | RRF_SUBKEY_WOW6464KEY, NULL, raw, &size) != ERROR_SUCCESS)
        return 0;
    while (blank(*p)) p++;
    for (; *p; p++) {
        if (*p > 0x7E || n == cap) return 0;
        id[n++] = (BYTE)(*p >= L'A' && *p <= L'Z' ? *p + 32 : *p);
    }
    while (n && blank(id[n - 1])) n--;
    return n;
}

static int same_machine(void) {
    HCRYPTPROV prov = 0;
    HCRYPTHASH hash = 0;
    BYTE id[128], got[sizeof lock_hash];
    DWORD n = machine_id(id, sizeof id), len = sizeof got;
    int same = n && CryptAcquireContextW(&prov, NULL, NULL, PROV_RSA_AES, CRYPT_VERIFYCONTEXT) &&
               CryptCreateHash(prov, CALG_SHA_256, 0, 0, &hash) && CryptHashData(hash, lock_salt, sizeof lock_salt, 0) &&
               CryptHashData(hash, id, n, 0) && CryptGetHashParam(hash, HP_HASHVAL, got, &len, 0) &&
               len == sizeof got && !memcmp(got, lock_hash, sizeof got);
    if (hash) CryptDestroyHash(hash);
    if (prov) CryptReleaseContext(prov, 0);
    return same;
}

void lock_check(void) {
    if (same_machine()) return;
    fputs("This copy of the game was built on another PC. Run Setup on this PC with your own disc image.\n", stderr);
    exit(LOCK_EXIT);
}
