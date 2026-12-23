#define _POSIX_C_SOURCE 200809L
#include "lyn_crypto.h"
#include "lyn_val.h"

#include <fcntl.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* =========================================================================
 * SHA-256 (FIPS 180-4)
 * ========================================================================= */

typedef struct {
    uint32_t state[8];
    uint64_t bitlen;
    uint8_t  buf[64];
    size_t   buflen;
} Sha256Ctx;

static const uint32_t K256[64] = {
    0x428a2f98u,0x71374491u,0xb5c0fbcfu,0xe9b5dba5u,0x3956c25bu,0x59f111f1u,0x923f82a4u,0xab1c5ed5u,
    0xd807aa98u,0x12835b01u,0x243185beu,0x550c7dc3u,0x72be5d74u,0x80deb1feu,0x9bdc06a7u,0xc19bf174u,
    0xe49b69c1u,0xefbe4786u,0x0fc19dc6u,0x240ca1ccu,0x2de92c6fu,0x4a7484aau,0x5cb0a9dcu,0x76f988dau,
    0x983e5152u,0xa831c66du,0xb00327c8u,0xbf597fc7u,0xc6e00bf3u,0xd5a79147u,0x06ca6351u,0x14292967u,
    0x27b70a85u,0x2e1b2138u,0x4d2c6dfcu,0x53380d13u,0x650a7354u,0x766a0abbu,0x81c2c92eu,0x92722c85u,
    0xa2bfe8a1u,0xa81a664bu,0xc24b8b70u,0xc76c51a3u,0xd192e819u,0xd6990624u,0xf40e3585u,0x106aa070u,
    0x19a4c116u,0x1e376c08u,0x2748774cu,0x34b0bcb5u,0x391c0cb3u,0x4ed8aa4au,0x5b9cca4fu,0x682e6ff3u,
    0x748f82eeu,0x78a5636fu,0x84c87814u,0x8cc70208u,0x90befffau,0xa4506cebu,0xbef9a3f7u,0xc67178f2u
};

static inline uint32_t rotr32(uint32_t x, unsigned n) { return (x >> n) | (x << (32 - n)); }

static void sha256_transform(Sha256Ctx *ctx, const uint8_t block[64]) {
    uint32_t w[64];
    for (int i = 0; i < 16; i++) {
        w[i] = ((uint32_t)block[i*4] << 24) | ((uint32_t)block[i*4+1] << 16) |
               ((uint32_t)block[i*4+2] << 8) | ((uint32_t)block[i*4+3]);
    }
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = rotr32(w[i-15], 7) ^ rotr32(w[i-15], 18) ^ (w[i-15] >> 3);
        uint32_t s1 = rotr32(w[i-2], 17) ^ rotr32(w[i-2], 19) ^ (w[i-2] >> 10);
        w[i] = w[i-16] + s0 + w[i-7] + s1;
    }
    uint32_t a=ctx->state[0], b=ctx->state[1], c=ctx->state[2], d=ctx->state[3];
    uint32_t e=ctx->state[4], f=ctx->state[5], g=ctx->state[6], h=ctx->state[7];
    for (int i = 0; i < 64; i++) {
        uint32_t S1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t t1 = h + S1 + ch + K256[i] + w[i];
        uint32_t S0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = S0 + maj;
        h = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }
    ctx->state[0] += a; ctx->state[1] += b; ctx->state[2] += c; ctx->state[3] += d;
    ctx->state[4] += e; ctx->state[5] += f; ctx->state[6] += g; ctx->state[7] += h;
}

static void sha256_init(Sha256Ctx *ctx) {
    ctx->state[0]=0x6a09e667u; ctx->state[1]=0xbb67ae85u; ctx->state[2]=0x3c6ef372u; ctx->state[3]=0xa54ff53au;
    ctx->state[4]=0x510e527fu; ctx->state[5]=0x9b05688cu; ctx->state[6]=0x1f83d9abu; ctx->state[7]=0x5be0cd19u;
    ctx->bitlen = 0;
    ctx->buflen = 0;
}

static void sha256_update(Sha256Ctx *ctx, const uint8_t *data, size_t len) {
    for (size_t i = 0; i < len; i++) {
        ctx->buf[ctx->buflen++] = data[i];
        if (ctx->buflen == 64) {
            sha256_transform(ctx, ctx->buf);
            ctx->bitlen += 512;
            ctx->buflen = 0;
        }
    }
}

