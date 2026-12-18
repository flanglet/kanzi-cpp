#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "../api/Compressor.hpp"
#include "../api/Decompressor.hpp"


// Test the API (pure C code)

#define ASSERT(cond, msg)                                       \
    do {                                                        \
        if (!(cond)) {                                          \
            fprintf(stderr, "ASSERT FAILED: %s (%s:%d)\n",      \
                    msg, __FILE__, __LINE__);                   \
            exit(EXIT_FAILURE);                                 \
        }                                                       \
    } while (0)

#define KANZI_ERR_INVALID_PARAM 18


#ifndef PORTABLE_FMEMOPEN_H
#define PORTABLE_FMEMOPEN_H

#if defined(_WIN32)

// Windows has no fmemopen
static inline FILE* portable_fmemopen(void* buf, size_t size, const char* mode)
{
    FILE* f = tmpfile();

    if (!f)
        return NULL;

    if (buf && size > 0 && strchr(mode, 'w') == NULL) {
        fwrite(buf, 1, size, f);
        rewind(f);
    }

    return f;
}

#else

// macOS does not have fmemopen, but has funopen
// BSD may not have fmemopen
// Most Linux distros do have fmemopen
static inline FILE* portable_fmemopen(void* buf, size_t size, const char* mode)
{
    (void)mode; // Only "wb" or "rb" used in tests

    // Simple implementation: use a temporary file and preload the buffer
    FILE* f = tmpfile();

    if (!f)
        return NULL;

    if (buf && size > 0 && strchr(mode, 'w') == NULL) {
        // reading: preload buffer
        fwrite(buf, 1, size, f);
        rewind(f);
    }

    return f;
}

#endif

#endif


// Helper functions
static struct cData make_params(void)
{
    struct cData p;
    memset(&p, 0, sizeof(p));

    strcpy(p.transform, "LZP");
    strcpy(p.entropy, "FPAQ");
    p.blockSize = 1024;
    p.jobs = 1;
    p.checksum = 0;
    p.headerless = 0;

    return p;
}

static void fill_buffer(uint8_t* buf, int size)
{
    for (int i = 0; i < size; i++)
        buf[i] = (uint8_t)(i * 17 + 3);
}


// initCompressor invalid parameters
static void test_init_invalid(void)
{
    printf("TEST: initCompressor invalid params...\n");

    struct cContext* ctx;
    struct cData p = make_params();
    FILE* f = portable_fmemopen(NULL, 1000, "wb");

    ASSERT(f != NULL, "fmemopen failed");

    int rc;

    rc = initCompressor(NULL, f, &ctx);
    ASSERT(rc != 0, "init should fail on NULL params");

    rc = initCompressor(&p, NULL, &ctx);
    ASSERT(rc != 0, "init should fail on NULL FILE");

    rc = initCompressor(&p, f, NULL);
    ASSERT(rc != 0, "init should fail on NULL ctx");

    p = make_params();
    memset(p.transform, 'A', sizeof(p.transform));
    rc = initCompressor(&p, f, &ctx);
    ASSERT(rc == KANZI_ERR_INVALID_PARAM,
        "init should reject unterminated transform");

    p = make_params();
    memset(p.entropy, 'B', sizeof(p.entropy));
    rc = initCompressor(&p, f, &ctx);
    ASSERT(rc == KANZI_ERR_INVALID_PARAM,
        "init should reject unterminated entropy");

    fclose(f);
}


// Basic initialization / disposal
static void test_init_dispose(void)
{
    printf("TEST: init + dispose...\n");

    struct cData p = make_params();
    struct cContext* ctx = NULL;

    FILE* f = portable_fmemopen(NULL, 4096, "wb");
    ASSERT(f != NULL, "fmemopen failed");

    ASSERT(initCompressor(&p, f, &ctx) == 0, "init failed");
    ASSERT(ctx != NULL, "ctx should not be NULL");

    size_t out = (size_t) -1;
    ASSERT(disposeCompressor(&ctx, &out) == 0, "dispose failed");

    fclose(f);
}


