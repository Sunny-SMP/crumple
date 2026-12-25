// AES-128-CFB8 with the CPU's AES instructions, for x86_64.
//
// CFB8 runs a whole AES block operation for every byte, on a 16-byte shift register of the previous
// ciphertext. OpenSSL has no fast path for it: it calls its block function through a pointer and
// rebuilds the shift register in memory for every byte. Here, the register stays in an SSE register.
//
// Implements the natives of OpenSslCipherImpl, like jni_cipher_openssl.c and jni_cipher_macos.c. Only
// one of them is ever loaded: JNI_OnLoad below fails on a CPU without the instructions used here, and
// crumple then tries the OpenSSL libraries.
#include <cpuid.h>
#include <jni.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <tmmintrin.h>
#include <wmmintrin.h>
#include "jni_util.h"

// Set per function instead of with -maes -mssse3, so the compiler can't use these instructions in
// JNI_OnLoad, before the CPU is known to have them.
#define TARGET_AESNI __attribute__((target("aes,ssse3")))

#define ROUNDS 10
#define BLOCK 16

typedef unsigned char byte;

typedef struct {
    __m128i roundKeys[ROUNDS + 1];
    // The previous 16 ciphertext bytes, oldest first; the IV at the start.
    __m128i shiftRegister;
    jboolean encrypt;
} cipher_ctx;

// malloc only aligns for max_align_t, and the SSE loads and stores of the context need 16 bytes.
_Static_assert(_Alignof(cipher_ctx) <= _Alignof(max_align_t), "malloc doesn't align cipher_ctx");

TARGET_AESNI static inline __m128i
nextRoundKey(__m128i key, __m128i assist)
{
    assist = _mm_shuffle_epi32(assist, 0xff);
    key = _mm_xor_si128(key, _mm_slli_si128(key, 4));
    key = _mm_xor_si128(key, _mm_slli_si128(key, 8));
    return _mm_xor_si128(key, assist);
}

TARGET_AESNI static void
initContext(cipher_ctx *ctx, const byte *key, const byte *iv, jboolean encrypt)
{
    __m128i *k = ctx->roundKeys;
    k[0] = _mm_loadu_si128((const __m128i *) key);
    // The round constant has to be an immediate, so this can't be a loop.
    k[1] = nextRoundKey(k[0], _mm_aeskeygenassist_si128(k[0], 0x01));
    k[2] = nextRoundKey(k[1], _mm_aeskeygenassist_si128(k[1], 0x02));
    k[3] = nextRoundKey(k[2], _mm_aeskeygenassist_si128(k[2], 0x04));
    k[4] = nextRoundKey(k[3], _mm_aeskeygenassist_si128(k[3], 0x08));
    k[5] = nextRoundKey(k[4], _mm_aeskeygenassist_si128(k[4], 0x10));
    k[6] = nextRoundKey(k[5], _mm_aeskeygenassist_si128(k[5], 0x20));
    k[7] = nextRoundKey(k[6], _mm_aeskeygenassist_si128(k[6], 0x40));
    k[8] = nextRoundKey(k[7], _mm_aeskeygenassist_si128(k[7], 0x80));
    k[9] = nextRoundKey(k[8], _mm_aeskeygenassist_si128(k[8], 0x1b));
    k[10] = nextRoundKey(k[9], _mm_aeskeygenassist_si128(k[9], 0x36));
    ctx->shiftRegister = _mm_loadu_si128((const __m128i *) iv);
    ctx->encrypt = encrypt;
}