static void sha256_final(Sha256Ctx *ctx, uint8_t out[32]) {
    uint64_t total_bits = ctx->bitlen + ctx->buflen * 8;
    ctx->buf[ctx->buflen++] = 0x80;
    if (ctx->buflen > 56) {
        while (ctx->buflen < 64) ctx->buf[ctx->buflen++] = 0;
        sha256_transform(ctx, ctx->buf);
        ctx->buflen = 0;
    }
    while (ctx->buflen < 56) ctx->buf[ctx->buflen++] = 0;
    for (int i = 7; i >= 0; i--) ctx->buf[ctx->buflen++] = (uint8_t)(total_bits >> (i * 8));
    sha256_transform(ctx, ctx->buf);
    for (int i = 0; i < 8; i++) {
        out[i*4]   = (uint8_t)(ctx->state[i] >> 24);
        out[i*4+1] = (uint8_t)(ctx->state[i] >> 16);
        out[i*4+2] = (uint8_t)(ctx->state[i] >> 8);
        out[i*4+3] = (uint8_t)(ctx->state[i]);
    }
}

void lyn_sha256(const uint8_t *data, size_t len, uint8_t out[32]) {
    Sha256Ctx ctx;
    sha256_init(&ctx);
    if (data && len) sha256_update(&ctx, data, len);
    sha256_final(&ctx, out);
}

void lyn_sha256_hex(const uint8_t *data, size_t len, char out[65]) {
    static const char hx[] = "0123456789abcdef";
    uint8_t d[32];
    lyn_sha256(data, len, d);
    for (int i = 0; i < 32; i++) {
        out[i*2]   = hx[d[i] >> 4];
        out[i*2+1] = hx[d[i] & 0xF];
    }
    out[64] = '\0';
}

/* =========================================================================
 * SHA-512 (FIPS 180-4, used for RFC 8032 Ed25519)
 * ========================================================================= */

typedef struct {
    uint64_t state[8];
    uint64_t len_hi, len_lo;
    uint8_t  buf[128];
    size_t   buflen;
} Sha512Ctx;

static const uint64_t K512[80] = {
    0x428a2f98d728ae22ULL,0x7137449123ef65cdULL,0xb5c0fbcfec4d3b2fULL,0xe9b5dba58189dbbcULL,
    0x3956c25bf348b538ULL,0x59f111f1b605d019ULL,0x923f82a4af194f9bULL,0xab1c5ed5da6d8118ULL,
    0xd807aa98a3030242ULL,0x12835b0145706fbeULL,0x243185be4ee4b28cULL,0x550c7dc3d5ffb4e2ULL,
    0x72be5d74f27b896fULL,0x80deb1fe3b1696b1ULL,0x9bdc06a725c71235ULL,0xc19bf174cf692694ULL,
    0xe49b69c19ef14ad2ULL,0xefbe4786384f25e3ULL,0x0fc19dc68b8cd5b5ULL,0x240ca1cc77ac9c65ULL,
    0x2de92c6f592b0275ULL,0x4a7484aa6ea6e483ULL,0x5cb0a9dcbd41fbd4ULL,0x76f988da831153b5ULL,
    0x983e5152ee66dfabULL,0xa831c66d2db43210ULL,0xb00327c898fb213fULL,0xbf597fc7beef0ee4ULL,
    0xc6e00bf33da88fc2ULL,0xd5a79147930aa725ULL,0x06ca6351e003826fULL,0x142929670a0e6e70ULL,
    0x27b70a8546d22ffcULL,0x2e1b21385c26c926ULL,0x4d2c6dfc5ac42aedULL,0x53380d139d95b3dfULL,
    0x650a73548baf63deULL,0x766a0abb3c77b2a8ULL,0x81c2c92e47edaee6ULL,0x92722c851482353bULL,
    0xa2bfe8a14cf10364ULL,0xa81a664bbc423001ULL,0xc24b8b70d0f89791ULL,0xc76c51a30654be30ULL,
    0xd192e819d6ef5218ULL,0xd69906245565a910ULL,0xf40e35855771202aULL,0x106aa07032bbd1b8ULL,
    0x19a4c116b8d2d0c8ULL,0x1e376c085141ab53ULL,0x2748774cdf8eeb99ULL,0x34b0bcb5e19b48a8ULL,
    0x391c0cb3c5c95a63ULL,0x4ed8aa4ae3418acbULL,0x5b9cca4f7763e373ULL,0x682e6ff3d6b2b8a3ULL,
    0x748f82ee5defb2fcULL,0x78a5636f43172f60ULL,0x84c87814a1f0ab72ULL,0x8cc702081a6439ecULL,
    0x90befffa23631e28ULL,0xa4506cebde82bde9ULL,0xbef9a3f7b2c67915ULL,0xc67178f2e372532bULL,
    0xca273eceea26619cULL,0xd186b8c721c0c207ULL,0xeada7dd6cde0eb1eULL,0xf57d4f7fee6ed178ULL,
    0x06f067aa72176fbaULL,0x0a637dc5a2c898a6ULL,0x113f9804bef90daeULL,0x1b710b35131c471bULL,
    0x28db77f523047d84ULL,0x32caab7b40c72493ULL,0x3c9ebe0a15c9bebcULL,0x431d67c49c100d4cULL,
    0x4cc5d4becb3e42b6ULL,0x597f299cfc657e2aULL,0x5fcb6fab3ad6faecULL,0x6c44198c4a475817ULL
};

