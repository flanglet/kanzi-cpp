/*
Copyright 2011-2026 Frederic Langlet
Licensed under the Apache License, Version 2.0 (the "License");
you may not use this file except in compliance with the License.
you may obtain a copy of the License at

                http://www.apache.org/licenses/LICENSE-2.0

Unless required by applicable law or agreed to in writing, software
distributed under the License is distributed on an "AS IS" BASIS,
WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
See the License for the specific language governing permissions and
limitations under the License.
*/

#include <algorithm>
#include <cstring>
#include <iostream>
#include <time.h>
#include <vector>
#include "../types.hpp"
#include "../util/strings.hpp"
#include "../transform/AliasCodec.hpp"
#include "../transform/BWT.hpp"
#include "../transform/BWTS.hpp"
#include "../transform/EXECodec.hpp"
#include "../transform/FRZRLT.hpp"
#include "../transform/FSDCodec.hpp"
#include "../transform/LZCodec.hpp"
#include "../transform/NullTransform.hpp"
#include "../transform/RLT.hpp"
#include "../transform/ROLZCodec.hpp"
#include "../transform/SBRT.hpp"
#include "../transform/SRT.hpp"
#include "../transform/TextCodec.hpp"
#include "../transform/TransformFactory.hpp"
#include "../transform/UTFCodec.hpp"
#include "../transform/ZRLT.hpp"

using namespace std;
using namespace kanzi;

static const int BS_VERSION = 8;

static void writeInt16LE(kanzi::byte buf[], int value)
{
    buf[0] = kanzi::byte(value);
    buf[1] = kanzi::byte(value >> 8);
}

static void writeInt32LE(kanzi::byte buf[], int value)
{
    buf[0] = kanzi::byte(value);
    buf[1] = kanzi::byte(value >> 8);
    buf[2] = kanzi::byte(value >> 16);
    buf[3] = kanzi::byte(value >> 24);
}

static vector<kanzi::byte> createPEBlock(int arch)
{
    const int size = 8192;
    const int codeStart = 512;
    const int codeLen = 4096;
    const int posPE = 0x80;
    vector<kanzi::byte> data(size, kanzi::byte(0x90));
    data[0] = kanzi::byte('M');
    data[1] = kanzi::byte('Z');
    writeInt32LE(&data[60], posPE);
    data[posPE] = kanzi::byte('P');
    data[posPE + 1] = kanzi::byte('E');
    data[posPE + 2] = kanzi::byte(0);
    data[posPE + 3] = kanzi::byte(0);
    writeInt16LE(&data[posPE + 4], arch);
    writeInt16LE(&data[posPE + 6], 1); // one section
    writeInt16LE(&data[posPE + 20], 224); // PE32 optional header size
    writeInt32LE(&data[posPE + 28], codeLen);
    writeInt32LE(&data[posPE + 44], 0x1000); // BaseOfCode RVA

    // Map BaseOfCode to the code bytes through a valid executable section.
    const int section = posPE + 24 + 224;
    writeInt32LE(&data[section + 8], codeLen); // VirtualSize
    writeInt32LE(&data[section + 12], 0x1000); // VirtualAddress
    writeInt32LE(&data[section + 16], codeLen); // SizeOfRawData
    writeInt32LE(&data[section + 20], codeStart); // PointerToRawData
    writeInt32LE(&data[section + 36], 0x60000020); // Executable code section
    return data;
}

static void setPECodeLength(vector<kanzi::byte>& data, int codeLen)
{
    writeInt32LE(&data[0x80 + 28], codeLen);
}

static vector<kanzi::byte> createELF64Block(int arch)
{
    const int size = 8192;
    const int codeStart = 512;
    const int codeLen = 4096;
    const int posSection = 0x100;
    vector<kanzi::byte> data(size, kanzi::byte(0));
    data[0] = kanzi::byte(0x7F);
    data[1] = kanzi::byte('E');
    data[2] = kanzi::byte('L');
    data[3] = kanzi::byte('F');
    data[4] = kanzi::byte(2);
    data[5] = kanzi::byte(1);
    writeInt16LE(&data[18], arch);
    writeInt16LE(&data[0x3A], 0x40);
    writeInt16LE(&data[0x3C], 1);
    writeInt32LE(&data[0x28], posSection);
    writeInt32LE(&data[posSection + 4], 1);
    writeInt32LE(&data[posSection + 0x18], codeStart);
    writeInt32LE(&data[posSection + 0x20], codeLen);
    return data;
}

static void fillX86Code(vector<kanzi::byte>& data, int codeStart, int codeLen)
{
    const int target = codeStart + codeLen;

    for (int i = codeStart; i + 5 <= codeStart + codeLen; i += 5) {
        data[i] = kanzi::byte(0xE8);
        writeInt32LE(&data[i + 1], target - i);
    }
}

static void fillARM64Code(vector<kanzi::byte>& data, int codeStart, int codeLen)
{
    for (int i = codeStart; i + 4 <= codeStart + codeLen; i += 4)
        writeInt32LE(&data[i], 0x14000000);
}

static void fillX86ExpandedCode(vector<kanzi::byte>& data, int codeStart, int codeLen)
{
    const int target = codeStart + codeLen;

    for (int i = codeStart; i + 8 <= codeStart + codeLen; i += 8) {
        const bool escaped = (((i - codeStart) >> 3) < 24);
        data[i] = kanzi::byte(0xE8);
        writeInt32LE(&data[i + 1], target - i);
        data[i + 5] = escaped ? kanzi::byte(0x9B) : kanzi::byte(0x90);
        data[i + 6] = kanzi::byte(0x90);
        data[i + 7] = kanzi::byte(0x90);
    }
}

static void addX86BoundaryJCC(vector<kanzi::byte>& data, int codeStart, int codeLen)
{
    const int idx = codeStart + codeLen - 5;
    data[idx] = kanzi::byte(0x0F);
    data[idx + 1] = kanzi::byte(0x85);
    data[idx + 2] = kanzi::byte(0);
    data[idx + 3] = kanzi::byte(0);
    data[idx + 4] = kanzi::byte(0);
    data[idx + 5] = kanzi::byte(0);
}

static vector<kanzi::byte> createX86BoundaryBlock()
{
    vector<kanzi::byte> data = createPEBlock(0x014C);
    const int codeStart = 512;
    const int codeLen = 85;
    setPECodeLength(data, codeLen);
    fillX86Code(data, codeStart, 16 * 5);
    addX86BoundaryJCC(data, codeStart, codeLen);
    return data;
}

static int testEXERoundTrip(const string& name, vector<kanzi::byte>& data)
{
    cout << endl
         << "Correctness for " << name << endl;
    Context ctx;
    EXECodec codec(ctx);
    vector<kanzi::byte> encoded(codec.getMaxEncodedLength(int(data.size())), kanzi::byte(0));
    vector<kanzi::byte> decoded(data.size(), kanzi::byte(0));
    SliceArray<kanzi::byte> input(&data[0], int(data.size()), 0);
    SliceArray<kanzi::byte> output(&encoded[0], int(encoded.size()), 0);
    SliceArray<kanzi::byte> reverse(&decoded[0], int(decoded.size()), 0);

    if (codec.forward(input, output, int(data.size())) == false) {
        cout << "Encoding error" << endl;
        return 1;
    }

    const int encodedSize = output._index;
    input._index = 0;
    output._index = 0;

    if (codec.inverse(output, reverse, encodedSize) == false) {
        cout << "Decoding error" << endl;
        return 1;
    }

    if ((reverse._index != int(data.size())) || (memcmp(&data[0], &decoded[0], data.size()) != 0)) {
        cout << "Round-trip mismatch" << endl;
        return 1;
    }

    vector<kanzi::byte> small(encodedSize - 10, kanzi::byte(0));
    SliceArray<kanzi::byte> tooSmall(&small[0], int(small.size()), 0);
    output._index = 0;

    if (codec.inverse(output, tooSmall, encodedSize) != false) {
        cout << "Undersized output buffer should fail" << endl;
        return 1;
    }

    cout << "Identical" << endl;
    return 0;
}

static int testEXECodec()
{
    vector<kanzi::byte> x86 = createPEBlock(0x014C);
    fillX86Code(x86, 512, 4096);

    if (testEXERoundTrip("EXE-X86", x86) != 0)
        return 1;

    vector<kanzi::byte> arm64 = createELF64Block(0x00B7);
    fillARM64Code(arm64, 512, 4096);

    if (testEXERoundTrip("EXE-ARM64", arm64) != 0)
        return 1;

    {
        cout << endl
             << "Correctness for EXE-X86-Expanded" << endl;
        Context ctx;
        EXECodec codec(ctx);
        vector<kanzi::byte> expanded = createPEBlock(0x014C);
        fillX86ExpandedCode(expanded, 512, 4096);
        vector<kanzi::byte> encoded(codec.getMaxEncodedLength(int(expanded.size())), kanzi::byte(0));
        vector<kanzi::byte> decoded(expanded.size(), kanzi::byte(0));
        SliceArray<kanzi::byte> input(&expanded[0], int(expanded.size()), 0);
        SliceArray<kanzi::byte> output(&encoded[0], int(encoded.size()), 0);
        SliceArray<kanzi::byte> reverse(&decoded[0], int(decoded.size()), 0);

        if (codec.forward(input, output, int(expanded.size())) == false) {
            cout << "Encoding error" << endl;
            return 1;
        }

        if (output._index <= int(expanded.size()) + 9) {
            cout << "Expected encoded block expansion beyond header" << endl;
            return 1;
        }

        const int encodedSize = output._index;
        output._index = 0;
        reverse._index = 0;

        if (codec.inverse(output, reverse, encodedSize) == false) {
            cout << "Decoding error" << endl;
            return 1;
        }

        if ((reverse._index != int(expanded.size())) ||
            (memcmp(&expanded[0], &decoded[0], expanded.size()) != 0)) {
            cout << "Round-trip mismatch" << endl;
            return 1;
        }

        cout << "Identical" << endl;
    }

    vector<kanzi::byte> boundary = createX86BoundaryBlock();

    if (testEXERoundTrip("EXE-X86-Boundary-JCC", boundary) != 0)
        return 1;

    {
        cout << endl
             << "Correctness for EXE-X86-Legacy-Boundary-JCC" << endl;
        Context ctx;
        EXECodec codec(ctx);
        vector<kanzi::byte> legacy = createX86BoundaryBlock();
        vector<kanzi::byte> encoded(codec.getMaxEncodedLength(int(legacy.size())), kanzi::byte(0));
        vector<kanzi::byte> decoded(legacy.size(), kanzi::byte(0));
        SliceArray<kanzi::byte> input(&legacy[0], int(legacy.size()), 0);
        SliceArray<kanzi::byte> output(&encoded[0], int(encoded.size()), 0);
        SliceArray<kanzi::byte> reverse(&decoded[0], int(decoded.size()), 0);

        if (codec.forward(input, output, int(legacy.size())) == false) {
            cout << "Encoding error" << endl;
            return 1;
        }

        const int encodedSize = output._index;
        const int codeEnd = LittleEndian::readInt32(&encoded[5]);

        if ((codeEnd >= encodedSize) || (encoded[codeEnd] != kanzi::byte(0x0F))) {
            cout << "Unexpected boundary layout" << endl;
            return 1;
        }

        writeInt32LE(&encoded[5], codeEnd + 1);
        output._index = 0;
        reverse._index = 0;

        if (codec.inverse(output, reverse, encodedSize) == false) {
            cout << "Decoding error" << endl;
            return 1;
        }

        if ((reverse._index != int(legacy.size())) ||
            (memcmp(&legacy[0], &decoded[0], legacy.size()) != 0)) {
            cout << "Round-trip mismatch" << endl;
            return 1;
        }

        cout << "Identical" << endl;
    }

    return 0;
}

