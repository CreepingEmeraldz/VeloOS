// The console's `proof HEX64`: this watch shows the store that it runs this firmware, so the store tells its phone where a new
// one is (store/lib/proof.js). The firmware holds the private half of a key (firmware/proof.key, never in git; the store has
// the public half): only who has the firmware can answer. The store's question is an X25519 public key, new every ten
// minutes; the answer is BLAKE2b of the shared secret, the question and the build: "@OK proof BUILD HEX64".
#include <stdio.h>
#include <string.h>
#include "wp2.h"
#include "proof_key.h"
#include "third_party/monocypher/monocypher.h"

#ifndef FIG_FW_BUILD
#define FIG_FW_BUILD 0
#endif
#define SAYS "veloos firmware 1"            // 17 bytes, as the store hashes it

static bool unhex(const char *s, uint8_t *out, int n)
{
    if (!s || strlen(s) != (size_t)n * 2) return false;
    for (int i = 0; i < n * 2; i++) {
        const char c = s[i];
        const int v = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
        if (v < 0) return false;
        out[i / 2] = (uint8_t)(i & 1 ? out[i / 2] | v : v << 4);
    }
    return true;
}

void wp2_proof_cmd(const char *a, const char *rest)
{
    (void)rest;
    uint8_t key[32], ask[32], secret[32], out[64], zero = 0;
    if (!unhex(WP2_PROOF_KEY, key, 32)) {                       // (a build without the key: 0x10041 on, unless PROOF=1)
        printf("@ERR proof: %s\n", sizeof WP2_PROOF_KEY == 1 ? "this build is open to everyone" : "its key is none");
        return;
    }
    if (!unhex(a, ask, 32)) { printf("@ERR proof: a question of 64 hex digits\n"); return; }
    crypto_x25519(secret, key, ask);
    for (int i = 0; i < 32; i++) zero |= secret[i];
    if (!zero) { printf("@ERR proof: not a question\n"); return; }     // (a point whose answer is the same for every key)
    const uint32_t build = FIG_FW_BUILD;
    const uint8_t le[4] = { (uint8_t)build, (uint8_t)(build >> 8), (uint8_t)(build >> 16), (uint8_t)(build >> 24) };
    crypto_blake2b_ctx h;
    crypto_blake2b_init(&h, sizeof out);
    crypto_blake2b_update(&h, (const uint8_t *)SAYS, sizeof SAYS - 1);
    crypto_blake2b_update(&h, ask, sizeof ask);
    crypto_blake2b_update(&h, le, sizeof le);
    crypto_blake2b_update(&h, secret, sizeof secret);
    crypto_blake2b_final(&h, out);
    char hex[65];
    for (int i = 0; i < 32; i++) snprintf(hex + 2 * i, 3, "%02x", out[i]);
    printf("@OK proof %lu %s\n", (unsigned long)build, hex);
    crypto_wipe(key, sizeof key);
    crypto_wipe(secret, sizeof secret);
}