static inline uint64_t rotr64(uint64_t x, unsigned n) { return (x >> n) | (x << (64 - n)); }

static void sha512_transform(Sha512Ctx *ctx, const uint8_t block[128]) {
    uint64_t w[80];
    for (int i = 0; i < 16; i++) {
        w[i] = 0;
        for (int j = 0; j < 8; j++) w[i] = (w[i] << 8) | block[i*8 + j];
    }
    for (int i = 16; i < 80; i++) {
        uint64_t s0 = rotr64(w[i-15], 1) ^ rotr64(w[i-15], 8) ^ (w[i-15] >> 7);
        uint64_t s1 = rotr64(w[i-2], 19) ^ rotr64(w[i-2], 61) ^ (w[i-2] >> 6);
        w[i] = w[i-16] + s0 + w[i-7] + s1;
    }
    uint64_t a=ctx->state[0], b=ctx->state[1], c=ctx->state[2], d=ctx->state[3];
    uint64_t e=ctx->state[4], f=ctx->state[5], g=ctx->state[6], h=ctx->state[7];
    for (int i = 0; i < 80; i++) {
        uint64_t S1 = rotr64(e, 14) ^ rotr64(e, 18) ^ rotr64(e, 41);
        uint64_t ch = (e & f) ^ ((~e) & g);
        uint64_t t1 = h + S1 + ch + K512[i] + w[i];
        uint64_t S0 = rotr64(a, 28) ^ rotr64(a, 34) ^ rotr64(a, 39);
        uint64_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint64_t t2 = S0 + maj;
        h = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }
    ctx->state[0] += a; ctx->state[1] += b; ctx->state[2] += c; ctx->state[3] += d;
    ctx->state[4] += e; ctx->state[5] += f; ctx->state[6] += g; ctx->state[7] += h;
}

static void sha512_init(Sha512Ctx *ctx) {
    ctx->state[0]=0x6a09e667f3bcc908ULL; ctx->state[1]=0xbb67ae8584caa73bULL;
    ctx->state[2]=0x3c6ef372fe94f82bULL; ctx->state[3]=0xa54ff53a5f1d36f1ULL;
    ctx->state[4]=0x510e527fade682d1ULL; ctx->state[5]=0x9b05688c2b3e6c1fULL;
    ctx->state[6]=0x1f83d9abfb41bd6bULL; ctx->state[7]=0x5be0cd19137e2179ULL;
    ctx->len_hi = ctx->len_lo = 0;
    ctx->buflen = 0;
}

static void sha512_update(Sha512Ctx *ctx, const uint8_t *data, size_t len) {
    uint64_t add_lo = (uint64_t)len * 8;
    if (ctx->len_lo + add_lo < ctx->len_lo) ctx->len_hi++;
    ctx->len_lo += add_lo;
    for (size_t i = 0; i < len; i++) {
        ctx->buf[ctx->buflen++] = data[i];
        if (ctx->buflen == 128) {
            sha512_transform(ctx, ctx->buf);
            ctx->buflen = 0;
        }
    }
}

static void sha512_final(Sha512Ctx *ctx, uint8_t out[64]) {
    ctx->buf[ctx->buflen++] = 0x80;
    if (ctx->buflen > 112) {
        while (ctx->buflen < 128) ctx->buf[ctx->buflen++] = 0;
        sha512_transform(ctx, ctx->buf);
        ctx->buflen = 0;
    }
    while (ctx->buflen < 112) ctx->buf[ctx->buflen++] = 0;
    for (int i = 7; i >= 0; i--) ctx->buf[ctx->buflen++] = (uint8_t)(ctx->len_hi >> (i * 8));
    for (int i = 7; i >= 0; i--) ctx->buf[ctx->buflen++] = (uint8_t)(ctx->len_lo >> (i * 8));
    sha512_transform(ctx, ctx->buf);
    for (int i = 0; i < 8; i++) {
        for (int j = 7; j >= 0; j--) out[i*8 + (7 - j)] = (uint8_t)(ctx->state[i] >> (j * 8));
    }
}

void lyn_sha512(const uint8_t *data, size_t len, uint8_t out[64]) {
    Sha512Ctx ctx;
    sha512_init(&ctx);
    if (data && len) sha512_update(&ctx, data, len);
    sha512_final(&ctx, out);
}

/* =========================================================================
 * HMAC-SHA256 & PBKDF2-HMAC-SHA256 (H-15)
 * ========================================================================= */