static int testTextCodecSelfDescribing()
{
    cout << endl
         << "Correctness for TextCodec bitstream selector" << endl;
    string sample;

    for (int i = 0; i < 64; i++) {
        sample += "The quick brown fox jumps over the lazy dog. ";
        sample += "Text compression works best on repeated natural language content. ";
        sample += "This block verifies that the codec selector is carried in the stream header.\n";
    }

    vector<kanzi::byte> data(sample.size());

    for (size_t i = 0; i < sample.size(); i++)
        data[i] = kanzi::byte(sample[i]);

    const int selectorMask = 0x10;

    for (int encType = 1; encType <= 2; encType++) {
        Context encCtx;
        encCtx.putInt("textcodec", encType);
        encCtx.putInt("bsVersion", 7);
        encCtx.putInt("blockSize", int(data.size()));
        TextCodec encoder(encCtx);
        vector<kanzi::byte> encoded(encoder.getMaxEncodedLength(int(data.size())), kanzi::byte(0));
        SliceArray<kanzi::byte> input(&data[0], int(data.size()), 0);
        SliceArray<kanzi::byte> output(&encoded[0], int(encoded.size()), 0);

        if (encoder.forward(input, output, int(data.size())) == false) {
            cout << "Encoding error for TextCodec" << encType << endl;
            return 1;
        }

        if ((((int(encoded[0]) & selectorMask) != 0) ? 2 : 1) != encType) {
            cout << "Invalid codec selector in TextCodec header" << endl;
            return 1;
        }

        Context decCtx;
        decCtx.putInt("textcodec", encType == 1 ? 2 : 1);
        decCtx.putInt("bsVersion", 7);
        TextCodec decoder(decCtx);
        vector<kanzi::byte> decoded(data.size(), kanzi::byte(0));
        // Keep the physical tail available to transforms that use guarded reads.
        SliceArray<kanzi::byte> encodedInput(&encoded[0], int(encoded.size()), 0);
        SliceArray<kanzi::byte> reverse(&decoded[0], int(decoded.size()), 0);

        if (decoder.inverse(encodedInput, reverse, output._index) == false) {
            cout << "Decoding error for TextCodec" << encType << endl;
            return 1;
        }

        if ((reverse._index != int(data.size())) || (memcmp(&data[0], &decoded[0], data.size()) != 0)) {
            cout << "Round-trip mismatch for TextCodec" << encType << endl;
            return 1;
        }
    }

    // Verify TextCodec2 v8 expanded 2-byte index range (0xC0..0xEF, indices 8255..12350)
    // vs v7 (where 0xE0..0xEF is rejected and indices >= 8255 use 3 bytes).
    {
        string vocab;
        vocab.reserve(1024 * 128);

        // Generate > 18,000 unique 5-letter lowercase words so that even with
        // hash collisions in the 8192/16384-slot map, dynamic dictionary indices
        // cross 8255..11000, then repeat them so TextCodec2 emits word indices
        // in the 0xE0..0xEF 2-byte range under bsVersion 8.
        // Repeat enough times for both versions to clear the 6.25% reduction threshold.
        for (int pass = 0; pass < 2; pass++) {
            for (int w = 0; w < 18000; w++) {
                char word[8];
                int n = w;
                for (int k = 0; k < 5; k++) {
                    word[k] = char('a' + (n % 26));
                    n /= 26;
                }
                word[5] = ((w & 7) == 7) ? '.' : ',';
                word[6] = ((w & 15) == 15) ? '\n' : ' ';
                word[7] = '\0';
                vocab += word;
            }
        }

        const int len = int(vocab.size());
        vector<kanzi::byte> src(len);
        memcpy(&src[0], vocab.data(), size_t(len));

        Context ctx7, ctx8;
        ctx7.putInt("textcodec", 2);
        ctx7.putInt("bsVersion", 7);
        ctx7.putInt("blockSize", 4 * 1024 * 1024);
        ctx8.putInt("textcodec", 2);
        ctx8.putInt("bsVersion", 8);
        ctx8.putInt("blockSize", 4 * 1024 * 1024);

        TextCodec enc7(ctx7), enc8(ctx8);
        vector<kanzi::byte> out7(len, kanzi::byte(0)), out8(len, kanzi::byte(0));
        SliceArray<kanzi::byte> in7(&src[0], len, 0), dst7(&out7[0], len, 0);
        SliceArray<kanzi::byte> in8(&src[0], len, 0), dst8(&out8[0], len, 0);

        if (!enc7.forward(in7, dst7, len) || !enc8.forward(in8, dst8, len)) {
            cout << "TextCodec2 v7/v8 large-vocabulary forward failed" << endl;
            return 1;
        }

        // v8 encodes ranks 8255..12350 in 2 bytes instead of 3, so dst8._index must be smaller.
        if (dst8._index >= dst7._index) {
            cout << "TextCodec2 v8 did not use 2-byte 0xE0..0xEF range (" << dst8._index << " vs " << dst7._index << ")" << endl;
            return 1;
        }

        vector<kanzi::byte> dec7(len, kanzi::byte(0)), dec8(len, kanzi::byte(0));
        SliceArray<kanzi::byte> e7(&out7[0], dst7._index, 0), r7(&dec7[0], len, 0);
        SliceArray<kanzi::byte> e8(&out8[0], dst8._index, 0), r8(&dec8[0], len, 0);

        if (!enc7.inverse(e7, r7, dst7._index) || (r7._index != len) || (memcmp(&dec7[0], &src[0], size_t(len)) != 0)) {
            cout << "TextCodec2 v7 large-vocabulary round-trip failed" << endl;
            return 1;
        }

        if (!enc8.inverse(e8, r8, dst8._index) || (r8._index != len) || (memcmp(&dec8[0], &src[0], size_t(len)) != 0)) {
            cout << "TextCodec2 v8 large-vocabulary round-trip failed" << endl;
            return 1;
        }

        // A v7 decoder must reject a stream containing 0xE0..0xEF 2-byte word indices.
        SliceArray<kanzi::byte> e8As7(&out8[0], dst8._index, 0), r8As7(&dec7[0], len, 0);

        if (enc7.inverse(e8As7, r8As7, dst8._index) != false) {
            cout << "TextCodec2 v7 decoder should reject 0xE0..0xEF word index byte" << endl;
            return 1;
        }
    }

    // Verify TextCodec1 v7 and v8 round-trips across 1-byte, 2-byte, and 3-byte
    // word indices (both exact-case and flipped-case) and all 6 literal escape bytes.
    {
        string vocab;
        vocab.reserve(1024 * 256);

        // Include literal escape tokens (0x0E, 0x0F, 0x1C, 0x1D, 0x1E, 0x1F)
        // interspersed with common words and > 20,000 unique words in both cases.
        const char escChars[6] = { '\x0E', '\x0F', '\x1C', '\x1D', '\x1E', '\x1F' };

        // TextCodec1 needs an extra repetition to offset its longer word indices and clear 6.25%.
        for (int pass = 0; pass < 3; pass++) {
            for (int w = 0; w < 22000; w++) {
                char word[8];
                int n = w;
                for (int k = 0; k < 5; k++) {
                    word[k] = char('a' + (n % 26));
                    n /= 26;
                }
                if ((pass == 1) && ((w & 1) != 0))
                    word[0] = char(word[0] - ('a' - 'A'));

                word[5] = ((w & 31) == 0) ? escChars[(w >> 5) % 6] : ',';
                word[6] = ((w & 15) == 15) ? '\n' : ' ';
                word[7] = '\0';
                vocab += word;
            }
        }

        const int len = int(vocab.size());
        vector<kanzi::byte> src(len);
        memcpy(&src[0], vocab.data(), size_t(len));

        for (int ver = 7; ver <= 8; ver++) {
            Context ctx;
            ctx.putInt("textcodec", 1);
            ctx.putInt("bsVersion", ver);
            ctx.putInt("blockSize", 4 * 1024 * 1024);

            TextCodec codec(ctx);
            vector<kanzi::byte> out(codec.getMaxEncodedLength(len), kanzi::byte(0));
            SliceArray<kanzi::byte> in(&src[0], len, 0), dst(&out[0], int(out.size()), 0);

            if (!codec.forward(in, dst, len)) {
                cout << "TextCodec1 v" << ver << " large-vocabulary forward failed" << endl;
                return 1;
            }

            vector<kanzi::byte> dec(len, kanzi::byte(0));
            SliceArray<kanzi::byte> enc(&out[0], dst._index, 0), rev(&dec[0], len, 0);

            if (!codec.inverse(enc, rev, dst._index) || (rev._index != len) || (memcmp(&dec[0], &src[0], size_t(len)) != 0)) {
                cout << "TextCodec1 v" << ver << " large-vocabulary round-trip failed" << endl;
                return 1;
            }
        }

        // A single pass of unique words has < 6.25% reduction and must be rejected cleanly.
        const int onePassLen = len / 3;

        for (int encType = 1; encType <= 2; encType++) {
            Context ctx;
            ctx.putInt("textcodec", encType);
            ctx.putInt("bsVersion", 8);
            ctx.putInt("blockSize", onePassLen);
            TextCodec codec(ctx);
            vector<kanzi::byte> out(codec.getMaxEncodedLength(onePassLen), kanzi::byte(0));
            SliceArray<kanzi::byte> in(&src[0], onePassLen, 0), dst(&out[0], int(out.size()), 0);

            if (codec.forward(in, dst, onePassLen) != false) {
                cout << "TextCodec" << encType << " should reject block with < 6.25% reduction" << endl;
                return 1;
            }

            if ((in._index != 0) || (dst._index != 0)) {
                cout << "Rejected TextCodec" << encType << " forward moved slice indexes" << endl;
                return 1;
            }
        }
    }

    cout << "Identical" << endl;
    return 0;
}

// Preserve the fixture's slice offsets and expose in-range writes to its own assertions.
static bool malformedTransformRejected(Transform<kanzi::byte>& codec, SliceArray<kanzi::byte>& input,
                                       SliceArray<kanzi::byte>& output, int count)
{
    const int guard = 32;
    const int start = output._index;
    const int end = output._length;
    const vector<kanzi::byte> source(input._array, input._array + input._length);
    vector<kanzi::byte> buffer(end + 2 * guard, kanzi::byte(0xA5));
    kanzi::byte* dst = &buffer[guard];
    memcpy(dst + start, output._array + start, size_t(end - start));
    SliceArray<kanzi::byte> view(dst, end, start);
    const bool accepted = codec.inverse(input, view, count);
    output._index = view._index;
    memcpy(output._array + start, dst + start, size_t(end - start));

    if (memcmp(input._array, &source[0], source.size()) != 0) {
        cout << "Inverse transform modified its input" << endl;
        return false;
    }

    for (int i = -guard; i < end + guard; i++) {
        if (((i < start) || (i >= end)) && (dst[i] != kanzi::byte(0xA5))) {
            cout << "Inverse transform modified output guard at index " << i << endl;
            return false;
        }
    }

    return !accepted;
}

static int testRLTHeader()
{
    // Code 1 always means four bytes and is invalid for a minimum of five.
    for (int version = 7; version <= 9; version++) {
        Context ctx;
        ctx.putInt("bsVersion", version);
        RLT codec(ctx);

        for (int n = 3; n <= 6; n++) {
            kanzi::byte encoded[] = { kanzi::byte(0), kanzi::byte(n), kanzi::byte(65),
                                      kanzi::byte(0), kanzi::byte(1) };
            kanzi::byte decoded[8];
            const int start = (version < 8) ? 1 : 0;
            encoded[start] = kanzi::byte(0);
            SliceArray<kanzi::byte> input(encoded, 5, start);
            SliceArray<kanzi::byte> output(decoded, 8, 0);
            const bool valid = (version < 8) || (n == 4);

            if ((codec.inverse(input, output, 5 - start) != valid) ||
                (valid && ((output._index != 4) || (memcmp(decoded, "AAAA", 4) != 0)))) {
                cout << "Invalid RLT header handling for version " << version << endl;
                return 1;
            }
        }
    }

    // Exercise four-byte runs in both the main loop and the tail.
    const char* names[] = { "", "NONE", "HUFFMAN", "tpaq", "TPAQX" };

    for (int i = 0; i < 5; i++) {
        Context config;
        config.putString("entropy", names[i]);
        RLT encoder(config);
        RLT standalone;
        RLT& codec = (i == 0) ? standalone : encoder;
        kanzi::byte data[32], buf[64], result[32];
        memset(data, 0xFE, sizeof(data));
        memset(data + 4, 0xFD, 24);
        SliceArray<kanzi::byte> in(data, 32, 0);
        SliceArray<kanzi::byte> out(buf, 64, 0);
        const int minimum = (i < 3) ? 4 : 5;

        if (!codec.forward(in, out, 32) || (buf[1] != kanzi::byte(minimum)) ||
            (out._index != ((minimum == 4) ? 11 : 13))) {
            cout << "Unexpected RLT run selection for " << names[i] << endl;
            return 1;
        }

        SliceArray<kanzi::byte> encoded(buf, out._index, 0);
        SliceArray<kanzi::byte> decoded(result, 32, 0);

        if (!standalone.inverse(encoded, decoded, out._index) ||
            (decoded._index != 32) || (memcmp(data, result, 32) != 0))
            return 1;
    }

    // Non-skewed binary blocks (binBytes >= 12.5%, maxFreq < 50%) should select minRun = 4 even for TPAQ.
    {
        Context binCfg;
        binCfg.putString("entropy", "TPAQ");
        RLT binEncoder(binCfg);
        RLT standalone;
        kanzi::byte binData[32], binBuf[64], binOut[32];

        for (int k = 0; k < 8; k++)
            memset(binData + 4 * k, 0x80 + k, 4);

        SliceArray<kanzi::byte> in(binData, 32, 0);
        SliceArray<kanzi::byte> out(binBuf, 64, 0);

        if (!binEncoder.forward(in, out, 32) || (binBuf[1] != kanzi::byte(4)) || (out._index != 26)) {
            cout << "Unexpected RLT binary minRun selection for TPAQ" << endl;
            return 1;
        }

        SliceArray<kanzi::byte> encoded(binBuf, out._index, 0);
        SliceArray<kanzi::byte> decoded(binOut, 32, 0);

        if (!standalone.inverse(encoded, decoded, out._index) ||
            (decoded._index != 32) || (memcmp(binData, binOut, 32) != 0))
            return 1;
    }

    // Even a legacy context must emit the current format.
    Context ctx;
    ctx.putInt("bsVersion", 7);
    ctx.putString("entropy", "TPAQX");
    RLT codec(ctx);
    kanzi::byte src[32], dst[64];
    memset(src, 0xFE, sizeof(src));
    SliceArray<kanzi::byte> input(src, 32, 0);
    SliceArray<kanzi::byte> output(dst, 64, 0);

    if (!codec.forward(input, output, 32) || (output._index != 5) ||
        (dst[1] != kanzi::byte(5)) || (dst[4] != kanzi::byte(29))) {
        cout << "Unexpected RLT minimum or run code" << endl;
        return 1;
    }

    RLT current;
    // Code 2 is the smallest valid run for a minimum of five.
    dst[4] = kanzi::byte(2);
    SliceArray<kanzi::byte> encoded(dst, 5, 0);
    SliceArray<kanzi::byte> restored(src, 32, 0);

    if (!current.inverse(encoded, restored, 5) || (restored._index != 5))
        return 1;

    for (int size = 1; size <= 2; size++) {
        SliceArray<kanzi::byte> truncated(dst, size, 0);
        SliceArray<kanzi::byte> decoded(src, 32, 0);

        if (current.inverse(truncated, decoded, size))
            return 1;
    }

    return 0;
}