// Compress small block
static void test_compress_small(void)
{
    printf("TEST: small compression...\n");

    struct cData p = make_params();
    struct cContext* ctx = NULL;

    FILE* f = portable_fmemopen(NULL, 4096, "wb");
    ASSERT(f != NULL, "fmemopen failed");

    ASSERT(initCompressor(&p, f, &ctx) == 0, "init failed");

    uint8_t data[256];
    fill_buffer(data, 256);

    size_t inSize = 256;
    size_t outSize = 0;

    ASSERT(compress(ctx, data, inSize, &outSize) == 0, "compress failed");

    size_t flushed = 0;
    ASSERT(disposeCompressor(&ctx, &flushed) == 0, "dispose failed");

    fclose(f);
}


// Oversized block
static void test_compress_too_big(void)
{
    printf("TEST: oversized block handling...\n");

    struct cData p = make_params();
    p.blockSize = 1024;

    struct cContext* ctx = NULL;

    FILE* f = portable_fmemopen(NULL, 4096, "wb");
    ASSERT(f != NULL, "fmemopen failed");

    ASSERT(initCompressor(&p, f, &ctx) == 0, "init failed");

    uint8_t big[4096];
    fill_buffer(big, 4096);

    size_t inSize = sizeof(big);
    size_t outSize = 0;

    ASSERT(compress(ctx, big, inSize, &outSize) != 0, "compress should fail on oversized input");
    ASSERT(outSize == 0, "output size must be zero on error");

    size_t flushed = 0;
    ASSERT(disposeCompressor(&ctx, &flushed) == 0, "dispose failed");

    fclose(f);
}


// Two sequential blocks
static void test_compress_two_blocks(void)
{
    printf("TEST: two-block compression...\n");

    struct cData p = make_params();
    p.blockSize = 1024;

    struct cContext* ctx = NULL;

    FILE* f = portable_fmemopen(NULL, 10000, "wb");
    ASSERT(f != NULL, "fmemopen failed");

    ASSERT(initCompressor(&p, f, &ctx) == 0, "init failed");

    uint8_t a[300], b[500];
    fill_buffer(a, 300);
    fill_buffer(b, 500);

    size_t inSize, outSize;

    inSize = 300;
    outSize = 0;
    ASSERT(compress(ctx, a, inSize, &outSize) == 0, "block 1 failed");
    ASSERT(outSize <= 0, "block 1 written bytes invalid");

    inSize = 500;
    outSize = 0;
    ASSERT(compress(ctx, b, inSize, &outSize) == 0, "block 2 failed");

    size_t flushed = 0;
    ASSERT(disposeCompressor(&ctx, &flushed) == 0, "dispose failed");

    fclose(f);
}

static void test_compress_invalid_calls(void)
{
    printf("TEST: compress invalid runtime params...\n");

    struct cData p = make_params();
    struct cContext* ctx = NULL;
    FILE* f = portable_fmemopen(NULL, 4096, "wb");
    uint8_t data[32];
    size_t outSize = 123;
    size_t flushed = 0;

    ASSERT(f != NULL, "fmemopen failed");
    fill_buffer(data, sizeof(data));
    ASSERT(initCompressor(&p, f, &ctx) == 0, "init failed");

    ASSERT(compress(NULL, data, sizeof(data), &outSize) != 0,
        "compress should fail on NULL ctx");
    ASSERT(compress(ctx, data, sizeof(data), NULL) != 0,
        "compress should fail on NULL outSize");
    ASSERT(compress(ctx, NULL, 1, &outSize) != 0,
        "compress should fail on NULL src with non-zero size");

    outSize = 7;
    ASSERT(compress(ctx, NULL, 0, &outSize) == 0,
        "compress should accept NULL src with zero size");
    ASSERT(outSize == 0, "compress should not report output for zero-size input");

    ASSERT(disposeCompressor(&ctx, &flushed) == 0, "dispose failed");
    fclose(f);
}

static void test_dispose_compressor_invalid(void)
{
    printf("TEST: disposeCompressor invalid params...\n");

    struct cContext* ctx = NULL;
    size_t outSize = 0;

    ASSERT(disposeCompressor(NULL, &outSize) != 0,
        "dispose should fail on NULL ctx pointer");
    ASSERT(disposeCompressor(&ctx, &outSize) != 0,
        "dispose should fail on NULL ctx");
    ASSERT(disposeCompressor(&ctx, NULL) != 0,
        "dispose should fail on NULL outSize");
}