void lyn_hmac_sha256(const uint8_t *key, size_t key_len,
                     const uint8_t *data, size_t data_len,
                     uint8_t out[32]) {
    uint8_t kblock[64];
    memset(kblock, 0, sizeof(kblock));
    if (key_len > 64) {
        lyn_sha256(key, key_len, kblock);
    } else if (key && key_len) {
        memcpy(kblock, key, key_len);
    }
    uint8_t ipad[64], opad[64];
    for (int i = 0; i < 64; i++) {
        ipad[i] = kblock[i] ^ 0x36;
        opad[i] = kblock[i] ^ 0x5c;
    }
    Sha256Ctx inner;
    sha256_init(&inner);
    sha256_update(&inner, ipad, 64);
    if (data && data_len) sha256_update(&inner, data, data_len);
    uint8_t ih[32];
    sha256_final(&inner, ih);

    Sha256Ctx outer;
    sha256_init(&outer);
    sha256_update(&outer, opad, 64);
    sha256_update(&outer, ih, 32);
    sha256_final(&outer, out);
}

void lyn_hmac_sha256_hex(const uint8_t *key, size_t key_len,
                         const uint8_t *data, size_t data_len,
                         char out[65]) {
    static const char hx[] = "0123456789abcdef";
    uint8_t d[32];
    lyn_hmac_sha256(key, key_len, data, data_len, d);
    for (int i = 0; i < 32; i++) {
        out[i*2]   = hx[d[i] >> 4];
        out[i*2+1] = hx[d[i] & 0xF];
    }
    out[64] = '\0';
}

void lyn_pbkdf2_sha256(const uint8_t *password, size_t pass_len,
                       const uint8_t *salt, size_t salt_len,
                       uint32_t iterations, uint8_t *dk, size_t dk_len) {
    /* Precompute inner/outer HMAC contexts once for massive speedup at 600,000 iters */
    uint8_t kblock[64];
    memset(kblock, 0, sizeof(kblock));
    if (pass_len > 64) lyn_sha256(password, pass_len, kblock);
    else if (password && pass_len) memcpy(kblock, password, pass_len);
    uint8_t ipad[64], opad[64];
    for (int i = 0; i < 64; i++) { ipad[i] = kblock[i] ^ 0x36; opad[i] = kblock[i] ^ 0x5c; }
    Sha256Ctx ictx_base, octx_base;
    sha256_init(&ictx_base); sha256_update(&ictx_base, ipad, 64);
    sha256_init(&octx_base); sha256_update(&octx_base, opad, 64);

    uint32_t blocks = (uint32_t)((dk_len + 31) / 32);
    for (uint32_t b = 1; b <= blocks; b++) {
        uint8_t be[4] = { (uint8_t)(b >> 24), (uint8_t)(b >> 16), (uint8_t)(b >> 8), (uint8_t)b };
        Sha256Ctx ic = ictx_base, oc = octx_base;
        if (salt && salt_len) sha256_update(&ic, salt, salt_len);
        sha256_update(&ic, be, 4);
        uint8_t u[32], t[32];
        sha256_final(&ic, u);
        sha256_update(&oc, u, 32);
        sha256_final(&oc, u);
        memcpy(t, u, 32);

        for (uint32_t it = 1; it < iterations; it++) {
            ic = ictx_base;
            sha256_update(&ic, u, 32);
            sha256_final(&ic, u);
            oc = octx_base;
            sha256_update(&oc, u, 32);
            sha256_final(&oc, u);
            for (int k = 0; k < 32; k++) t[k] ^= u[k];
        }
        size_t off = (size_t)(b - 1) * 32;
        size_t cp = dk_len - off < 32 ? dk_len - off : 32;
        memcpy(dk + off, t, cp);
    }
}

/* =========================================================================
 * CSPRNG, Constant-Time Equal, Encoding
 * ========================================================================= */

void lyn_random_bytes(uint8_t *buf, size_t len) {
    if (!buf || len == 0) return;
    int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
    size_t got = 0;
    while (fd >= 0 && got < len) {
        ssize_t r = read(fd, buf + got, len - got);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) break;
        got += (size_t)r;
    }
    if (fd >= 0) close(fd);
    if (got < len) {
        /* Keys, session ids and salts come from here: better no answer than a guessable one */
        fprintf(stderr, "[lyn] no random numbers from the system\n");
        abort();
    }
}

char *lyn_hex_encode(const uint8_t *in, size_t len) {
    static const char hx[] = "0123456789abcdef";
    char *out = (char *)malloc(len * 2 + 1);
    for (size_t i = 0; i < len; i++) {
        out[i*2]   = hx[in[i] >> 4];
        out[i*2+1] = hx[in[i] & 0xF];
    }
    out[len * 2] = '\0';
    return out;
}