static int testZRLTMalformed()
{
    cout << endl
         << "Malformed ZRLT" << endl;
    Context ctx;
    ctx.putInt("bsVersion", BS_VERSION);
    ZRLT codec(ctx);

    {
        kanzi::byte encoded[1] = { kanzi::byte(2) };
        kanzi::byte decoded[5];
        memset(decoded, 0x7E, sizeof(decoded));
        SliceArray<kanzi::byte> input(encoded, 1, 0);
        SliceArray<kanzi::byte> output(decoded, 4, 3);

        if (codec.inverse(input, output, 1) == false) {
            cout << "Valid offset decode failed" << endl;
            return 1;
        }

        if ((output._index != 4) || (decoded[3] != kanzi::byte(1)) ||
            (decoded[4] != kanzi::byte(0x7E))) {
            cout << "Valid offset decode corrupted output" << endl;
            return 1;
        }
    }

    {
        kanzi::byte encoded[2] = { kanzi::byte(2), kanzi::byte(2) };
        kanzi::byte decoded[5];
        memset(decoded, 0x7E, sizeof(decoded));
        SliceArray<kanzi::byte> input(encoded, 2, 0);
        SliceArray<kanzi::byte> output(decoded, 4, 3);

        if (malformedTransformRejected(codec, input, output, 2) == false) {
            cout << "Oversized offset decode should fail" << endl;
            return 1;
        }

        if (decoded[4] != kanzi::byte(0x7E)) {
            cout << "Oversized offset decode wrote past logical output" << endl;
            return 1;
        }
    }

    {
        kanzi::byte encoded[1] = { kanzi::byte(2) };
        kanzi::byte decoded[1] = { kanzi::byte(0) };
        SliceArray<kanzi::byte> input(encoded, 1, 0);
        SliceArray<kanzi::byte> output(decoded, 1, 0);

        if (malformedTransformRejected(codec, input, output, 2) == false) {
            cout << "Oversized encoded length should fail" << endl;
            return 1;
        }
    }

    {
        kanzi::byte encoded[1] = { kanzi::byte(0xFF) };
        kanzi::byte decoded[1] = { kanzi::byte(0x7E) };
        SliceArray<kanzi::byte> input(encoded, 1, 0);
        SliceArray<kanzi::byte> output(decoded, 1, 0);

        if (malformedTransformRejected(codec, input, output, 1) == false) {
            cout << "Truncated escape should fail" << endl;
            return 1;
        }

        if (decoded[0] != kanzi::byte(0x7E)) {
            cout << "Truncated escape wrote output" << endl;
            return 1;
        }
    }

    {
        kanzi::byte encoded[1] = { kanzi::byte(0) };
        kanzi::byte decoded[1] = { kanzi::byte(0x7E) };
        SliceArray<kanzi::byte> input(encoded, 1, 0);
        SliceArray<kanzi::byte> output(decoded, 0, 0);

        if (malformedTransformRejected(codec, input, output, 1) == false) {
            cout << "Oversized zero run should fail" << endl;
            return 1;
        }

        if (decoded[0] != kanzi::byte(0x7E)) {
            cout << "Oversized zero run wrote output" << endl;
            return 1;
        }
    }

    {
        kanzi::byte src[1] = { kanzi::byte(0xFE) };
        kanzi::byte encoded[2] = { kanzi::byte(0x7E), kanzi::byte(0x7E) };
        SliceArray<kanzi::byte> input(src, 1, 0);
        SliceArray<kanzi::byte> output(encoded, 1, 0);

        if (codec.forward(input, output, 1) != false) {
            cout << "Short escaped forward should fail" << endl;
            return 1;
        }

        if ((output._index != 0) || (encoded[1] != kanzi::byte(0x7E))) {
            cout << "Short escaped forward wrote past logical output" << endl;
            return 1;
        }
    }

    {
        kanzi::byte src[1] = { kanzi::byte(0) };
        kanzi::byte encoded[1] = { kanzi::byte(0x7E) };
        SliceArray<kanzi::byte> input(src, 1, 0);
        SliceArray<kanzi::byte> output(encoded, 1, 0);

        if (codec.forward(input, output, 1) == false) {
            cout << "Short zero run forward failed" << endl;
            return 1;
        }

        if ((output._index != 1) || (encoded[0] != kanzi::byte(0))) {
            cout << "Short zero run forward corrupted output" << endl;
            return 1;
        }
    }

    cout << "Malformed ZRLT tests passed" << endl;
    return 0;
}

static int testFRZRLTMalformed()
{
    cout << endl
         << "Malformed FRZRLT" << endl;
    Context ctx;
    ctx.putInt("bsVersion", BS_VERSION);
    FRZRLT codec(ctx);

    {
        kanzi::byte encoded[1] = { kanzi::byte(2) };
        kanzi::byte decoded[5];
        memset(decoded, 0x7E, sizeof(decoded));
        SliceArray<kanzi::byte> input(encoded, 1, 0);
        SliceArray<kanzi::byte> output(decoded, 4, 3);

        if (codec.inverse(input, output, 1) == false) {
            cout << "Valid offset FRZRLT decode failed" << endl;
            return 1;
        }

        if ((output._index != 4) || (decoded[3] != kanzi::byte(1)) ||
            (decoded[4] != kanzi::byte(0x7E))) {
            cout << "Valid offset FRZRLT decode corrupted output" << endl;
            return 1;
        }
    }

    {
        kanzi::byte encoded[2] = { kanzi::byte(2), kanzi::byte(2) };
        kanzi::byte decoded[5];
        memset(decoded, 0x7E, sizeof(decoded));
        SliceArray<kanzi::byte> input(encoded, 2, 0);
        SliceArray<kanzi::byte> output(decoded, 4, 3);

        if (malformedTransformRejected(codec, input, output, 2) == false) {
            cout << "Oversized offset FRZRLT decode should fail" << endl;
            return 1;
        }

        if (decoded[4] != kanzi::byte(0x7E)) {
            cout << "Oversized offset FRZRLT decode wrote past logical output" << endl;
            return 1;
        }
    }

    {
        kanzi::byte encoded[1] = { kanzi::byte(0xFF) };
        kanzi::byte decoded[1] = { kanzi::byte(0x7E) };
        SliceArray<kanzi::byte> input(encoded, 1, 0);
        SliceArray<kanzi::byte> output(decoded, 1, 0);

        if (malformedTransformRejected(codec, input, output, 1) == false) {
            cout << "Truncated escape FRZRLT should fail" << endl;
            return 1;
        }

        if (decoded[0] != kanzi::byte(0x7E)) {
            cout << "Truncated escape FRZRLT wrote output" << endl;
            return 1;
        }
    }

    {
        kanzi::byte encoded[2] = { kanzi::byte(0xFF), kanzi::byte(2) };
        kanzi::byte decoded[1] = { kanzi::byte(0x7E) };
        SliceArray<kanzi::byte> input(encoded, 2, 0);
        SliceArray<kanzi::byte> output(decoded, 1, 0);

        if (malformedTransformRejected(codec, input, output, 2) == false) {
            cout << "Out-of-range escape FRZRLT should fail" << endl;
            return 1;
        }

        if (decoded[0] != kanzi::byte(0x7E)) {
            cout << "Out-of-range escape FRZRLT wrote output" << endl;
            return 1;
        }
    }

    {
        kanzi::byte encoded[1] = { kanzi::byte(0) };
        kanzi::byte decoded[1] = { kanzi::byte(0x7E) };
        SliceArray<kanzi::byte> input(encoded, 1, 0);
        SliceArray<kanzi::byte> output(decoded, 0, 0);

        if (malformedTransformRejected(codec, input, output, 1) == false) {
            cout << "Oversized zero run FRZRLT should fail" << endl;
            return 1;
        }

        if (decoded[0] != kanzi::byte(0x7E)) {
            cout << "Oversized zero run FRZRLT wrote output" << endl;
            return 1;
        }
    }

    {
        kanzi::byte src[1] = { kanzi::byte(0xFE) };
        kanzi::byte encoded[2] = { kanzi::byte(0x7E), kanzi::byte(0x7E) };
        SliceArray<kanzi::byte> input(src, 1, 0);
        SliceArray<kanzi::byte> output(encoded, 1, 0);

        if (codec.forward(input, output, 1) != false) {
            cout << "Short escaped FRZRLT forward should fail" << endl;
            return 1;
        }

        if ((output._index != 0) || (encoded[1] != kanzi::byte(0x7E))) {
            cout << "Short escaped FRZRLT forward wrote past logical output" << endl;
            return 1;
        }
    }

    cout << "Malformed FRZRLT tests passed" << endl;
    return 0;
}

static int testSRTMalformed()
{
    cout << endl
         << "Malformed SRT" << endl;
    SRT codec;

    // The header declares 1025 bytes while the data area contains 1024.
    // This used to make SRT::inverse read one byte past the data area.
    const int headerSize = 257;
    const int dataSize = 1024;
    vector<kanzi::byte> encoded(headerSize + dataSize, kanzi::byte(0));
    encoded[0] = kanzi::byte(0xFF); // frequency[0] = 1023
    encoded[1] = kanzi::byte(0x07);
    encoded[2] = kanzi::byte(2);    // frequency[1] = 2
    encoded[headerSize + 1] = kanzi::byte(1);
    encoded[headerSize + dataSize - 1] = kanzi::byte(1);

    vector<kanzi::byte> decoded(dataSize, kanzi::byte(0x7E));
    SliceArray<kanzi::byte> input(&encoded[0], int(encoded.size()), 0);
    SliceArray<kanzi::byte> output(&decoded[0], int(decoded.size()), 0);

    if (malformedTransformRejected(codec, input, output, int(encoded.size())) == false) {
        cout << "Inconsistent frequency table should fail" << endl;
        return 1;
    }

    for (size_t i = 0; i < decoded.size(); i++) {
        if (decoded[i] != kanzi::byte(0x7E)) {
            cout << "Malformed SRT input wrote output" << endl;
            return 1;
        }
    }

    if ((input._index != 0) || (output._index != 0)) {
        cout << "Malformed SRT input moved slice indexes" << endl;
        return 1;
    }

    // Valid single-symbol block with one byte too little remaining output space.
    fill(encoded.begin(), encoded.end(), kanzi::byte(0));
    encoded[0] = kanzi::byte(0x80); // frequency[0] = 1024
    encoded[1] = kanzi::byte(0x08);
    output._index = 1;

    if (malformedTransformRejected(codec, input, output, int(encoded.size())) == false) {
        cout << "SRT should reject insufficient output space" << endl;
        return 1;
    }

    if ((input._index != 0) || (output._index != 1)) {
        cout << "Insufficient SRT output space moved slice indexes" << endl;
        return 1;
    }

    for (size_t i = 0; i < decoded.size(); i++) {
        if (decoded[i] != kanzi::byte(0x7E)) {
            cout << "Insufficient SRT output space modified the destination" << endl;
            return 1;
        }
    }

    cout << "Malformed SRT tests passed" << endl;
    return 0;
}