// Utilities
static void write_file(const char* path, const unsigned char* data, size_t len)
{
    FILE* f = fopen(path, "wb");
    ASSERT(f != NULL, "failed to write file");
    fwrite(data, 1, len, f);
    fclose(f);
}

static void compress_to_file(const char* path, const unsigned char* data, size_t len,
    int headerless)
{
    FILE* f = fopen(path, "wb");
    struct cData params;
    struct cContext* ctx = NULL;
    size_t inSize = len;
    size_t outSize = 0;
    size_t flushed = 0;

    ASSERT(f != NULL, "failed to open output file");
    memset(&params, 0, sizeof(params));
    strcpy(params.transform, "LZ");
    strcpy(params.entropy, "ANS0");
    params.blockSize = 1 << 15;
    params.jobs = 1;
    params.checksum = 0;
    params.headerless = headerless;

    ASSERT(initCompressor(&params, f, &ctx) == 0, "failed to init compressor");
    ASSERT(compress(ctx, data, inSize, &outSize) == 0, "failed to compress sample");
    ASSERT(disposeCompressor(&ctx, &flushed) == 0, "failed to dispose compressor");
    fclose(f);
}

static void test_init_decompressor_invalid(void)
{
    printf("TEST: initDecompressor invalid params...\n");

    struct dContext* ctx = NULL;
    struct dData p;
    FILE* f = portable_fmemopen(NULL, 4096, "rb");
    int rc;

    ASSERT(f != NULL, "fmemopen failed");
    memset(&p, 0, sizeof(p));
    p.bufferSize = 1024;
    p.jobs = 1;
    p.headerless = 0;

    rc = initDecompressor(NULL, f, &ctx);
    ASSERT(rc != 0, "initDecompressor should fail on NULL params");

    rc = initDecompressor(&p, NULL, &ctx);
    ASSERT(rc != 0, "initDecompressor should fail on NULL FILE");

    rc = initDecompressor(&p, f, NULL);
    ASSERT(rc != 0, "initDecompressor should fail on NULL ctx");

    p.bufferSize = ((size_t)2 * 1024 * 1024 * 1024) + 1;
    rc = initDecompressor(&p, f, &ctx);
    ASSERT(rc != 0, "initDecompressor should fail on huge buffer");

    memset(&p, 0, sizeof(p));
    p.bufferSize = 1024;
    p.jobs = 1;
    p.headerless = 1;
    p.blockSize = 1024;
    strcpy(p.entropy, "ANS0");
    memset(p.transform, 'A', sizeof(p.transform));
    rc = initDecompressor(&p, f, &ctx);
    ASSERT(rc == KANZI_ERR_INVALID_PARAM,
        "initDecompressor should reject unterminated transform");

    memset(&p, 0, sizeof(p));
    p.bufferSize = 1024;
    p.jobs = 1;
    p.headerless = 1;
    p.blockSize = 1024;
    strcpy(p.transform, "LZ");
    memset(p.entropy, 'B', sizeof(p.entropy));
    rc = initDecompressor(&p, f, &ctx);
    ASSERT(rc == KANZI_ERR_INVALID_PARAM,
        "initDecompressor should reject unterminated entropy");

    fclose(f);
}

static void test_decompress_invalid_calls(void)
{
    printf("TEST: decompress invalid runtime params...\n");

    const unsigned char input[] = "runtime validation sample";
    const char* f_name = "tmp_api_invalid.bin";
    FILE* fdec;
    struct dData params;
    struct dContext* ctx = NULL;
    unsigned char out[64];
    size_t inSize = 0;
    size_t outSize = sizeof(out);

    compress_to_file(f_name, input, strlen((const char*)input), 0);

    fdec = fopen(f_name, "rb");
    ASSERT(fdec != NULL, "failed to open file for reading");

    memset(&params, 0, sizeof(params));
    params.bufferSize = sizeof(out);
    params.jobs = 1;
    params.headerless = 0;

    ASSERT(initDecompressor(&params, fdec, &ctx) == 0, "failed to init decompressor");
    ASSERT(decompress(NULL, out, &inSize, &outSize) != 0,
        "decompress should fail on NULL ctx");

    outSize = params.bufferSize + 1;
    ASSERT(decompress(ctx, out, &inSize, &outSize) != 0,
        "decompress should fail when output buffer exceeds configured size");

    outSize = 1;
    ASSERT(decompress(ctx, NULL, &inSize, &outSize) != 0,
        "decompress should fail on NULL dst");

    outSize = 0;
    inSize = 123;
    ASSERT(decompress(ctx, out, &inSize, &outSize) == 0,
        "decompress should accept zero-sized output");

    ASSERT(disposeDecompressor(&ctx) == 0, "failed to dispose decompressor");
    fclose(fdec);
    remove(f_name);
}