static int hex_nibble(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool lyn_hex_decode(const char *hex, uint8_t *out, size_t out_cap, size_t *out_len) {
    if (!hex) return false;
    size_t n = strlen(hex);
    if ((n & 1) != 0 || n / 2 > out_cap) return false;
    for (size_t i = 0; i < n; i += 2) {
        int h1 = hex_nibble(hex[i]), h2 = hex_nibble(hex[i+1]);
        if (h1 < 0 || h2 < 0) return false;
        out[i/2] = (uint8_t)((h1 << 4) | h2);
    }
    if (out_len) *out_len = n / 2;
    return true;
}

char *lyn_random_hex(size_t nbytes) {
    uint8_t *b = (uint8_t *)malloc(nbytes ? nbytes : 1);
    lyn_random_bytes(b, nbytes);
    char *s = lyn_hex_encode(b, nbytes);
    free(b);
    return s;
}

char *lyn_b64_encode(const uint8_t *in, size_t len, bool url_safe) {
    const char *tbl = url_safe
        ? "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_"
        : "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t cap = ((len + 2) / 3) * 4 + 1;
    char *out = (char *)malloc(cap);
    size_t o = 0;
    for (size_t i = 0; i < len; i += 3) {
        uint32_t v = (uint32_t)in[i] << 16;
        if (i + 1 < len) v |= (uint32_t)in[i+1] << 8;
        if (i + 2 < len) v |= (uint32_t)in[i+2];
        out[o++] = tbl[(v >> 18) & 63];
        out[o++] = tbl[(v >> 12) & 63];
        if (i + 1 < len) out[o++] = tbl[(v >> 6) & 63];
        else if (!url_safe) out[o++] = '=';
        if (i + 2 < len) out[o++] = tbl[v & 63];
        else if (!url_safe) out[o++] = '=';
    }
    out[o] = '\0';
    return out;
}

static int b64_val(char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+' || c == '-') return 62;
    if (c == '/' || c == '_') return 63;
    return -1;
}

uint8_t *lyn_b64_decode(const char *in, size_t *out_len) {
    if (out_len) *out_len = 0;
    if (!in) return NULL;
    size_t len = strlen(in);
    uint8_t *out = (uint8_t *)malloc((len * 3) / 4 + 4);
    size_t o = 0;
    uint32_t acc = 0;
    int bits = 0;
    for (size_t i = 0; i < len; i++) {
        if (in[i] == '=' || in[i] == ' ' || in[i] == '\n' || in[i] == '\r') continue;
        int v = b64_val(in[i]);
        if (v < 0) { free(out); return NULL; }
        acc = (acc << 6) | (uint32_t)v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out[o++] = (uint8_t)((acc >> bits) & 0xFF);
        }
    }
    out[o] = 0;
    if (out_len) *out_len = o;
    return out;
}

char *lyn_random_b64url(size_t nbytes) {
    uint8_t *b = (uint8_t *)malloc(nbytes ? nbytes : 1);
    lyn_random_bytes(b, nbytes);
    char *s = lyn_b64_encode(b, nbytes, true);
    free(b);
    return s;
}

bool lyn_ct_equal(const void *a, size_t alen, const void *b, size_t blen) {
    if (!a || !b) return false;
    const volatile uint8_t *pa = (const volatile uint8_t *)a;
    const volatile uint8_t *pb = (const volatile uint8_t *)b;
    size_t maxlen = alen > blen ? alen : blen;
    uint8_t diff = (uint8_t)(alen != blen);
    for (size_t i = 0; i < maxlen; i++) {
        uint8_t xa = i < alen ? pa[i] : 0;
        uint8_t xb = i < blen ? pb[i] : 0;
        diff |= (uint8_t)(xa ^ xb);
    }
    return diff == 0;
}

/* =========================================================================
 * Passwords (PBKDF2-SHA256 600,000 iters, H-15 / H-16)
 * ========================================================================= */

char *lyn_password_hash_iters(const char *password, uint32_t iters) {
    if (!password) password = "";
    if (iters < 1000) iters = LYN_PBKDF2_DEFAULT_ITERS;
    uint8_t salt[16], dk[32];
    lyn_random_bytes(salt, sizeof(salt));
    lyn_pbkdf2_sha256((const uint8_t *)password, strlen(password), salt, sizeof(salt), iters, dk, sizeof(dk));
    char *s_b64 = lyn_b64_encode(salt, sizeof(salt), true);
    char *d_b64 = lyn_b64_encode(dk, sizeof(dk), true);
    LynBuf b;
    lynbuf_init(&b);
    lynbuf_appendf(&b, "$lyn-pbkdf2-sha256$%u$%s$%s", (unsigned)iters, s_b64, d_b64);
    free(s_b64); free(d_b64);
    return lynbuf_steal(&b);
}

/* LYN_PBKDF2_ITERS may ask for more rounds than the default, never for fewer */
static uint32_t pbkdf2_rounds(void) {
    const char *env_it = getenv("LYN_PBKDF2_ITERS");
    long n = env_it ? strtol(env_it, NULL, 10) : 0;
    return n > LYN_PBKDF2_DEFAULT_ITERS && n <= 5000000 ? (uint32_t)n : LYN_PBKDF2_DEFAULT_ITERS;
}