static int testROLZXMalformed()
{
    cout << endl
         << "Malformed ROLZX" << endl;
    kanzi::byte encoded[13] = {
        kanzi::byte(0x00), kanzi::byte(0x00), kanzi::byte(0x02), kanzi::byte(0x00),
        kanzi::byte(0x00), kanzi::byte(0x00), kanzi::byte(0x7F), kanzi::byte(0xB1),
        kanzi::byte(0x47), kanzi::byte(0x07), kanzi::byte(0x91), kanzi::byte(0x2F),
        kanzi::byte(0xBF)
    };
    kanzi::byte decoded[512];
    memset(decoded, 0x7E, sizeof(decoded));
    Context ctx;
    ctx.putString("transform", "ROLZX");
    ROLZCodec codec(ctx);
    SliceArray<kanzi::byte> input(encoded, int(sizeof(encoded)), 0);
    SliceArray<kanzi::byte> output(decoded, int(sizeof(decoded)), 0);

    if (malformedTransformRejected(codec, input, output, int(sizeof(encoded))) == false) {
        cout << "Truncated ROLZX stream should fail" << endl;
        return 1;
    }

    // Regression: when ROLZ forward aborts on an incompressible block whose
    // match-finder step-ahead cursor (srcIdx += 1 + (srcInc >> 6)) lands on
    // count (e.g. count == 653, where sizeChunk == 649 and srcIdx steps from
    // 648 to 653), forward() must still return false instead of reporting a
    // 5-byte header as a valid compressed block.
    {
        vector<kanzi::byte> raw(700);
        uint32 s = 0x12345678u;

        for (size_t i = 0; i < raw.size(); i++) {
            s = s * 1664525u + 1013904223u;
            raw[i] = kanzi::byte(s >> 24);
        }

        Context rolzCtx;
        rolzCtx.putString("transform", "ROLZ");
        ROLZCodec rolz(rolzCtx);

        for (int len = 648; len <= 660; len++) {
            vector<kanzi::byte> dstBuf(size_t(rolz.getMaxEncodedLength(len)));
            SliceArray<kanzi::byte> in(&raw[0], len, 0);
            SliceArray<kanzi::byte> out(&dstBuf[0], int(dstBuf.size()), 0);

            if (rolz.forward(in, out, len) != false) {
                cout << "Incompressible ROLZ block (length " << len << ") should fail" << endl;
                return 1;
            }
        }
    }

    cout << "Malformed ROLZX tests passed" << endl;
    return 0;
}

static int testTransformCapacityValidation()
{
    cout << endl
         << "Transform capacity validation" << endl;

    Context ctx;
    ctx.putInt("bsVersion", BS_VERSION);
    kanzi::byte src[2] = { kanzi::byte(1), kanzi::byte(2) };
    kanzi::byte dst[2] = { kanzi::byte(0x7E), kanzi::byte(0x7E) };

    {
        BWT tf;
        SliceArray<kanzi::byte> input(src, 1, 0);
        SliceArray<kanzi::byte> output(dst, 2, 0);

        if (tf.forward(input, output, 2) != false) {
            cout << "BWT should reject oversized input count" << endl;
            return 1;
        }
    }

    {
        BWTS tf;
        SliceArray<kanzi::byte> input(src, 2, 0);
        SliceArray<kanzi::byte> output(dst, 0, 0);

        if (tf.forward(input, output, 1) != false) {
            cout << "BWTS should reject oversized output count" << endl;
            return 1;
        }
    }

    {
        SBRT tf(SBRT::MODE_RANK, ctx);
        SliceArray<kanzi::byte> input(src, 2, 1);
        SliceArray<kanzi::byte> output(dst, 2, 0);

        if (tf.forward(input, output, 2) != false) {
            cout << "SBRT should reject oversized remaining input count" << endl;
            return 1;
        }
    }

    {
        SRT tf;
        kanzi::byte srtSrc[32];
        kanzi::byte srtDst[2048];
        memset(srtSrc, 0, sizeof(srtSrc));
        SliceArray<kanzi::byte> input(srtSrc, 32, 16);
        SliceArray<kanzi::byte> output(srtDst, int(sizeof(srtDst)), 0);

        if ((tf.forward(input, output, 32) != false) || (input._index != 16) || (output._index != 0)) {
            cout << "SRT should reject oversized remaining input count" << endl;
            return 1;
        }
    }

    {
        RLT tf;
        kanzi::byte rltSrc[32];
        kanzi::byte rltDst[128];
        memset(rltSrc, 0, sizeof(rltSrc));
        SliceArray<kanzi::byte> input(rltSrc, 32, 16);
        SliceArray<kanzi::byte> output(rltDst, int(sizeof(rltDst)), 0);

        if ((tf.forward(input, output, 32) != false) || (input._index != 16) || (output._index != 0)) {
            cout << "RLT should reject oversized remaining input count" << endl;
            return 1;
        }
    }

    {
        Context aliasCtx(ctx);
        AliasCodec tf(aliasCtx);
        kanzi::byte aliasSrc[1024];
        kanzi::byte aliasDst[2048];
        memset(aliasSrc, 0, sizeof(aliasSrc));
        SliceArray<kanzi::byte> input(aliasSrc, 1024, 1);
        SliceArray<kanzi::byte> output(aliasDst, int(sizeof(aliasDst)), 0);

        if ((tf.forward(input, output, 1024) != false) || (input._index != 1) || (output._index != 0)) {
            cout << "AliasCodec should reject oversized remaining input count" << endl;
            return 1;
        }
    }

    {
        EXECodec tf;
        kanzi::byte exeSrc[16];
        kanzi::byte exeDst[128];
        memset(exeSrc, 0, sizeof(exeSrc));
        SliceArray<kanzi::byte> input(exeSrc, 16, 1);
        SliceArray<kanzi::byte> output(exeDst, int(sizeof(exeDst)), 0);

        if ((tf.forward(input, output, 16) != false) || (input._index != 1) || (output._index != 0)) {
            cout << "EXECodec should reject oversized remaining input count" << endl;
            return 1;
        }
    }

    {
        ROLZCodec tf;
        kanzi::byte rolzSrc[16];
        kanzi::byte rolzDst[128];
        memset(rolzSrc, 0, sizeof(rolzSrc));
        SliceArray<kanzi::byte> input(rolzSrc, 16, 1);
        SliceArray<kanzi::byte> output(rolzDst, int(sizeof(rolzDst)), 0);

        if ((tf.forward(input, output, 16) != false) || (input._index != 1) || (output._index != 0)) {
            cout << "ROLZCodec should reject oversized remaining input count" << endl;
            return 1;
        }
    }

    {
        BWT tf;
        SliceArray<kanzi::byte> input(src, 1, 0);
        SliceArray<kanzi::byte> output(dst, 2, 0);

        if (tf.inverse(input, output, 2) != false) {
            cout << "BWT inverse should reject oversized input count" << endl;
            return 1;
        }
    }

    {
        BWTS tf;
        SliceArray<kanzi::byte> input(src, 2, 0);
        SliceArray<kanzi::byte> output(dst, 1, 0);

        if (tf.inverse(input, output, 2) != false) {
            cout << "BWTS inverse should reject oversized output count" << endl;
            return 1;
        }
    }

    {
        SBRT tf(SBRT::MODE_RANK, ctx);
        SliceArray<kanzi::byte> input(src, 2, 0);
        SliceArray<kanzi::byte> output(dst, 2, 0);
        const int savedIIdx = input._index;
        const int savedOIdx = output._index;

        if (tf.inverse(input, output, -1) != false) {
            cout << "SBRT inverse should reject negative counts" << endl;
            return 1;
        }

        if ((input._index != savedIIdx) || (output._index != savedOIdx)) {
            cout << "SBRT inverse negative count should not move indexes" << endl;
            return 1;
        }
    }

    {
        LZPCodec tf;
        kanzi::byte lzSrc[128];
        kanzi::byte lzDst[145];

        for (int i = 0; i < 128; i++)
            lzSrc[i] = kanzi::byte(i);

        memset(lzDst, 0x7E, sizeof(lzDst));
        SliceArray<kanzi::byte> input(lzSrc, 128, 0);
        SliceArray<kanzi::byte> output(lzDst, 144, 1);
        const int savedIIdx = input._index;
        const int savedOIdx = output._index;

        if (tf.forward(input, output, 128) != false) {
            cout << "LZP forward should reject insufficient remaining output" << endl;
            return 1;
        }

        if ((input._index != savedIIdx) || (output._index != savedOIdx)) {
            cout << "LZP forward output capacity failure moved indexes" << endl;
            return 1;
        }
    }

    {
        LZPCodec tf;
        kanzi::byte lzSrc[128];
        kanzi::byte lzDst[144];

        for (int i = 0; i < 128; i++)
            lzSrc[i] = kanzi::byte(i);

        SliceArray<kanzi::byte> input(lzSrc, 128, 1);
        SliceArray<kanzi::byte> output(lzDst, 144, 0);
        const int savedIIdx = input._index;
        const int savedOIdx = output._index;

        if (tf.forward(input, output, 128) != false) {
            cout << "LZP forward should reject oversized remaining input count" << endl;
            return 1;
        }

        if ((input._index != savedIIdx) || (output._index != savedOIdx)) {
            cout << "LZP forward input capacity failure moved indexes" << endl;
            return 1;
        }
    }

    {
        LZXCodec<false> tf;
        kanzi::byte lzSrc[128];
        kanzi::byte lzEncoded[256];
        // LZX inverse uses a 16-byte copy and requires trailing destination padding.
        kanzi::byte lzDecoded[128 + 16];

        for (int i = 0; i < 128; i++)
            lzSrc[i] = kanzi::byte(i & 3);

        memset(lzEncoded, 0, sizeof(lzEncoded));
        memset(lzDecoded, 0x7E, sizeof(lzDecoded));
        SliceArray<kanzi::byte> input(lzSrc, 128, 0);
        SliceArray<kanzi::byte> encoded(lzEncoded, int(sizeof(lzEncoded)), 0);

        if (tf.forward(input, encoded, 128) == false) {
            cout << "LZX setup encoding failed" << endl;
            return 1;
        }

        const int encodedSize = encoded._index;
        SliceArray<kanzi::byte> exactInput(lzEncoded, encodedSize, 0);
        SliceArray<kanzi::byte> output(lzDecoded, int(sizeof(lzDecoded)), 0);

        if (tf.inverse(exactInput, output, encodedSize) != false) {
            cout << "LZX should reject input without the read-length guard" << endl;
            return 1;
        }

        if ((exactInput._index != 0) || (output._index != 0)) {
            cout << "LZX guard failure moved slice indexes" << endl;
            return 1;
        }

        SliceArray<kanzi::byte> paddedInput(lzEncoded, int(sizeof(lzEncoded)), 0);

        if (tf.inverse(paddedInput, output, encodedSize) == false) {
            cout << "LZX should accept input with the read-length guard" << endl;
            return 1;
        }
    }

    cout << "Transform capacity validation passed" << endl;
    return 0;
}