static void test_dispose_decompressor_invalid(void)
{
    printf("TEST: disposeDecompressor invalid params...\n");

    struct dContext* ctx = NULL;

    ASSERT(disposeDecompressor(NULL) != 0,
        "disposeDecompressor should fail on NULL ctx pointer");
    ASSERT(disposeDecompressor(&ctx) != 0,
        "disposeDecompressor should fail on NULL ctx");
}

// Simple decompression of known data
static void test_basic_decompression(void)
{
    printf("TEST: basic decompression...\n");

    const char* input  = "Hello Kanzi! Hello Compression!";
    const size_t in_len = strlen(input);

    // Step 1: Compress over existing data in the destination file.
    const char* f_name = "tmp_comp.bin";
    FILE* fcomp = fopen(f_name, "wb");
    ASSERT(fcomp != NULL, "failed to open file");
    ASSERT(fputc(0, fcomp) != EOF, "failed to seed output file");
    ASSERT(fseek(fcomp, 0, SEEK_SET) == 0, "failed to seek to start of output file");

    struct cData cparams;
    memset(&cparams, 0, sizeof(cparams));

    strcpy(cparams.transform, "LZ");
    strcpy(cparams.entropy,   "ANS0");
    cparams.blockSize  = 1 << 16;
    cparams.jobs       = 1;
    cparams.checksum   = 32;
    cparams.headerless = 0;

    struct cContext* cctx = NULL;
    ASSERT(initCompressor(&cparams, fcomp, &cctx) == 0, "failed to init compressor");

    size_t inSize  = in_len;
    size_t outSize = 0;
    ASSERT(compress(cctx, (const unsigned char*)input, inSize, &outSize) == 0, "failed to compress data");

    size_t flushed = 0;
    ASSERT(disposeCompressor(&cctx, &flushed) == 0, "failed to dispose compressor");

    fclose(fcomp);

    // Step 2: Decompress from temporary file
    FILE* fdec = fopen(f_name, "rb");
    ASSERT(fdec != NULL, "failed to open file for reading");

    struct dData dparams;
    memset(&dparams, 0, sizeof(dparams));

    dparams.bufferSize = 1 << 16;
    dparams.jobs       = 1;
    dparams.headerless = 0;

    struct dContext* dctx = NULL;
    ASSERT(initDecompressor(&dparams, fdec, &dctx) == 0, "failed to init decompressor");

    unsigned char outbuf[1024];
    size_t readComp = 0;
    size_t produced = sizeof(outbuf);

    ASSERT(decompress(dctx, outbuf, &readComp, &produced) == 0, "failed to decompress data");

    // Step 3: Validate output
    ASSERT(produced == in_len, "failed to decompress data: invalid data size");
    ASSERT(memcmp(outbuf, input, in_len) == 0, "failed to decompress data: data differ from original");

    produced = sizeof(outbuf);
    ASSERT(decompress(dctx, outbuf, &readComp, &produced) == 0, "clean EOF should succeed");
    ASSERT(produced == 0, "clean EOF should produce no data");

    ASSERT(disposeDecompressor(&dctx) == 0, "failed to dispose decompressor");

    fclose(fdec);
    remove(f_name);
}