// Every byte depends on the ciphertext byte before it, so this can only run one block at a time.
TARGET_AESNI static void
encrypt(cipher_ctx *ctx, const byte *source, byte *dest, jint len)
{
    const __m128i *k = ctx->roundKeys;
    __m128i reg = ctx->shiftRegister;

    for (jint i = 0; i < len; i++) {
        __m128i block = _mm_xor_si128(reg, k[0]);
#pragma GCC unroll 9
        for (int round = 1; round < ROUNDS; round++) {
            block = _mm_aesenc_si128(block, k[round]);
        }
        // The last round XORs its key into the result. With the plaintext byte XORed into that key,
        // the lowest byte of the result is the ciphertext byte, without another dependent step.
        __m128i lastKey = _mm_xor_si128(k[ROUNDS], _mm_cvtsi32_si128(source[i]));
        block = _mm_aesenclast_si128(block, lastKey);
        dest[i] = (byte) _mm_cvtsi128_si32(block);
        reg = _mm_alignr_epi8(block, reg, 1);
    }

    ctx->shiftRegister = reg;
}

// Decrypts 16 bytes. The shift register for each of them only holds ciphertext, which is all known
// up front, so the blocks run through the AES unit in parallel, 8 at a time.
//
// source and dest may be the same: the ciphertext is loaded before anything is written, and each
// byte is read before it is replaced.
TARGET_AESNI static inline __m128i
decrypt16(const __m128i *k, __m128i reg, const byte *source, byte *dest)
{
    __m128i ciphertext = _mm_loadu_si128((const __m128i *) source);
    __m128i blocks[BLOCK] = {
        reg,
        _mm_alignr_epi8(ciphertext, reg, 1),
        _mm_alignr_epi8(ciphertext, reg, 2),
        _mm_alignr_epi8(ciphertext, reg, 3),
        _mm_alignr_epi8(ciphertext, reg, 4),
        _mm_alignr_epi8(ciphertext, reg, 5),
        _mm_alignr_epi8(ciphertext, reg, 6),
        _mm_alignr_epi8(ciphertext, reg, 7),
        _mm_alignr_epi8(ciphertext, reg, 8),
        _mm_alignr_epi8(ciphertext, reg, 9),
        _mm_alignr_epi8(ciphertext, reg, 10),
        _mm_alignr_epi8(ciphertext, reg, 11),
        _mm_alignr_epi8(ciphertext, reg, 12),
        _mm_alignr_epi8(ciphertext, reg, 13),
        _mm_alignr_epi8(ciphertext, reg, 14),
        _mm_alignr_epi8(ciphertext, reg, 15),
    };

#pragma GCC unroll 2
    for (int half = 0; half < BLOCK; half += 8) {
#pragma GCC unroll 8
        for (int i = half; i < half + 8; i++) {
            blocks[i] = _mm_xor_si128(blocks[i], k[0]);
        }
#pragma GCC unroll 9
        for (int round = 1; round < ROUNDS; round++) {
#pragma GCC unroll 8
            for (int i = half; i < half + 8; i++) {
                blocks[i] = _mm_aesenc_si128(blocks[i], k[round]);
            }
        }
#pragma GCC unroll 8
        for (int i = half; i < half + 8; i++) {
            blocks[i] = _mm_aesenclast_si128(blocks[i], k[ROUNDS]);
        }
    }

#pragma GCC unroll 16
    for (int i = 0; i < BLOCK; i++) {
        dest[i] = source[i] ^ (byte) _mm_cvtsi128_si32(blocks[i]);
    }
    return ciphertext;
}

TARGET_AESNI static void
decrypt(cipher_ctx *ctx, const byte *source, byte *dest, jint len)
{
    const __m128i *k = ctx->roundKeys;
    __m128i reg = ctx->shiftRegister;

    jint i = 0;
    for (; len - i >= BLOCK; i += BLOCK) {
        reg = decrypt16(k, reg, source + i, dest + i);
    }

    // Most packets sent by players are small, so the rest goes through the parallel path too: padded
    // to 16 bytes, of which only the real ones are kept.
    jint rest = len - i;
    if (rest > 0) {
        byte window[2 * BLOCK] = {0}; // the shift register, followed by the ciphertext
        byte plaintext[BLOCK];
        _mm_storeu_si128((__m128i *) window, reg);
        memcpy(window + BLOCK, source + i, rest);
        decrypt16(k, reg, window + BLOCK, plaintext);
        memcpy(dest + i, plaintext, rest);
        reg = _mm_loadu_si128((const __m128i *) (window + rest));
    }

    ctx->shiftRegister = reg;
}