static int testLZPX()
{
    LZPXCodec codec;
    uint32 seed = 1;
    const int sizes[] = { 128, 1024, 65535, 65536, 65537, 131073 };

    for (int mode = 0; mode < 4; mode++) {
        for (int k = 0; k < 6; k++) {
            const int size = sizes[k];
            vector<kanzi::byte> src(size + 7);
            vector<kanzi::byte> enc(size + 9);
            vector<kanzi::byte> dec(size + 6, kanzi::byte(0xA5));

            for (int i = 0; i < size; i++) {
                seed = seed * 1664525 + 1013904223;
                src[i + 7] = kanzi::byte((mode == 0) ? 7 : (mode == 1) ? i % 13 :
                    (mode == 2) ? (seed >> 24) : (seed >> 24) & 3);
            }

            SliceArray<kanzi::byte> input(&src[0], size + 7, 7);
            SliceArray<kanzi::byte> output(&enc[0], size + 9, 9);

            if (codec.forward(input, output, size) == false) {
                if ((input._index != 7) || (output._index != 9) || ((mode < 2) && (size >= 1024)))
                    return 1;

                continue;
            }

            const int length = output._index - 9;
            SliceArray<kanzi::byte> encoded(&enc[0], output._index, 9);
            SliceArray<kanzi::byte> decoded(&dec[0], size + 5, 5);

            if ((codec.inverse(encoded, decoded, length) == false) ||
                (encoded._index != output._index) || (decoded._index != size + 5) ||
                (memcmp(&src[7], &dec[5], size) != 0) ||
                (dec[4] != kanzi::byte(0xA5)) || (dec[size + 5] != kanzi::byte(0xA5)))
                return 1;

            encoded._index = 9;
            decoded._index = 5;

            if (codec.inverse(encoded, decoded, length - 1) ||
                (encoded._index != 9) || (decoded._index != 5))
                return 1;

            decoded._length--;

            if (codec.inverse(encoded, decoded, length))
                return 1;
        }
    }

    // A non-default minimum length: five literals followed by a length-4
    // overlapping match. Absent byte 0 is EOB and absent byte 1 is length 4.
    kanzi::byte encoded[40] = { kanzi::byte(2) };
    encoded[13] = kanzi::byte(2); // Literal 'a' (97)

    for (int i = 33; i < 38; i++)
        encoded[i] = kanzi::byte('a');

    encoded[38] = kanzi::byte(1);
    kanzi::byte decoded[9];
    SliceArray<kanzi::byte> input(encoded, 40);
    SliceArray<kanzi::byte> output(decoded, 9);

    if ((codec.inverse(input, output, 40) == false) || (output._index != 9))
        return 1;

    for (int i = 0; i < 9; i++) {
        if (decoded[i] != kanzi::byte('a'))
            return 1;
    }

    // A match cannot precede the four bytes needed to seed its hash context.
    kanzi::byte earlyMatch[37] = { kanzi::byte(0) };
    earlyMatch[33] = kanzi::byte(1);
    kanzi::byte earlyMatchOutput[8];
    SliceArray<kanzi::byte> badInput(earlyMatch, 37);
    SliceArray<kanzi::byte> badOutput(earlyMatchOutput, 8);

    const bool earlyMatchResult = codec.inverse(badInput, badOutput, 37);

    if (earlyMatchResult || (badInput._index != 0) || (badOutput._index != 0)) {
        cout << "LZPX early match validation failed: result=" << earlyMatchResult
             << ", input index=" << badInput._index << ", output index=" << badOutput._index << endl;
        return 1;
    }

    cout << "LZPX tests passed" << endl;
    return 0;
}


static int testLZPMalformed()
{
    cout << endl
         << "Malformed LZP" << endl;

    for (int version = 7; version <= 8; version++) {
        Context ctx;
        ctx.putInt("bsVersion", version);
        LZPCodec codec(ctx);
        const int headerSize = (version >= 8) ? 1 : 0;

        {
            // Repeat the initial context once so the final marker is a match token.
            kanzi::byte encoded[7] = { kanzi::byte(0) };
            encoded[headerSize + 4] = kanzi::byte(0);
            encoded[headerSize + 5] = kanzi::byte(0xFC);
            const int encodedLen = headerSize + 6;
            kanzi::byte decoded[128 + 15];
            memset(decoded, 0x7E, sizeof(decoded));
            SliceArray<kanzi::byte> input(encoded, encodedLen, 0);
            SliceArray<kanzi::byte> output(decoded, int(sizeof(decoded)), 0);

            if (malformedTransformRejected(codec, input, output, encodedLen) == false) {
                cout << "Truncated LZP token should fail for bsVersion " << version << endl;
                return 1;
            }

            if ((input._index != 0) || (output._index != 0)) {
                cout << "Truncated LZP token moved slice indexes for bsVersion " << version << endl;
                return 1;
            }
        }

        {
            kanzi::byte encoded[4] = {
                kanzi::byte(0), kanzi::byte(0), kanzi::byte(0), kanzi::byte(0)
            };
            kanzi::byte decoded[3 + 15];
            memset(decoded, 0x7E, sizeof(decoded));
            SliceArray<kanzi::byte> input(encoded, 4, 0);
            SliceArray<kanzi::byte> output(decoded, int(sizeof(decoded)), 0);

            if (malformedTransformRejected(codec, input, output, 4) == false) {
                cout << "Short LZP output should fail for bsVersion " << version << endl;
                return 1;
            }

            if ((input._index != 0) || (output._index != 0) ||
                (decoded[0] != kanzi::byte(0x7E)) ||
                (decoded[1] != kanzi::byte(0x7E)) ||
                (decoded[2] != kanzi::byte(0x7E))) {
                cout << "Short LZP output was modified for bsVersion " << version << endl;
                return 1;
            }
        }

        {
            kanzi::byte encoded[5] = {
                kanzi::byte(1), kanzi::byte(2), kanzi::byte(3),
                kanzi::byte(4), kanzi::byte(5)
            };
            kanzi::byte decoded[4 + 15];
            memset(decoded, 0x7E, sizeof(decoded));
            SliceArray<kanzi::byte> input(encoded, 5, 0);
            SliceArray<kanzi::byte> output(decoded, int(sizeof(decoded)), 0);

            if (malformedTransformRejected(codec, input, output, 5) == false) {
                cout << "LZP literal output overflow should fail for bsVersion " << version << endl;
                return 1;
            }

            if ((input._index != 0) || (output._index != 0) ||
                (decoded[0] != kanzi::byte(0x7E)) ||
                (decoded[1] != kanzi::byte(0x7E)) ||
                (decoded[2] != kanzi::byte(0x7E)) ||
                (decoded[3] != kanzi::byte(0x7E)) ||
                (decoded[4] != kanzi::byte(0x7E))) {
                cout << "LZP literal output overflow modified output for bsVersion " << version << endl;
                return 1;
            }
        }
    }

    cout << "Malformed LZP tests passed" << endl;
    return 0;
}

static int testUTFMalformed()
{
    cout << endl
         << "Malformed UTF" << endl;

    // One-byte symbols are logically advanced by one byte, but the decoder
    // copies four bytes from every packed symbol. The fifth alias below is
    // at the end of the logical output buffer and must be rejected before
    // the four-byte copy.
    kanzi::byte encoded[16] = {
        kanzi::byte(0), kanzi::byte(0), kanzi::byte(0), kanzi::byte(1),
        kanzi::byte(0), kanzi::byte(0), kanzi::byte(0x41),
        kanzi::byte(0), kanzi::byte(0), kanzi::byte(0), kanzi::byte(0), kanzi::byte(0),
        kanzi::byte(0), kanzi::byte(0), kanzi::byte(0), kanzi::byte(0)
    };
    kanzi::byte decoded[9];
    memset(decoded, 0x7E, sizeof(decoded));
    SliceArray<kanzi::byte> input(encoded, 16, 0);
    SliceArray<kanzi::byte> output(decoded, 5, 0);
    UTFCodec codec;

    if (malformedTransformRejected(codec, input, output, 16) == false) {
        cout << "UTF output overflow should fail" << endl;
        return 1;
    }

    for (int i = 5; i < int(sizeof(decoded)); i++) {
        if (decoded[i] != kanzi::byte(0x7E)) {
            cout << "UTF output overflow modified the canary" << endl;
            return 1;
        }
    }

    cout << "Malformed UTF tests passed" << endl;
    return 0;
}

static int testUTFCornerCases()
{
    cout << endl
         << "UTF corner cases" << endl;

    // 1. Exact destination capacity (dstCap == origCount) for n <= 128 and n > 128 across all adjust values.
    const int counts[2] = { 1024, 4096 };
    const int uniq[2] = { 20, 220 };

    for (int mode = 0; mode < 2; mode++) {
        for (int delta = 0; delta < 4; delta++) {
            const int origLen = counts[mode] + delta;
            vector<kanzi::byte> orig(size_t(origLen), kanzi::byte('A'));
            int pos = 0;
            int idx = 0;

            while (pos + 3 <= origLen - 16) {
                const uint32 cp = uint32(0x4E00 + (idx % uniq[mode]));
                orig[size_t(pos++)] = kanzi::byte(0xE0 | (cp >> 12));
                orig[size_t(pos++)] = kanzi::byte(0x80 | ((cp >> 6) & 0x3F));
                orig[size_t(pos++)] = kanzi::byte(0x80 | (cp & 0x3F));
                idx++;
            }

            UTFCodec enc;
            vector<kanzi::byte> comp(size_t(enc.getMaxEncodedLength(origLen)));
            SliceArray<kanzi::byte> inSlice(&orig[0], origLen, 0);
            SliceArray<kanzi::byte> compSlice(&comp[0], int(comp.size()), 0);

            if (enc.forward(inSlice, compSlice, origLen) == false) {
                cout << "UTF exact-capacity setup forward failed (mode=" << mode << ", delta=" << delta << ")" << endl;
                return 1;
            }

            const int compLen = compSlice._index;
            vector<kanzi::byte> decoded(size_t(origLen + 8), kanzi::byte(0x5A));
            SliceArray<kanzi::byte> decIn(&comp[0], compLen, 0);
            SliceArray<kanzi::byte> decOut(&decoded[0], origLen, 0);
            UTFCodec dec;

            if (dec.inverse(decIn, decOut, compLen) == false) {
                cout << "UTF inverse failed on exact-capacity output (mode=" << mode << ", delta=" << delta << ")" << endl;
                return 1;
            }

            if ((decOut._index != origLen) || (memcmp(&decoded[0], &orig[0], size_t(origLen)) != 0)) {
                cout << "UTF exact-capacity roundtrip mismatch (mode=" << mode << ", delta=" << delta << ")" << endl;
                return 1;
            }

            for (int k = origLen; k < origLen + 8; k++) {
                if (decoded[size_t(k)] != kanzi::byte(0x5A)) {
                    cout << "UTF exact-capacity inverse wrote past dstCap" << endl;
                    return 1;
                }
            }
        }
    }

    // 2. Large dictionary case (3*n + 2-byte aliases): must not overflow getMaxEncodedLength().
    {
        const int srcLen = 100000;
        vector<kanzi::byte> src(size_t(srcLen), kanzi::byte('A'));
        int pos = 9996;

        for (int s = 0; s < 15000; s++) {
            const uint32 cp = uint32(0x1000 + s);
            const kanzi::byte b0 = kanzi::byte(0xE0 | (cp >> 12));
            const kanzi::byte b1 = kanzi::byte(0x80 | ((cp >> 6) & 0x3F));
            const kanzi::byte b2 = kanzi::byte(0x80 | (cp & 0x3F));

            for (int rep = 0; rep < 2; rep++) {
                src[size_t(pos++)] = b0;
                src[size_t(pos++)] = b1;
                src[size_t(pos++)] = b2;
            }
        }

        UTFCodec codec;
        const int maxLen = codec.getMaxEncodedLength(srcLen);
        vector<kanzi::byte> dst(size_t(maxLen + 64), kanzi::byte(0x7E));
        SliceArray<kanzi::byte> inSlice(&src[0], srcLen, 0);
        SliceArray<kanzi::byte> outSlice(&dst[0], maxLen, 0);

        if (codec.forward(inSlice, outSlice, srcLen) != false) {
            cout << "UTF large-dictionary incompressible input should return false" << endl;
            return 1;
        }

        for (int k = maxLen; k < maxLen + 64; k++) {
            if (dst[size_t(k)] != kanzi::byte(0x7E)) {
                cout << "UTF forward overflowed getMaxEncodedLength()" << endl;
                return 1;
            }
        }
    }

    // 3. Invalid UTF-8 rejected in pack() must not poison Context dataType.
    {
        const int srcLen = 1024;
        vector<kanzi::byte> src(size_t(srcLen), kanzi::byte('A'));
        int pos = 0;

        for (int k = 0; k < 200; k++) {
            src[size_t(pos++)] = kanzi::byte(0xE4);
            src[size_t(pos++)] = kanzi::byte(0xB8);
            src[size_t(pos++)] = kanzi::byte(0x80);
        }

        src[size_t(pos++)] = kanzi::byte('A');
        src[size_t(pos++)] = kanzi::byte(0x80); // stray continuation after ASCII

        Context ctx;
        UTFCodec codec(ctx);
        vector<kanzi::byte> dst(size_t(codec.getMaxEncodedLength(srcLen)));
        SliceArray<kanzi::byte> inSlice(&src[0], srcLen, 0);
        SliceArray<kanzi::byte> outSlice(&dst[0], int(dst.size()), 0);

        if (codec.forward(inSlice, outSlice, srcLen) != false) {
            cout << "UTF forward should reject stray continuation byte" << endl;
            return 1;
        }

        if (ctx.has("dataType")) {
            cout << "UTF forward poisoned Context dataType on invalid UTF-8" << endl;
            return 1;
        }
    }

    // 4. Truncated 3-continuation prefix succeeds cleanly; 4 invalid continuation bytes at start must be rejected.
    {
        const int srcLen = 1024;
        vector<kanzi::byte> src(srcLen, kanzi::byte(0));

        for (int i = 0; i + 3 <= srcLen; i += 3) {
            src[size_t(i + 0)] = kanzi::byte(0xE4);
            src[size_t(i + 1)] = kanzi::byte(0xB8);
            src[size_t(i + 2)] = kanzi::byte(0x80);
        }

        src[0] = kanzi::byte(0x80);
        src[1] = kanzi::byte(0x80);
        src[2] = kanzi::byte(0x80);

        UTFCodec codec;
        vector<kanzi::byte> dst(size_t(codec.getMaxEncodedLength(srcLen)));
        SliceArray<kanzi::byte> inSlice(&src[0], srcLen, 0);
        SliceArray<kanzi::byte> outSlice(&dst[0], int(dst.size()), 0);

        if (codec.forward(inSlice, outSlice, srcLen) == false) {
            cout << "UTF forward failed on valid 3-byte truncated prefix" << endl;
            return 1;
        }

        vector<kanzi::byte> dec(srcLen, kanzi::byte(0));
        SliceArray<kanzi::byte> decIn(&dst[0], outSlice._index, 0);
        SliceArray<kanzi::byte> decOut(&dec[0], srcLen, 0);

        if ((codec.inverse(decIn, decOut, outSlice._index) == false) ||
            (decOut._index != srcLen) || (memcmp(&dec[0], &src[0], size_t(srcLen)) != 0)) {
            cout << "UTF roundtrip failed on 3-byte truncated prefix" << endl;
            return 1;
        }

        src[3] = kanzi::byte(0x80);
        SliceArray<kanzi::byte> in4(&src[0], srcLen, 0);
        SliceArray<kanzi::byte> out4(&dst[0], int(dst.size()), 0);

        if (codec.forward(in4, out4, srcLen) != false) {
            cout << "UTF forward should reject 4 leading continuation bytes" << endl;
            return 1;
        }
    }

    cout << "UTF corner case tests passed" << endl;
    return 0;
}