// Decompress much larger data (multi-block)
static void test_large_multi_block(void)
{
    printf("TEST: large multi blocks\n");

    size_t size = 2 * 1024 * 1024; // 2MB
    unsigned char* data = (unsigned char*)malloc(size);
    ASSERT(data != NULL, "failed to allocate buffer memory");

    for (size_t i = 0; i < size; i++)
        data[i] = (unsigned char)(i * 7);

    const char* f_name = "tmp_large_input.bin";
    write_file(f_name, data, size);

    // Compress
    const char* fcomp_name = "tmp_large_comp.bin";
    FILE* fcomp = fopen(fcomp_name, "wb");
    ASSERT(fcomp, "failed to open file for writing");

    struct cData cparams;
    memset(&cparams, 0, sizeof(cparams));

    strcpy(cparams.transform, "LZ");
    strcpy(cparams.entropy,   "FPAQ");
    cparams.blockSize  = 256 * 1024;
    cparams.jobs       = 1;
    cparams.checksum   = 64;
    cparams.headerless = 0;

    struct cContext* cctx = NULL;
    ASSERT(initCompressor(&cparams, fcomp, &cctx) == 0, "failed to init compressor");

    size_t remaining = size;
    unsigned char* p = data;

    while (remaining > 0) {
        size_t chunk = ((remaining > cparams.blockSize) ?
                         cparams.blockSize : remaining);

        size_t inSize  = chunk;
        size_t outSize = 0;
        ASSERT(compress(cctx, p, inSize, &outSize) == 0, "failed to compress data");

        p         += chunk;
        remaining -= chunk;
    }

    size_t flushed = 0;
    ASSERT(disposeCompressor(&cctx, &flushed) == 0, "failed to dispose compressor");

    fclose(fcomp);

    // Decompress
    FILE* fdec = fopen(fcomp_name, "rb");
    ASSERT(fdec, "failed to open file for reading");

    struct dData dparams;
    memset(&dparams, 0, sizeof(dparams));

    dparams.bufferSize = 256 * 1024;
    dparams.jobs       = 1;
    dparams.headerless = 0;

    struct dContext* dctx = NULL;
    ASSERT(initDecompressor(&dparams, fdec, &dctx) == 0, "failed to init decompressor");

    unsigned char* out = (unsigned char*)malloc(size);
    ASSERT(out, "failed to allocate buffer memory");

    size_t totalOut = 0;
    while (1) {
        size_t inBytes  = 0;
        size_t outBytes = dparams.bufferSize;

        int r = decompress(dctx, out + totalOut, &inBytes, &outBytes);

        if (r != 0)
            break; // expected EOF

        if (outBytes == 0)
            break;

        totalOut += outBytes;
    }

    ASSERT(totalOut == size, "failed to decompress: invalid data size");
    ASSERT(memcmp(out, data, size) == 0, "failed to decompress: data differ from original");

    disposeDecompressor(&dctx);
    fclose(fdec);

    remove(f_name);
    remove(fcomp_name);

    free(out);
    free(data);
}