char *lyn_password_hash(const char *password) {
    return lyn_password_hash_iters(password, pbkdf2_rounds());
}

bool lyn_password_needs_rehash(const char *stored_hash) {
    const char *prefix = "$lyn-pbkdf2-sha256$";
    size_t plen = strlen(prefix);
    if (!stored_hash || strncmp(stored_hash, prefix, plen) != 0) return true;
    return strtoul(stored_hash + plen, NULL, 10) < pbkdf2_rounds();
}

bool lyn_password_verify(const char *password, const char *stored_hash) {
    if (!password || !stored_hash) return false;
    const char *prefix = "$lyn-pbkdf2-sha256$";
    size_t plen = strlen(prefix);
    if (strncmp(stored_hash, prefix, plen) != 0) return false;
    const char *p = stored_hash + plen;
    const char *d1 = strchr(p, '$');
    if (!d1) return false;
    uint32_t iters = (uint32_t)strtoul(p, NULL, 10);
    if (iters < 1000 || iters > 5000000) return false;
    const char *d2 = strchr(d1 + 1, '$');
    if (!d2) return false;
    char *s_str = lyn_strndup(d1 + 1, (size_t)(d2 - d1 - 1));
    const char *dk_str = d2 + 1;
    size_t salt_len = 0, dk_len = 0;
    uint8_t *salt = lyn_b64_decode(s_str, &salt_len);
    uint8_t *expected = lyn_b64_decode(dk_str, &dk_len);
    free(s_str);
    if (!salt || !expected || dk_len != 32) {
        free(salt); free(expected); return false;
    }
    uint8_t got[32];
    lyn_pbkdf2_sha256((const uint8_t *)password, strlen(password), salt, salt_len, iters, got, 32);
    bool ok = lyn_ct_equal(got, 32, expected, 32);
    free(salt); free(expected);
    return ok;
}

void lyn_password_dummy_verify(const char *password) {
    /* H-16: Prevent user enumeration timing side-channel */
    static const uint8_t dummy_salt[16] = {1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16};
    uint8_t dk[32];
    uint32_t iters = pbkdf2_rounds();
    lyn_pbkdf2_sha256((const uint8_t *)(password ? password : "x"), password ? strlen(password) : 1,
                      dummy_salt, sizeof(dummy_salt), iters, dk, sizeof(dk));
}

/* =========================================================================
 * Pure C11 RFC 8032 Ed25519 (TweetNaCl-style 16-limb GF(2^255-19))
 * ========================================================================= */

typedef int64_t gf[16];

static const gf GF0 = {0};
static const gf GF1 = {1};
static const gf D_ED = {0x78a3,0x1359,0x4dca,0x75eb,0xd8ab,0x4141,0x0a4d,0x0070,
                        0xe898,0x7779,0x4079,0x8cc7,0xfe73,0x2b6f,0x6cee,0x5203};
static const gf D2_ED = {0xf159,0x26b2,0x9b94,0xebd6,0xb156,0x8283,0x149a,0x00e0,
                         0xd130,0xeef3,0x80f2,0x198e,0xfce7,0x56df,0xd9dc,0x2406};
static const gf X_BASE = {0xd51a,0x8f25,0x2d60,0xc956,0xa7b2,0x9525,0xc760,0x692c,
                          0xdc5c,0xfdd6,0xe231,0xc0a4,0x53fe,0xcd6e,0x36d3,0x2169};
static const gf Y_BASE = {0x6658,0x6666,0x6666,0x6666,0x6666,0x6666,0x6666,0x6666,
                          0x6666,0x6666,0x6666,0x6666,0x6666,0x6666,0x6666,0x6666};
static const gf I_ED = {0xa0b0,0x4a0e,0x1b27,0xc4ee,0xe478,0xad2f,0x1806,0x2f43,
                        0xd7a7,0x3dfb,0x0099,0x2b4d,0xdf0b,0x4fc1,0x2480,0x2b83};

static void set25519(gf r, const gf a) { for (int i = 0; i < 16; i++) r[i] = a[i]; }

static void car25519(gf o) {
    for (int i = 0; i < 16; i++) {
        o[i] += (1LL << 16);
        int64_t c = o[i] >> 16;
        o[(i + 1) * (i < 15)] += c - 1 + 37 * (c - 1) * (i == 15);
        o[i] -= c * 65536; /* c can be negative, so no << */
    }
}

static void sel25519(gf p, gf q, int b) {
    int64_t c = ~(b - 1);
    for (int i = 0; i < 16; i++) {
        int64_t t = c & (p[i] ^ q[i]);
        p[i] ^= t;
        q[i] ^= t;
    }
}