static int testOverlappingTransformCopies()
{
    cout << endl
         << "Overlapping transform copies" << endl;

    {
        NullTransform tf;
        kanzi::byte buf[6] = {
            kanzi::byte('a'), kanzi::byte('b'), kanzi::byte('c'),
            kanzi::byte('d'), kanzi::byte('e'), kanzi::byte('f')
        };
        SliceArray<kanzi::byte> input(buf, 4, 0);
        SliceArray<kanzi::byte> output(buf, 5, 1);

        if (tf.forward(input, output, 4) == false) {
            cout << "NullTransform overlapping copy failed" << endl;
            return 1;
        }

        const kanzi::byte expected[6] = {
            kanzi::byte('a'), kanzi::byte('a'), kanzi::byte('b'),
            kanzi::byte('c'), kanzi::byte('d'), kanzi::byte('f')
        };

        if ((memcmp(buf, expected, 6) != 0) || (input._index != 4) || (output._index != 5)) {
            cout << "NullTransform overlapping copy corrupted data" << endl;
            return 1;
        }
    }

    {
        Transform<kanzi::byte>* transforms[8] = {
            new NullTransform(), nullptr, nullptr, nullptr,
            nullptr, nullptr, nullptr, nullptr
        };
        TransformSequence<kanzi::byte> seq(transforms);
        seq.setSkipFlags(SKIP_MASK);
        kanzi::byte buf[6] = {
            kanzi::byte('a'), kanzi::byte('b'), kanzi::byte('c'),
            kanzi::byte('d'), kanzi::byte('e'), kanzi::byte('f')
        };
        SliceArray<kanzi::byte> input(buf, 4, 0);
        SliceArray<kanzi::byte> output(buf, 5, 1);

        if (seq.inverse(input, output, 4) == false) {
            cout << "TransformSequence overlapping copy failed" << endl;
            return 1;
        }

        const kanzi::byte expected[6] = {
            kanzi::byte('a'), kanzi::byte('a'), kanzi::byte('b'),
            kanzi::byte('c'), kanzi::byte('d'), kanzi::byte('f')
        };

        if ((memcmp(buf, expected, 6) != 0) || (input._index != 4) || (output._index != 5)) {
            cout << "TransformSequence overlapping copy corrupted data" << endl;
            return 1;
        }
    }

    {
        Transform<kanzi::byte>* transforms[8] = {
            new NullTransform(), nullptr, nullptr, nullptr,
            nullptr, nullptr, nullptr, nullptr
        };
        TransformSequence<kanzi::byte> seq(transforms);
        kanzi::byte src[64];
        kanzi::byte dst[8];
        memset(src, 0x5A, sizeof(src));
        memset(dst, 0xA5, sizeof(dst));
        SliceArray<kanzi::byte> input(src, 64, 0);
        SliceArray<kanzi::byte> output(dst, 8, 0);

        if ((seq.forward(input, output, 64) != false) ||
            (input._index != 0) || (output._index != 0) ||
            (seq.getSkipFlags() != SKIP_MASK)) {
            cout << "TransformSequence small output check failed" << endl;
            return 1;
        }
    }

    cout << "Overlapping transform copies passed" << endl;
    return 0;
}

static int testFSDBucketedRoundTrip()
{
    cout << endl
         << "FSD bucket layout round trip" << endl;
    const int dist = 4;
    const int bucketLength = 1 << 15;
    const int size = 2 * dist * bucketLength;
    vector<kanzi::byte> data(size);

    for (int lane = 0; lane < dist; lane++) {
        int value = lane * 37 + 17;

        for (int sample = 0; sample < size / dist; sample++) {
            data[sample * dist + lane] = kanzi::byte(value);
            value += (((sample * 17 + lane * 13) % 5) == 0) ? 1 : 0;
        }
    }

    Context ctx;
    ctx.putInt("bsVersion", BS_VERSION);
    FSDCodec codec(ctx);
    vector<kanzi::byte> encoded(codec.getMaxEncodedLength(size), kanzi::byte(0));
    SliceArray<kanzi::byte> input(&data[0], size, 0);
    SliceArray<kanzi::byte> output(&encoded[0], int(encoded.size()), 0);

    if (codec.forward(input, output, size) == false) {
        cout << "Bucketed FSD encoding was skipped or failed" << endl;
        return 1;
    }

    if ((input._index != size) || (output._index != size + 2) ||
        (int(output._array[1]) != dist) || ((int(output._array[0]) & 2) == 0)) {
        cout << "Invalid bucketed FSD header or size" << endl;
        return 1;
    }

    int outputIndex = 2 + dist;
    const int tileLength = dist * bucketLength;

    for (int tileStart = 0; tileStart < size; tileStart += tileLength) {
        const int tileEnd = min(tileStart + tileLength, size);

        for (int lane = 0; lane < dist; lane++) {
            const int firstPos = tileStart + lane + ((tileStart == 0) ? dist : 0);

            for (int pos = firstPos; pos < tileEnd; pos += dist) {
                kanzi::byte expected;

                if ((int(output._array[0]) & 1) == 0) {
                    const uint residual = uint(uint8(int(data[pos]) - int(data[pos - dist])));
                    const uint zigzag = (residual & 0x80) ? ((256 - residual) << 1) - 1 : residual << 1;
                    expected = kanzi::byte(zigzag);
                }
                else {
                    expected = data[pos] ^ data[pos - dist];
                }

                if (output._array[outputIndex++] != expected) {
                    cout << "Bucketed FSD output order mismatch" << endl;
                    return 1;
                }
            }
        }
    }

    if (outputIndex != output._index) {
        cout << "Bucketed FSD output length mismatch" << endl;
        return 1;
    }

    const int encodedSize = output._index;
    vector<kanzi::byte> decoded(size, kanzi::byte(0));
    SliceArray<kanzi::byte> encodedInput(&encoded[0], int(encoded.size()), 0);
    SliceArray<kanzi::byte> decodedOutput(&decoded[0], size, 0);

    if ((codec.inverse(encodedInput, decodedOutput, encodedSize) == false) ||
        (encodedInput._index != encodedSize) || (decodedOutput._index != size)) {
        cout << "Bucketed FSD inverse failed" << endl;
        return 1;
    }

    for (int i = 0; i < size; i++) {
        if (data[i] != decoded[i]) {
            cout << "Bucketed FSD round trip mismatch" << endl;
            return 1;
        }
    }

    cout << "Bucketed FSD round trip passed" << endl;
    return 0;
}

static int testFSDLegacyInverse()
{
    cout << endl
         << "FSD legacy inverse" << endl;
    const int encodedSize = 8;
    const int decodedSize = 6;
    kanzi::byte encoded[encodedSize] = {
        kanzi::byte(0), kanzi::byte(2), kanzi::byte(10), kanzi::byte(20),
        kanzi::byte(2), kanzi::byte(3), kanzi::byte(0), kanzi::byte(2)
    };
    const kanzi::byte expected[decodedSize] = {
        kanzi::byte(10), kanzi::byte(20), kanzi::byte(11), kanzi::byte(18),
        kanzi::byte(11), kanzi::byte(19)
    };
    kanzi::byte decoded[decodedSize] = { kanzi::byte(0) };
    Context ctx;
    ctx.putInt("bsVersion", 6);
    FSDCodec codec(ctx);
    SliceArray<kanzi::byte> input(encoded, encodedSize, 0);
    SliceArray<kanzi::byte> output(decoded, decodedSize, 0);

    if ((codec.inverse(input, output, encodedSize) == false) ||
        (input._index != encodedSize) || (output._index != decodedSize)) {
        cout << "FSD legacy inverse failed" << endl;
        return 1;
    }

    for (int i = 0; i < decodedSize; i++) {
        if (decoded[i] != expected[i]) {
            cout << "FSD legacy inverse mismatch" << endl;
            return 1;
        }
    }

    cout << "FSD legacy inverse passed" << endl;
    return 0;
}

static int testFSDCornerCases()
{
    cout << endl
         << "FSD corner cases" << endl;

    // 1. forward must reject count exceeding remaining input without modifying slices or context
    {
        const int cap = 1024;
        vector<kanzi::byte> src(cap, kanzi::byte(0));
        vector<kanzi::byte> dst(4096, kanzi::byte(0xAA));
        Context ctx;
        ctx.putInt("bsVersion", BS_VERSION);
        FSDCodec codec(ctx);
        SliceArray<kanzi::byte> input(&src[0], cap, 0);
        SliceArray<kanzi::byte> output(&dst[0], int(dst.size()), 0);

        if ((codec.forward(input, output, 2048) != false) ||
            (input._index != 0) || (output._index != 0) ||
            (ctx.getInt("dataType", Global::UNDEFINED) != Global::UNDEFINED)) {
            cout << "FSD forward failed to reject count > input remaining" << endl;
            return 1;
        }
    }

    // 2. forward must not tag Context with MULTIMEDIA if post-transform entropy check rejects
    {
        const int size = 4096;
        const int count10 = size / 10; // 409
        const int count5 = 2 * count10; // 818
        vector<kanzi::byte> src(size, kanzi::byte(0));

        // Populate overall block with uniform pseudo-random bytes (covering 256 values, high
        // post-transform entropy), then set the 3 sampled windows to a 64-value ramp so
        // ent[0] (~768) > ent[1] (passes line 162) while out1/out2 have entropy > 0.99 * ent[0].
        uint32 rng = 0x12345678u;

        for (int i = 0; i < size; i++) {
            rng = rng * 1664525u + 1013904223u;
            src[i] = kanzi::byte(rng >> 24);
        }

        const int starts[3] = { count10 - 16, count5 * 2 + count10 - 16, count5 * 4 + count10 - 16 };

        for (int s = 0; s < 3; s++) {
            for (int i = starts[s]; i < starts[s] + count10 + 16; i++)
                src[i] = kanzi::byte((i - starts[s]) & 63);
        }

        Context ctx;
        ctx.putInt("bsVersion", BS_VERSION);
        FSDCodec codec(ctx);
        vector<kanzi::byte> dst(codec.getMaxEncodedLength(size), kanzi::byte(0));
        SliceArray<kanzi::byte> input(&src[0], size, 0);
        SliceArray<kanzi::byte> output(&dst[0], int(dst.size()), 0);

        if (codec.forward(input, output, size) != false) {
            cout << "FSD forward unexpectedly accepted mixed block" << endl;
            return 1;
        }

        if (ctx.getInt("dataType", Global::UNDEFINED) == Global::MULTIMEDIA) {
            cout << "FSD forward poisoned Context with MULTIMEDIA on rejection" << endl;
            return 1;
        }
    }

    // 3. inverse must reject truncated dst upfront without corrupting dst or slice indices
    {
        const int size = 16;
        vector<kanzi::byte> encoded(size + 2, kanzi::byte(2));
        encoded[0] = kanzi::byte(0); // DELTA_CODING, unbucketed
        encoded[1] = kanzi::byte(1); // dist = 1
        vector<kanzi::byte> decoded(size - 1, kanzi::byte(0x55));
        Context ctx;
        ctx.putInt("bsVersion", BS_VERSION);
        FSDCodec codec(ctx);
        SliceArray<kanzi::byte> input(&encoded[0], int(encoded.size()), 0);
        SliceArray<kanzi::byte> output(&decoded[0], int(decoded.size()), 0);

        if ((codec.inverse(input, output, int(encoded.size())) != false) ||
            (input._index != 0) || (output._index != 0) ||
            (decoded[0] != kanzi::byte(0x55))) {
            cout << "FSD inverse mutated state on truncated v7 dst" << endl;
            return 1;
        }
    }

    cout << "FSD corner cases passed" << endl;
    return 0;
}