// Headerless mode (v8 current writer + saved v7 backward compatibility)
static void test_headerless(void)
{
    printf("TEST: headerless\n");

    const char* chunk = "HEADERLESS MODE IS ACTIVE - LZ/ANS0 STREAM TEST. ";
    const size_t chunkLen = strlen(chunk);
    const size_t repeats = 16;
    const size_t inSize = chunkLen * repeats;
    unsigned char input[1024];
    ASSERT(inSize <= sizeof(input), "input buffer too small");

    for (size_t i = 0; i < repeats; i++)
        memcpy(input + i * chunkLen, chunk, chunkLen);

    // 1. Current writer (bsVersion 8) round trip
    const char* fcomp_name = "tmp_hl_comp.bin";
    FILE* fcomp = fopen(fcomp_name, "wb");
    ASSERT(fcomp, "failed to open file for writing");

    struct cData cparams;
    memset(&cparams, 0, sizeof(cparams));

    strcpy(cparams.transform, "LZ");
    strcpy(cparams.entropy,   "ANS0");
    cparams.blockSize  = 1 << 15;
    cparams.jobs       = 1;
    cparams.checksum   = 0;
    cparams.headerless = 1;

    struct cContext* cctx = NULL;
    ASSERT(initCompressor(&cparams, fcomp, &cctx) == 0, "failed to init compressor");

    size_t outSize = 0;
    ASSERT(compress(cctx, input, inSize, &outSize) == 0, "failed to compress data");

    size_t flushed = 0;
    ASSERT(disposeCompressor(&cctx, &flushed) == 0, "failed to dispose compressor");

    fclose(fcomp);

    // Decompress current v8 headerless stream with bsVersion = 8
    FILE* fdec = fopen(fcomp_name, "rb");
    ASSERT(fdec, "failed to open file for reading");

    struct dData dparams;
    memset(&dparams, 0, sizeof(dparams));

    dparams.bufferSize   = 1 << 15;
    dparams.jobs         = 1;
    dparams.headerless   = 1;

    strcpy(dparams.transform, "LZ");
    strcpy(dparams.entropy,   "ANS0");
    dparams.blockSize     = 1 << 15;
    dparams.originalSize  = inSize;
    dparams.checksum      = 0;
    dparams.bsVersion     = 8;

    struct dContext* dctx = NULL;
    ASSERT(initDecompressor(&dparams, fdec, &dctx) == 0, "failed to init decompressor");

    unsigned char outbuf[1024];
    size_t inBytes  = 0;
    size_t outBytes = sizeof(outbuf);

    ASSERT(decompress(dctx, outbuf, &inBytes, &outBytes) == 0, "failed to decompress v8 data");
    ASSERT(outBytes == inSize, "failed to decompress v8 data: wrong data size");
    ASSERT(memcmp(outbuf, input, inSize) == 0, "failed to decompress v8 data: data differ from original");

    disposeDecompressor(&dctx);
    fclose(fdec);
    remove(fcomp_name);

    // 2. Saved bsVersion 7 headerless stream (LZ + ANS0) for backward compatibility
    static const unsigned char v7_stream[] = {
        0x3D, 0xE1, 0x2E, 0xB7, 0x26, 0xAA, 0x00, 0x00, 0x00, 0x04, 0x00, 0x00,
        0x00, 0x02, 0x00, 0x00, 0x00, 0x08, 0x54, 0x90, 0x8A, 0x82, 0x88, 0x8A,
        0xA4, 0x98, 0x8A, 0xA6, 0xA6, 0x40, 0x9A, 0x9E, 0x88, 0x8A, 0x40, 0x92,
        0xA6, 0x40, 0x82, 0x86, 0xA8, 0x92, 0xAC, 0x8A, 0x40, 0x5A, 0x40, 0x98,
        0xB4, 0x5E, 0x82, 0x9C, 0xA6, 0x60, 0x40, 0xA6, 0xA8, 0xA4, 0x8A, 0x82,
        0x9A, 0x40, 0xA8, 0x8A, 0xA6, 0xA8, 0x5C, 0x40, 0x1C, 0x98, 0xB4, 0x5E,
        0x82, 0x9C, 0xA6, 0x60, 0x40, 0xA6, 0xA8, 0xA4, 0x8A, 0x82, 0x9A, 0x40,
        0xA8, 0x8A, 0xA6, 0xA8, 0x5C, 0x41, 0xDF, 0xC0, 0x61, 0xFC, 0x03, 0x82,
        0x00
    };

    const char* fv7_name = "tmp_hl_v7.bin";
    write_file(fv7_name, v7_stream, sizeof(v7_stream));

    FILE* fv7 = fopen(fv7_name, "rb");
    ASSERT(fv7, "failed to open v7 file for reading");

    dparams.bsVersion = 7;
    dctx = NULL;
    ASSERT(initDecompressor(&dparams, fv7, &dctx) == 0, "failed to init v7 decompressor");

    memset(outbuf, 0, sizeof(outbuf));
    inBytes  = 0;
    outBytes = sizeof(outbuf);

    ASSERT(decompress(dctx, outbuf, &inBytes, &outBytes) == 0, "failed to decompress v7 data");
    ASSERT(outBytes == inSize, "failed to decompress v7 data: wrong data size");
    ASSERT(memcmp(outbuf, input, inSize) == 0, "failed to decompress v7 data: data differ from original");

    disposeDecompressor(&dctx);
    fclose(fv7);
    remove(fv7_name);
}

int main(void)
{
    // Compressor
    test_init_invalid();
    test_init_dispose();
    test_compress_small();
    test_compress_too_big();
    test_compress_two_blocks();
    test_compress_invalid_calls();
    test_dispose_compressor_invalid();

    // Decompressor
    test_init_decompressor_invalid();
    test_decompress_invalid_calls();
    test_dispose_decompressor_invalid();
    test_basic_decompression();
    test_large_multi_block();
    test_headerless();

    printf("All C API tests passed.\n");
    return 0;
}