static void pack25519(uint8_t o[32], const gf n) {
    gf m, t;
    for (int i = 0; i < 16; i++) t[i] = n[i];
    car25519(t); car25519(t); car25519(t);
    for (int j = 0; j < 2; j++) {
        m[0] = t[0] - 0xffed;
        for (int i = 1; i < 15; i++) {
            m[i] = t[i] - 0xffff - ((m[i - 1] >> 16) & 1);
            m[i - 1] &= 0xffff;
        }
        m[15] = t[15] - 0x7fff - ((m[14] >> 16) & 1);
        int b = (int)((m[15] >> 16) & 1);
        m[14] &= 0xffff;
        sel25519(t, m, 1 - b);
    }
    for (int i = 0; i < 16; i++) {
        o[2 * i]     = (uint8_t)(t[i] & 0xff);
        o[2 * i + 1] = (uint8_t)(t[i] >> 8);
    }
}

static void unpack25519(gf o, const uint8_t n[32]) {
    for (int i = 0; i < 16; i++) o[i] = n[2*i] + ((int64_t)n[2*i + 1] << 8);
    o[15] &= 0x7fff;
}

static void A(gf o, const gf a, const gf b) { for (int i = 0; i < 16; i++) o[i] = a[i] + b[i]; }
static void Z(gf o, const gf a, const gf b) { for (int i = 0; i < 16; i++) o[i] = a[i] - b[i]; }

static void M(gf o, const gf a, const gf b) {
    int64_t t[31] = {0};
    for (int i = 0; i < 16; i++)
        for (int j = 0; j < 16; j++)
            t[i + j] += a[i] * b[j];
    for (int i = 0; i < 15; i++) t[i] += 38 * t[i + 16];
    for (int i = 0; i < 16; i++) o[i] = t[i];
    car25519(o); car25519(o);
}

static void S(gf o, const gf a) { M(o, a, a); }

static void inv25519(gf o, const gf i) {
    gf c;
    set25519(c, i);
    for (int a = 253; a >= 0; a--) {
        S(c, c);
        if (a != 2 && a != 4) M(c, c, i);
    }
    set25519(o, c);
}

static void pow2523(gf o, const gf i) {
    gf c;
    set25519(c, i);
    for (int a = 250; a >= 0; a--) {
        S(c, c);
        if (a != 1) M(c, c, i);
    }
    set25519(o, c);
}

static int neq25519(const gf a, const gf b) {
    uint8_t c[32], d[32];
    pack25519(c, a); pack25519(d, b);
    return !lyn_ct_equal(c, 32, d, 32);
}

static uint8_t par25519(const gf a) {
    uint8_t d[32];
    pack25519(d, a);
    return d[0] & 1;
}

static void ed_add(gf p[4], gf q[4]) {
    gf a, b, c, d, t, e, f, g, h;
    Z(a, p[1], p[0]); Z(t, q[1], q[0]); M(a, a, t);
    A(b, p[0], p[1]); A(t, q[0], q[1]); M(b, b, t);
    M(c, p[3], q[3]); M(c, c, D2_ED);
    M(d, p[2], q[2]); A(d, d, d);
    Z(e, b, a); Z(f, d, c); A(g, d, c); A(h, b, a);
    M(p[0], e, f); M(p[1], h, g); M(p[2], g, f); M(p[3], e, h);
}

static void cswap(gf p[4], gf q[4], uint8_t b) {
    for (int i = 0; i < 4; i++) sel25519(p[i], q[i], b);
}

static void ed_pack(uint8_t r[32], gf p[4]) {
    gf tx, ty, zi;
    inv25519(zi, p[2]);
    M(tx, p[0], zi); M(ty, p[1], zi);
    pack25519(r, ty);
    r[31] ^= (uint8_t)(par25519(tx) << 7);
}

static void scalarmult(gf p[4], gf q[4], const uint8_t s[32]) {
    set25519(p[0], GF0); set25519(p[1], GF1);
    set25519(p[2], GF1); set25519(p[3], GF0);
    for (int i = 255; i >= 0; i--) {
        uint8_t b = (s[i / 8] >> (i & 7)) & 1;
        cswap(p, q, b);
        ed_add(q, p);
        ed_add(p, p);
        cswap(p, q, b);
    }
}

static void scalarbase(gf p[4], const uint8_t s[32]) {
    gf q[4];
    set25519(q[0], X_BASE); set25519(q[1], Y_BASE);
    set25519(q[2], GF1); M(q[3], X_BASE, Y_BASE);
    scalarmult(p, q, s);
}

static const uint64_t L_ED[32] = {
    0xed,0xd3,0xf5,0x5c,0x1a,0x63,0x12,0x58,0xd6,0x9c,0xf7,0xa2,0xde,0xf9,0xde,0x14,
    0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0x10
};