static int testRLTCornerCases()
{
    cout << endl
         << "RLT corner cases" << endl;

    // 1. Offset SliceArray capacity check: RLT::forward must honor output._index
    // and never write past output._length.
    {
        vector<kanzi::byte> src(64, kanzi::byte('A'));
        for (int i = 0; i < 64; i += 2)
            src[i] = kanzi::byte(i);

        vector<kanzi::byte> dst(160, kanzi::byte(0x7E));
        RLT rlt;
        // output._index = 64, output._length = 128 -> remaining capacity is 64 (< getMaxEncodedLength(64) = 96)
        SliceArray<kanzi::byte> in(&src[0], 64, 0);
        SliceArray<kanzi::byte> out(&dst[0], 128, 64);

        if (rlt.forward(in, out, 64) != false) {
            cout << "RLT forward should reject insufficient remaining output capacity" << endl;
            return 1;
        }

        // Now give sufficient remaining capacity (96 bytes at offset 32 -> length 128)
        // on a block with a run at index 0 and verify it encodes and decodes cleanly
        // without writing past index 128.
        vector<kanzi::byte> runSrc(64, kanzi::byte(0x42));
        for (int i = 8; i < 64; i++)
            runSrc[i] = kanzi::byte(i);

        SliceArray<kanzi::byte> in2(&runSrc[0], 64, 0);
        SliceArray<kanzi::byte> out2(&dst[0], 128, 32);

        if (rlt.forward(in2, out2, 64) == false) {
            cout << "RLT forward failed on valid offset SliceArray with leading run" << endl;
            return 1;
        }

        if (dst[128] != kanzi::byte(0x7E)) {
            cout << "RLT forward wrote past output._length" << endl;
            return 1;
        }

        const int encLen = out2._index - 32;
        // Leading 8-byte run at index 0 should encode as 1 run (3 bytes), saving 5 bytes:
        // 2 header bytes + 3 run bytes + 56 literals = 61 bytes.
        if (encLen != 61) {
            cout << "RLT forward did not encode leading run at index 0 as a single run (len=" << encLen << ")" << endl;
            return 1;
        }

        vector<kanzi::byte> dec(64, kanzi::byte(0));
        SliceArray<kanzi::byte> encView(&dst[0], out2._index, 32);
        SliceArray<kanzi::byte> decView(&dec[0], 64, 0);

        if (!rlt.inverse(encView, decView, encLen) || (decView._index != 64) ||
            (memcmp(&dec[0], &runSrc[0], 64) != 0)) {
            cout << "RLT inverse failed on leading run at index 0" << endl;
            return 1;
        }
    }

    // 2. Full 256-symbol alphabet where escape frequency > 0 (hasEscape == true),
    // including literal escapes and runs of the escape symbol itself.
    {
        vector<kanzi::byte> src;
        src.reserve(1024);

        // Ensure every byte 0..255 appears at least twice so freqs[escape] > 0
        for (int i = 0; i < 256; i++) {
            src.push_back(kanzi::byte(i));
            src.push_back(kanzi::byte(i ^ 0x55));
        }

        // Add runs of length 4 (boundary) and 20 for several symbols including 0x00 and 0xFB
        for (int k = 0; k < 4; k++)
            src.push_back(kanzi::byte(0));

        for (int k = 0; k < 20; k++)
            src.push_back(kanzi::byte(0xFB));

        for (int k = 0; k < 300; k++)
            src.push_back(kanzi::byte(0xAA));

        const int len = int(src.size());
        Context ctx;
        ctx.putString("entropy", "HUFFMAN");
        RLT rlt(ctx);
        vector<kanzi::byte> dst(rlt.getMaxEncodedLength(len), kanzi::byte(0));
        SliceArray<kanzi::byte> in(&src[0], len, 0);
        SliceArray<kanzi::byte> out(&dst[0], int(dst.size()), 0);

        if (!rlt.forward(in, out, len)) {
            cout << "RLT forward failed on 256-symbol block" << endl;
            return 1;
        }

        vector<kanzi::byte> dec(len, kanzi::byte(0));
        SliceArray<kanzi::byte> enc(&dst[0], out._index, 0);
        SliceArray<kanzi::byte> rev(&dec[0], len, 0);

        if (!rlt.inverse(enc, rev, out._index) || (rev._index != len) ||
            (memcmp(&dec[0], &src[0], size_t(len)) != 0)) {
            cout << "RLT round-trip failed on 256-symbol block" << endl;
            return 1;
        }
    }

    cout << "RLT corner cases passed" << endl;
    return 0;
}

static Transform<kanzi::byte>* getByteTransform(string name, Context& ctx)
{
    if (name.compare("SRT") == 0)
        return new SRT(ctx);

    if (name.compare("RLT") == 0)
        return new RLT(ctx);

    if (name.compare("ZRLT") == 0)
        return new ZRLT(ctx);

    if (name.compare("FRZRLT") == 0)
        return new FRZRLT(ctx);

    if (name.compare("LZ") == 0)
        return new LZCodec(ctx);

    if (name.compare("LZX") == 0){
        ctx.putInt("lz", TransformFactory<kanzi::byte>::LZX_TYPE);
        return new LZCodec(ctx);
    }

    if (name.compare("LZPX") == 0)
        return new LZPXCodec(ctx);

    if (name.compare("LZP") == 0){
        ctx.putInt("lz", TransformFactory<kanzi::byte>::LZP_TYPE);
        return new LZCodec(ctx);
    }

    if (name.compare("ROLZ") == 0)
        return new ROLZCodec(ctx);

    if (name.compare("ROLZX") == 0)
        return new ROLZCodec(ctx);

    if (name.compare("RANK") == 0)
        return new SBRT(SBRT::MODE_RANK, ctx);

    if (name.compare("MTFT") == 0)
        return new SBRT(SBRT::MODE_MTF, ctx);

    if (name.compare("MM") == 0)
        return new FSDCodec(ctx);

    if (name.compare("NONE") == 0)
        return new NullTransform(ctx);

    if (name.compare("ALIAS") == 0)
        return new AliasCodec(ctx);

    cout << "No such byte transform: " << name << endl;
    return nullptr;
}

int testTransformsCorrectness(const string& name, int& errorIteration)
{
    srand((uint)time(nullptr));

    cout << endl
         << "Correctness for " << name << endl;
    int mod = (name == "ZRLT") ? 5 : 256;
    int res = 0;
    errorIteration = -1;

    for (int ii = 0; ii < 51; ii++) {
        cout << endl
             << "Test " << ii << endl;
        int size = 80000; // Declare size, will be updated in conditions
        vector<kanzi::byte> values(1024 * 1024, kanzi::byte(0xAA));

        if (name == "ALIAS")
          mod = 15 + 12 * ii;

        if (ii == 0) {
            size = 32;
            kanzi::byte arr[32] = {
                (kanzi::byte)0, (kanzi::byte)1, (kanzi::byte)2, (kanzi::byte)2, (kanzi::byte)2, (kanzi::byte)2, (kanzi::byte)7, (kanzi::byte)9,
                (kanzi::byte)9, (kanzi::byte)16, (kanzi::byte)16, (kanzi::byte)16, (kanzi::byte)1, (kanzi::byte)3, (kanzi::byte)3, (kanzi::byte)3,
                (kanzi::byte)3, (kanzi::byte)3, (kanzi::byte)3, (kanzi::byte)3, (kanzi::byte)3, (kanzi::byte)3, (kanzi::byte)3, (kanzi::byte)3,
                (kanzi::byte)3, (kanzi::byte)3, (kanzi::byte)3, (kanzi::byte)3, (kanzi::byte)3, (kanzi::byte)3, (kanzi::byte)3, (kanzi::byte)3
            };

            memcpy(&values[0], &arr[0], size);
        }
        else if (ii < 10) {
            size = ii;
            memset(&values[0], ii, size);
        }
        else if (ii == 10) {
            size = 255;
            memset(&values[0], ii, size);
            values[127] = kanzi::byte(255);
        }
        else if (ii == 11) {
            size = 80000;
            kanzi::byte arr[80000];
            arr[0] = kanzi::byte(1);

            for (int i = 1; i < 80000; i++)
                arr[i] = kanzi::byte(8);

            memcpy(&values[0], &arr[0], size);
        }
        else if (ii == 12) {
            size = 8;
            kanzi::byte arr[8] = { (kanzi::byte)0, (kanzi::byte)0, (kanzi::byte)1, (kanzi::byte)1, (kanzi::byte)2, (kanzi::byte)2, (kanzi::byte)3, (kanzi::byte)3 };
            memcpy(&values[0], &arr[0], size);
        }
        else if (ii == 13) {
            // For RLT
            size = 512;
            kanzi::byte arr[512];

            for (int i = 0; i < 256; i++) {
                arr[2 * i] = kanzi::byte(i);
                arr[2 * i + 1] = kanzi::byte(i);
            }

            arr[1] = kanzi::byte(255); // force RLT escape to be first symbol
            memcpy(&values[0], &arr[0], size);
        }
        else if (ii == 14) {
            // Lots of zeros
            size = 1024;
            kanzi::byte arr[1024] = { kanzi::byte(0) };

            for (int i = 0; i < size; i++) {
                int val = rand() % 100;

                if (val >= 33)
                    val = 0;

                arr[i] = kanzi::byte(val);
            }

            memcpy(&values[0], &arr[0], size);
        }
        else if (ii == 15) {
            // Lots of zeros
            size = 2048;
            kanzi::byte arr[2048] = { kanzi::byte(0) };

            for (int i = 0; i < size; i++) {
                int val = rand() % 100;

                if (val >= 33)
                    val = 0;

                arr[i] = kanzi::byte(val);
            }

            memcpy(&values[0], &arr[0], size);
        }
        else if (ii == 16) {
            // Totally random
            size = 512;
            kanzi::byte arr[512] = { kanzi::byte(0) };

            // Leave zeros at the beginning for ZRLT to succeed
            for (int j = 20; j < 512; j++)
                arr[j] = kanzi::byte(rand() % mod);

            memcpy(&values[0], &arr[0], size);
        }
        else if (ii < 25) {
            size = 2048;
            kanzi::byte arr[2048] = { kanzi::byte(0) };
            const int step = max(ii - 5, 2);
            arr[60] = kanzi::byte(rand() % mod);
            arr[61] = kanzi::byte(rand() % mod);
            arr[62] = kanzi::byte(rand() % mod);
            arr[63] = kanzi::byte(rand() % mod);

            // Simulate interleaved channels for MM
            for (int j = 64; j + step < size; j += step) {
                for (int k = 0; k < step; k++)
                   arr[j + k] = arr[j + k - step];
            }

            memcpy(&values[0], &arr[0], size);
        }
        else if (ii == 50) {
            cout << "Large random data" << endl;
            size = 1024 * 1024;
            kanzi::byte* arr = new kanzi::byte[size];

            for (int i = 0; i < size; i++)
                arr[i] = kanzi::byte(rand() % 256);

            memcpy(&values[0], arr, size);
            delete[] arr;
        }
        else {
            size = 1024;
            kanzi::byte arr[1024] = { kanzi::byte(0) };

            // Leave zeros at the beginning for ZRLT to succeed
            int idx = 20;

            while (idx < 1024) {
                int len = rand() % 120; // above LZP min match threshold

                if (len % 3 == 0)
                    len = 1;

                kanzi::byte val = kanzi::byte(rand() % mod);
                int end = (idx + len) < size ? idx + len : size;

                for (int j = idx; j < end; j++)
                    arr[j] = val;

                idx += len;
            }

            memcpy(&values[0], &arr[0], size);
        }

        Context ctx;
        ctx.putInt("bsVersion", BS_VERSION);
        ctx.putString("transform", name);
        Transform<kanzi::byte>* ff = getByteTransform(name, ctx);

        if (ff == nullptr) {
            errorIteration = ii;
            return 1;
        }

        Transform<kanzi::byte>* fi = getByteTransform(name, ctx);

        if (fi == nullptr) {
            delete ff;
            errorIteration = ii;
            return 1;
        }

        const int dstSize = ff->getMaxEncodedLength(size);
        // Leave trailing space for inverse codecs with 16-byte copy padding.
        const int reverseSize = size + 16;
        kanzi::byte* input = new kanzi::byte[size];
        kanzi::byte* output = new kanzi::byte[dstSize];
        kanzi::byte* reverse = new kanzi::byte[reverseSize];

        SliceArray<kanzi::byte> iba1(input, size, 0);
        SliceArray<kanzi::byte> iba2(output, dstSize, 0);
        SliceArray<kanzi::byte> iba3(reverse, reverseSize, 0);
        memset(output, 0xAA, dstSize);
        memset(reverse, 0xAA, reverseSize);
        int count;

        for (int i = 0; i < size; i++)
            input[i] = values[i];

        cout << endl
             << "Original: " << endl;

        if (ii == 11) {
            cout << "1 8 (" << (size - 1) << " times)";
        }
        else {
            if (size > 1024) {
                cout << "Large data block - not printing all values.";
            }
            else {
                for (int i = 0; i < size; i++)
                    cout << (int(input[i]) & 0xFF) << " ";
            }
        }

        if (ff->forward(iba1, iba2, size) == false) {
            if ((iba1._index != size) || (iba2._index >= iba1._index)) {
                cout << endl
                     << "No compression (ratio > 1.0), skip reverse" << endl;
                delete ff;
                delete fi;
                delete[] input;
                delete[] output;
                delete[] reverse;
                continue;
            }

            cout << endl
                 << "Encoding error" << endl;
            errorIteration = ii;
            res = 1;
            goto End;
        }

        if (name != "MM") { // MM can expand
            if ((iba1._index != size) || (iba1._index < iba2._index)) {
                cout << endl
                     << "No compression (ratio > 1.0), skip reverse" << endl;
                delete ff;
                delete fi;
                delete[] input;
                delete[] output;
                delete[] reverse;
                continue;
            }
        }

        cout << endl;
        cout << "Coded: " << endl;

        if (iba2._index > 1024) {
            cout << "Large data block - not printing all values.";
        }
        else {
            for (int i = 0; i < iba2._index; i++)
                cout << (int(output[i]) & 0xFF) << " ";
        }

        cout << " (Compression ratio: " << (iba2._index * 100 / size) << "%)" << endl;

        count = iba2._index;
        iba1._index = 0;
        iba2._index = 0;
        iba3._index = 0;

        if (fi->inverse(iba2, iba3, count) == false) {
            cout << "Decoding error" << endl;
            errorIteration = ii;
            res = 1;
            goto End;
        }

        cout << "Decoded: " << endl;

        if (ii == 11) {
            cout << "1 8 (" << (size - 1) << " times)";
        }
        else {
            if (size > 1024) {
                cout << "Large data block - not printing all values.";
            }
            else {
                for (int i = 0; i < size; i++)
                    cout << (int(reverse[i]) & 0xFF) << " ";
            }
        }

        cout << endl;

        for (int i = 0; i < size; i++) {
            if (input[i] != reverse[i]) {
                cout << "Different (index " << i << ": ";
                cout << (int(input[i]) & 0xFF) << " - " << (int(reverse[i]) & 0xFF);
                cout << ")" << endl;
                errorIteration = ii;
                res = 1;
                goto End;
            }
        }

        cout << endl
             << "Identical" << endl
             << endl;

    End:
        if (ff != nullptr)
           delete ff;

        if (fi != nullptr)
           delete fi;

        delete[] input;
        delete[] output;
        delete[] reverse;
    }

    return res;
}