JNIEXPORT jint JNICALL
JNI_OnLoad(JavaVM *vm, void *reserved)
{
    JNIEnv *env;
    if ((*vm)->GetEnv(vm, (void **) &env, JNI_VERSION_1_8) != JNI_OK) {
        return JNI_ERR;
    }

    unsigned int eax, ebx, ecx, edx;
    if (!__get_cpuid(1, &eax, &ebx, &ecx, &edx) || !(ecx & bit_AES) || !(ecx & bit_SSSE3)) {
        throwException(env, "java/lang/UnsatisfiedLinkError", "CPU doesn't support AES and SSSE3");
        return JNI_ERR;
    }
    return JNI_VERSION_1_8;
}

JNIEXPORT jlong JNICALL
Java_io_papermc_crumple_internal_encryption_OpenSslCipherImpl_init(JNIEnv *env,
    jclass clazz,
    jbyteArray key,
    jbyteArray iv,
    jboolean encrypt)
{
    if (key == NULL) {
        throwException(env, "java/lang/NullPointerException", "key");
        return 0;
    }
    if (iv == NULL) {
        throwException(env, "java/lang/NullPointerException", "iv");
        return 0;
    }

    if ((*env)->GetArrayLength(env, key) != BLOCK) {
        throwException(env, "java/lang/IllegalArgumentException", "key not 16 bytes");
        return 0;
    }
    if ((*env)->GetArrayLength(env, iv) != BLOCK) {
        throwException(env, "java/lang/IllegalArgumentException", "IV not 16 bytes");
        return 0;
    }

    // Both buffers hold key material, so they are wiped before returning on every path.
    byte keyBytes[BLOCK];
    byte ivBytes[BLOCK];
    cipher_ctx *ctx = NULL;

    (*env)->GetByteArrayRegion(env, key, 0, BLOCK, (jbyte *) keyBytes);
    if ((*env)->ExceptionCheck(env)) {
        goto cleanup;
    }

    (*env)->GetByteArrayRegion(env, iv, 0, BLOCK, (jbyte *) ivBytes);
    if ((*env)->ExceptionCheck(env)) {
        goto cleanup;
    }

    ctx = malloc(sizeof(cipher_ctx));
    if (ctx == NULL) {
        throwException(env, "java/lang/OutOfMemoryError", "allocate cipher");
        goto cleanup;
    }
    initContext(ctx, keyBytes, ivBytes, encrypt);

cleanup:
    explicit_bzero(keyBytes, sizeof(keyBytes));
    explicit_bzero(ivBytes, sizeof(ivBytes));
    return (jlong) ctx;
}

JNIEXPORT void JNICALL
Java_io_papermc_crumple_internal_encryption_OpenSslCipherImpl_free(JNIEnv *env,
    jclass clazz,
    jlong ptr)
{
    cipher_ctx *ctx = (cipher_ctx *) ptr;
    if (ctx != NULL) {
        explicit_bzero(ctx, sizeof(cipher_ctx));
        free(ctx);
    }
}

JNIEXPORT void JNICALL
Java_io_papermc_crumple_internal_encryption_OpenSslCipherImpl_process(JNIEnv *env,
    jclass clazz,
    jlong ptr,
    jlong source,
    jint len,
    jlong dest)
{
    cipher_ctx *ctx = (cipher_ctx *) ptr;
    if (ctx->encrypt) {
        encrypt(ctx, (const byte *) source, (byte *) dest, len);
    } else {
        decrypt(ctx, (const byte *) source, (byte *) dest, len);
    }
}