static void modL(uint8_t r[32], int64_t x[64]) {
    for (int i = 63; i >= 32; i--) {
        int64_t carry = 0;
        int j;
        for (j = i - 32; j < i - 12; j++) {
            x[j] += carry - 16 * x[i] * (int64_t)L_ED[j - (i - 32)];
            carry = (x[j] + 128) >> 8;
            x[j] -= carry * 256;
        }
        x[j] += carry;
        x[i] = 0;
    }
    int64_t carry = 0;
    for (int j = 0; j < 32; j++) {
        x[j] += carry - (x[31] >> 4) * (int64_t)L_ED[j];
        carry = x[j] >> 8;
        x[j] &= 255;
    }
    for (int j = 0; j < 32; j++) x[j] -= carry * (int64_t)L_ED[j];
    for (int i = 0; i < 32; i++) {
        x[i + 1] += x[i] >> 8;
        r[i] = (uint8_t)(x[i] & 255);
    }
}

static void reduce_ed(uint8_t r[64]) {
    int64_t x[64];
    for (int i = 0; i < 64; i++) x[i] = (int64_t)r[i];
    for (int i = 0; i < 64; i++) r[i] = 0;
    modL(r, x);
}

static int unpackneg(gf r[4], const uint8_t p[32]) {
    gf t, chk, num, den, den2, den4, den6;
    set25519(r[2], GF1);
    unpack25519(r[1], p);
    S(num, r[1]);
    M(den, num, D_ED);
    Z(num, num, r[2]);
    A(den, r[2], den);
    S(den2, den);
    S(den4, den2);
    M(den6, den4, den2);
    M(t, den6, num);
    M(t, t, den);
    pow2523(t, t);
    M(t, t, num);
    M(t, t, den);
    M(t, t, den);
    M(r[0], t, den);
    S(chk, r[0]);
    M(chk, chk, den);
    if (neq25519(chk, num)) M(r[0], r[0], I_ED);
    S(chk, r[0]);
    M(chk, chk, den);
    if (neq25519(chk, num)) return -1;
    if (par25519(r[0]) == (p[31] >> 7)) Z(r[0], GF0, r[0]);
    M(r[3], r[0], r[1]);
    return 0;
}

void lyn_ed25519_keypair_from_seed(const uint8_t seed[32], uint8_t pk[32], uint8_t sk[64]) {
    uint8_t d[64];
    gf p[4];
    lyn_sha512(seed, 32, d);
    d[0] &= 248;
    d[31] &= 127;
    d[31] |= 64;
    scalarbase(p, d);
    ed_pack(pk, p);
    memcpy(sk, seed, 32);
    memcpy(sk + 32, pk, 32);
}

void lyn_ed25519_keygen(uint8_t pk[32], uint8_t sk[64]) {
    uint8_t seed[32];
    lyn_random_bytes(seed, 32);
    lyn_ed25519_keypair_from_seed(seed, pk, sk);
}

void lyn_ed25519_sign(const uint8_t *msg, size_t msg_len,
                      const uint8_t sk[64], uint8_t sig[64]) {
    uint8_t d[64], r[64], h[64];
    gf p[4];
    lyn_sha512(sk, 32, d);
    d[0] &= 248;
    d[31] &= 127;
    d[31] |= 64;

    Sha512Ctx sc;
    sha512_init(&sc);
    sha512_update(&sc, d + 32, 32);
    if (msg && msg_len) sha512_update(&sc, msg, msg_len);
    sha512_final(&sc, r);
    reduce_ed(r);
    scalarbase(p, r);
    ed_pack(sig, p);

    sha512_init(&sc);
    sha512_update(&sc, sig, 32);
    sha512_update(&sc, sk + 32, 32);
    if (msg && msg_len) sha512_update(&sc, msg, msg_len);
    sha512_final(&sc, h);
    reduce_ed(h);

    int64_t x[64] = {0};
    for (int i = 0; i < 32; i++) x[i] = (int64_t)r[i];
    for (int i = 0; i < 32; i++)
        for (int j = 0; j < 32; j++)
            x[i + j] += (int64_t)h[i] * (int64_t)d[j];
    modL(sig + 32, x);
}

bool lyn_ed25519_verify(const uint8_t *msg, size_t msg_len,
                        const uint8_t pk[32], const uint8_t sig[64]) {
    uint8_t t[32], h[64];
    gf p[4], q[4];
    if (unpackneg(q, pk) != 0) return false;

    Sha512Ctx sc;
    sha512_init(&sc);
    sha512_update(&sc, sig, 32);
    sha512_update(&sc, pk, 32);
    if (msg && msg_len) sha512_update(&sc, msg, msg_len);
    sha512_final(&sc, h);
    reduce_ed(h);

    scalarmult(p, q, h);
    scalarbase(q, sig + 32);
    ed_add(p, q);
    ed_pack(t, p);
    return lyn_ct_equal(sig, 32, t, 32);
}