int testTransformsSpeed(const string& name)
{
    // Test speed
    srand((uint)time(nullptr));
    int iter = 50000;

    if ((name == "ROLZ") || (name == "SRT") || (name == "RANK") || (name == "MTFT") || (name == "FRZRLT"))
        iter = 4000;

    int size = 30000;
    int res = 0;

    cout << endl
         << endl
         << "Speed test for " << name << endl;
    cout << "Iterations: " << iter << endl;
    cout << endl;
    kanzi::byte input[50000] = { kanzi::byte(0) };
    kanzi::byte output[50000] = { kanzi::byte(0) };
    kanzi::byte reverse[50000] = { kanzi::byte(0) };
    Context ctx;
    ctx.putInt("bsVersion", BS_VERSION);
    Transform<kanzi::byte>* f = getByteTransform(name, ctx);

    if (f == nullptr)
        return -1;

    SliceArray<kanzi::byte> iba1(input, size, 0);
    SliceArray<kanzi::byte> iba2(output, f->getMaxEncodedLength(size), 0);
    const int reverseSize = size + 16;
    SliceArray<kanzi::byte> iba3(reverse, reverseSize, 0);
    int mod = (name == "ZRLT") ? 5 : 256;
    delete f;

    for (int jj = 0; jj < 3; jj++) {
        // Generate random data with runs
        // Leave zeros at the beginning for ZRLT to succeed
        int n = iter / 20;

        if (name == "ALIAS")
            mod = 5 + 80 * jj;

        while (n < size) {
            kanzi::byte val = kanzi::byte(rand() % mod);
            input[n++] = val;
            int run = rand() % 256;
            run -= 220;

            while ((--run > 0) && (n < size))
                input[n++] = val;
        }

        clock_t before, after;
        double delta1 = 0;
        double delta2 = 0;

        for (int ii = 0; ii < iter; ii++) {
            Transform<kanzi::byte>* ff = getByteTransform(name, ctx);

            if (ff == nullptr)
                return -1;

            iba1._index = 0;
            iba2._index = 0;
            before = clock();

            if (ff->forward(iba1, iba2, size) == false) {
                if ((iba1._index != size) || (iba2._index >= iba1._index)) {
                   cout << endl
                        << "No compression (ratio > 1.0), skip reverse" << endl;
                   delete ff;
                   continue;
                }

                cout << "Encoding error" << endl;
                delete ff;
                return -1;
            }

            after = clock();
            delta1 += (after - before);
            delete ff;
        }

        int count = iba2._index;

        for (int ii = 0; ii < iter; ii++) {
            Transform<kanzi::byte>* fi = getByteTransform(name, ctx);

            if (fi == nullptr)
                return -1;

            iba3._index = 0;
            iba2._index = 0;
            before = clock();

            if (fi->inverse(iba2, iba3, count) == false) {
                cout << "Decoding error" << endl;
                delete fi;
                return -1;
            }

            after = clock();
            delta2 += (after - before);
            delete fi;
        }

        int idx = -1;

        // Sanity check
        for (int i = 0; i < iba1._index; i++) {
            if (iba1._array[i] != iba3._array[i]) {
                idx = i;
                break;
            }
        }

        if (idx >= 0) {
            cout << "Failure at index " << idx << " (" << (int)iba1._array[idx];
            cout << "<->" << (int)iba3._array[idx] << ")" << endl;
            res = -1;
        }

        // MB = 1000 * 1000, MiB = 1024 * 1024
        double prod = double(iter) * double(size);
        double b2MiB = double(1) / double(1024 * 1024);
        double d1_sec = delta1 / CLOCKS_PER_SEC;
        double d2_sec = delta2 / CLOCKS_PER_SEC;
        cout << name << " encoding [ms]: " << (int)(d1_sec * 1000) << endl;
        cout << "Throughput [MiB/s]: " << (int)(prod * b2MiB / d1_sec) << endl;
        cout << name << " decoding [ms]: " << (int)(d2_sec * 1000) << endl;
        cout << "Throughput [MiB/s]: " << (int)(prod * b2MiB / d2_sec) << endl;
    }

    return res;
}

#ifdef __GNUG__
int main(int argc, const char* argv[])
#else
int TestTransforms_main(int argc, const char* argv[])
#endif
{
    int res = 0;
    int errorIteration = -1;
    string errCodec;

    try {
        res = testTextCodecSelfDescribing();

        if (res != 0)
            return res;

        res = testEXECodec();

        if (res != 0)
            return res;

        res = testRLTHeader();

        if (res != 0)
            return res;

        res = testZRLTMalformed();

        if (res != 0)
            return res;

        res = testFRZRLTMalformed();

        if (res != 0)
            return res;

        res = testSRTMalformed();

        if (res != 0)
            return res;

        res = testROLZXMalformed();

        if (res != 0)
            return res;

        res = testLZPX();

        if (res != 0)
            return res;

        res = testLZPMalformed();

        if (res != 0)
            return res;

        res = testUTFMalformed();

        if (res != 0)
            return res;

        res = testUTFCornerCases();

        if (res != 0)
            return res;

        res = testTransformCapacityValidation();

        if (res != 0)
            return res;

        res = testOverlappingTransformCopies();

        if (res != 0)
            return res;

        res = testFSDBucketedRoundTrip();

        if (res != 0)
            return res;

        res = testFSDLegacyInverse();

        if (res != 0)
            return res;

        res = testFSDCornerCases();

        if (res != 0)
            return res;

        res = testRLTCornerCases();

        if (res != 0)
            return res;

        vector<string> codecs;
        bool doPerf = true;

        if (argc == 1) {
#if __cplusplus < 201103L
            string allCodecs[14] = { "LZ", "LZX", "LZP", "ROLZ", "ROLZX", "RLT", "ZRLT", "FRZRLT", "RANK", "SRT", "NONE", "ALIAS", "MM", "MTFT" };

            for (int i = 0; i < 14; i++)
                codecs.push_back(allCodecs[i]);
#else
            codecs = { "LZ", "LZX", "LZP", "ROLZ", "ROLZX", "RLT", "ZRLT", "FRZRLT", "RANK", "SRT", "NONE", "ALIAS", "MM", "MTFT" };
#endif
        }
        else {
            string str = argv[1];
            transform(str.begin(), str.end(), str.begin(), safeToUpper);

            if (str != "-TYPE=ALL") {
                codecs.push_back(str.substr(6));

                if (str.compare(0, 6, "-TYPE=") != 0) {
                     cout << "Missing transform type" << endl;
                     return 1;
                }
            } else {
#if __cplusplus < 201103L
                string allCodecs[13] = { "LZ", "LZX", "LZP", "ROLZ", "ROLZX", "RLT", "ZRLT", "RANK", "SRT", "NONE", "ALIAS", "MM", "MTFT" };

                for (int i = 0; i < 13; i++)
                    codecs.push_back(allCodecs[i]);
#else
                codecs = { "LZ", "LZX", "LZP", "ROLZ", "ROLZX", "RLT", "ZRLT", "RANK", "SRT", "NONE", "ALIAS", "MM", "MTFT" };
#endif
            }

            if (argc > 2) {
                str = argv[2];
                transform(str.begin(), str.end(), str.begin(), safeToUpper);
                doPerf = str != "-NOPERF";
            }
        }

        for (vector<string>::iterator it = codecs.begin(); it != codecs.end(); ++it) {
            errCodec = *it;
            cout << endl
                 << endl
                 << "Test" << *it << endl;
            res = testTransformsCorrectness(*it, errorIteration);

            if (res)
               break;

            if ((doPerf == true) && (*it != "LZP") && (*it != "MM")) { // skip codecs with no good data
               res = testTransformsSpeed(*it);

               if (res)
                  break;
            }
        }

    }
    catch (const exception& e) {
        cout << e.what() << endl;
        res = 123;
    }

    cout << endl;

    if (res == 0) {
       cout << "Success" << endl;
    } else {
       cout << "Failure";

       if (res < 0) {
           cout << " in benchmarking";
       } else if (errorIteration >= 0) {
           cout << " in test " << errorIteration;
       }

       if (errCodec.empty() == false)
           cout << " (" << errCodec << ")";

       cout << endl;
    }
    return res;
}
