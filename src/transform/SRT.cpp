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

#include <cstring>
#include <stdexcept>
#include "../Global.hpp"
#include "../Memory.hpp"
#include "SRT.hpp"

using namespace kanzi;

bool SRT::forward(SliceArray<kanzi::byte>& input, SliceArray<kanzi::byte>& output, int length)
{
    if (length == 0)
        return true;

    if (!SliceArray<kanzi::byte>::isValid(input))
       throw std::invalid_argument("SRT: Invalid input block");

    if (!SliceArray<kanzi::byte>::isValid(output))
        throw std::invalid_argument("SRT: Invalid output block");

    if ((length < 0) || (length > input._length - input._index) ||
        (output._length - output._index - MAX_HEADER_SIZE < length))
        return false;

    uint freqs[256] = { 0 };
    uint8 s2r[256] = { 0 };
    uint8 r2s[256] = { 0 };
    const kanzi::byte* src = &input._array[input._index];

    // Count symbol frequencies and recover first-appearance order for initial MTF list
    Global::computeHistogram(src, length, freqs, true, false);
    int uniqueCount = 0;

    for (int c = 0; c < 256; c++)
        uniqueCount += (freqs[c] != 0) ? 1 : 0;

    uint8 seen[256] = { 0 };
    int nbOrder = 0;

    for (int i = 0; i < length; i++) {
        const uint8 c = uint8(src[i]);

        if (seen[c] == 0) {
            seen[c] = 1;
            r2s[nbOrder] = c;
            s2r[c] = uint8(nbOrder);
            nbOrder++;

            if (nbOrder == uniqueCount)
                break;
        }
    }

    // init arrays
    uint8 symbols[256];
    int buckets[256] = { 0 };

    const int nbSymbols = preprocess(freqs, symbols);

    for (int i = 0, bucketPos = 0; i < nbSymbols; i++) {
        const uint8 c = symbols[i];
        buckets[c] = bucketPos;
        bucketPos += freqs[c];
    }

    const int headerSize = encodeHeader(freqs, &output._array[output._index]);
    output._index += headerSize;
    kanzi::byte* dst = &output._array[output._index];

#if (__cplusplus >= 201103L) || (defined(_MSVC_LANG) && _MSVC_LANG >= 201103L)
    static const uint64 KEEP_MASK[8] = {
        0xFFFFFFFFFFFFFFFFULL, 0xFFFFFFFFFFFF0000ULL, 0xFFFFFFFFFF000000ULL, 0xFFFFFFFF00000000ULL,
        0xFFFFFF0000000000ULL, 0xFFFF000000000000ULL, 0xFF00000000000000ULL, 0x0000000000000000ULL
    };
    static const uint64 SHIFT_MASK[8] = {
        0x0000000000000000ULL, 0x000000000000FF00ULL, 0x0000000000FFFF00ULL, 0x00000000FFFFFF00ULL,
        0x000000FFFFFFFF00ULL, 0x0000FFFFFFFFFF00ULL, 0x00FFFFFFFFFFFF00ULL, 0xFFFFFFFFFFFFFF00ULL
    };
    const uint64 ONES = 0x0101010101010101ULL;
    const uint64 HIGHS = 0x8080808080808080ULL;
#else
    static const uint64 KEEP_MASK[8] = {
        (uint64(0xFFFFFFFFU) << 32) | uint64(0xFFFFFFFFU), (uint64(0xFFFFFFFFU) << 32) | uint64(0xFFFF0000U),
        (uint64(0xFFFFFFFFU) << 32) | uint64(0xFF000000U), (uint64(0xFFFFFFFFU) << 32),
        (uint64(0xFFFFFF00U) << 32), (uint64(0xFFFF0000U) << 32),
        (uint64(0xFF000000U) << 32), uint64(0)
    };
    static const uint64 SHIFT_MASK[8] = {
        uint64(0), uint64(0x0000FF00U), uint64(0x00FFFF00U), uint64(0xFFFFFF00U),
        (uint64(0x000000FFU) << 32) | uint64(0xFFFFFF00U), (uint64(0x0000FFFFU) << 32) | uint64(0xFFFFFF00U),
        (uint64(0x00FFFFFFU) << 32) | uint64(0xFFFFFF00U), (uint64(0xFFFFFFFFU) << 32) | uint64(0xFFFFFF00U)
    };
    const uint64 ONES = (uint64(0x01010101U) << 32) | uint64(0x01010101U);
    const uint64 HIGHS = (uint64(0x80808080U) << 32) | uint64(0x80808080U);
#endif

    // Keep r2s[0..7] in a register; s2r is only maintained for ranks >= 8.
    uint64 r07 = uint64(LittleEndian::readLong64(reinterpret_cast<const kanzi::byte*>(&r2s[0])));

    // encoding
    for (int i = 0; i < length;) {
        const uint8 c = uint8(src[i]);
        int p = buckets[c];

        if (c == uint8(r07)) {
            dst[p] = kanzi::byte(0);
            p++;
        }
        else {
            const uint64 x = r07 ^ (uint64(c) * ONES);
            const uint64 m = (x - ONES) & ~x & HIGHS;

            if (m != 0) {
                const int r = Global::trailingZeros(m) >> 3;
                dst[p] = kanzi::byte(r);
                p++;
                r07 = (r07 & KEEP_MASK[r]) | ((r07 << 8) & SHIFT_MASK[r]) | uint64(c);
            }
            else {
                const int r = s2r[c];
                dst[p] = kanzi::byte(r);
                p++;
                const uint8 evicted = uint8(r07 >> 56);
                r07 = (r07 << 8) | uint64(c);

                for (int k = r; k > 8; k--) {
                    const uint8 t = r2s[k - 1];
                    r2s[k] = t;
                    s2r[t] = uint8(k);
                }

                r2s[8] = evicted;
                s2r[evicted] = 8;
            }
        }

        i++;

        // Emit runs of identical bytes as zeros in bulk using 64-bit word scan
        if ((i < length) && (src[i] == kanzi::byte(c))) {
            int j = i + 1;
#if (__cplusplus >= 201103L) || (defined(_MSVC_LANG) && _MSVC_LANG >= 201103L)
            const uint64 c8 = uint64(c) * 0x0101010101010101ULL;
#else
            const uint64 c8 = uint64(c) * ((uint64(0x01010101U) << 32) | uint64(0x01010101U));
#endif

            while (j + 8 <= length) {
                const uint64 w = uint64(LittleEndian::readLong64(&src[j])) ^ c8;

                if (w != 0) {
                    j += Global::trailingZeros(w) >> 3;
                    break;
                }

                j += 8;
            }

            while ((j < length) && (src[j] == kanzi::byte(c)))
                j++;

            const int run = j - i;

            if (run <= 4) {
                for (int k = 0; k < run; k++)
                    dst[p + k] = kanzi::byte(0);
            }
            else {
                memset(&dst[p], 0, size_t(run));
            }

            p += run;
            i = j;
        }

        buckets[c] = p;
    }

    input._index += length;
    output._index += length;
    return true;
}

bool SRT::inverse(SliceArray<kanzi::byte>& input, SliceArray<kanzi::byte>& output, int length)
{
    if (length == 0)
        return true;

    if (!SliceArray<kanzi::byte>::isValid(input))
        throw std::invalid_argument("SRT: Invalid input block");

    if (!SliceArray<kanzi::byte>::isValid(output))
        throw std::invalid_argument("SRT: Invalid output block");

    if ((length < 256) || (length > input._length - input._index))
        return false;

    uint freqs[256] = { 0 };
    const int headerSize = decodeHeader(&input._array[input._index], length, freqs);

    if (headerSize < 0)
        return false;

    const int dataLength = length - headerSize;

    // Empty input is represented by a zero-length transform block, not a header-only block.
    if (dataLength <= 0)
        return false;

    // The frequency table must describe exactly the data following the header.
    // Otherwise a bucket end can point past the input block and the decoding
    // loop below can read outside the transform payload.
    uint64 totalFreq = 0;

    for (int i = 0; i < 256; i++)
        totalFreq += freqs[i];

    if (totalFreq != uint64(dataLength))
        return false;

    if (dataLength > output._length - output._index)
        return false;

    input._index += headerSize;
    length = dataLength;

    const kanzi::byte* src = &input._array[input._index];
    uint8 symbols[256] = { 0 };

    // init arrays
    int nbSymbols = preprocess(freqs, symbols);
    int buckets[256] = { 0 };
    int bucketEnds[256] = { 0 };
    uint8 r2s[256] = { 0 };
    bool seen[256] = { false };

    for (int i = 0, bucketPos = 0; i < nbSymbols; i++) {
        const uint8 c = symbols[i];

        if ((bucketPos < 0) || (bucketPos >= length))
            return false;

        const int rank = int(src[bucketPos]);

        if ((rank >= nbSymbols) || (seen[rank] == true))
            return false;

        seen[rank] = true;
        r2s[rank] = c;
        buckets[c] = bucketPos + 1;
        bucketPos += freqs[c];
        bucketEnds[c] = bucketPos;
    }

#if (__cplusplus >= 201103L) || (defined(_MSVC_LANG) && _MSVC_LANG >= 201103L)
    static const uint64 KEEP_MASK[8] = {
        0xFFFFFFFFFFFFFF00ULL, 0xFFFFFFFFFFFF0000ULL, 0xFFFFFFFFFF000000ULL, 0xFFFFFFFF00000000ULL,
        0xFFFFFF0000000000ULL, 0xFFFF000000000000ULL, 0xFF00000000000000ULL, 0x0000000000000000ULL
    };
    static const uint64 SHIFT_MASK[8] = {
        0x0000000000000000ULL, 0x00000000000000FFULL, 0x000000000000FFFFULL, 0x0000000000FFFFFFULL,
        0x00000000FFFFFFFFULL, 0x000000FFFFFFFFFFULL, 0x0000FFFFFFFFFFFFULL, 0x00FFFFFFFFFFFFFFULL
    };
#else
    static const uint64 KEEP_MASK[8] = {
        (uint64(0xFFFFFFFFU) << 32) | uint64(0xFFFFFF00U), (uint64(0xFFFFFFFFU) << 32) | uint64(0xFFFF0000U),
        (uint64(0xFFFFFFFFU) << 32) | uint64(0xFF000000U), (uint64(0xFFFFFFFFU) << 32),
        (uint64(0xFFFFFF00U) << 32), (uint64(0xFFFF0000U) << 32),
        (uint64(0xFF000000U) << 32), uint64(0)
    };
    static const uint64 SHIFT_MASK[8] = {
        uint64(0), uint64(0x000000FFU), uint64(0x0000FFFFU), uint64(0x00FFFFFFU),
        uint64(0xFFFFFFFFU), (uint64(0x000000FFU) << 32) | uint64(0xFFFFFFFFU),
        (uint64(0x0000FFFFU) << 32) | uint64(0xFFFFFFFFU), (uint64(0x00FFFFFFU) << 32) | uint64(0xFFFFFFFFU)
    };
#endif

    uint64 r07 = uint64(LittleEndian::readLong64(reinterpret_cast<const kanzi::byte*>(&r2s[0])));
    uint8 c = uint8(r07);
    kanzi::byte* dst = &output._array[output._index];

    // decoding
    int i = 0;

    while (i < length) {
        int pos = buckets[c];
        const int end = bucketEnds[c];

        if (pos < end) {
            if (src[pos] == kanzi::byte(0)) {
                // Scan consecutive zeros in bucket c and emit runs of c in bulk
                int run = 1;

                if ((pos + 1 < end) && (src[pos + 1] == kanzi::byte(0))) {
                    run = 2;

                    while (pos + run + 8 <= end) {
                        const uint64 w = uint64(LittleEndian::readLong64(&src[pos + run]));

                        if (w != 0) {
                            run += Global::trailingZeros(w) >> 3;
                            break;
                        }

                        run += 8;
                    }

                    while ((pos + run < end) && (src[pos + run] == kanzi::byte(0)))
                        run++;
                }

                if ((run <= 8) && (i + 8 <= length)) {
#if (__cplusplus >= 201103L) || (defined(_MSVC_LANG) && _MSVC_LANG >= 201103L)
                    const uint64 c8 = uint64(c) * 0x0101010101010101ULL;
#else
                    const uint64 c8 = uint64(c) * ((uint64(0x01010101U) << 32) | uint64(0x01010101U));
#endif
                    memcpy(&dst[i], &c8, 8);
                }
                else {
                    memset(&dst[i], c, size_t(run));
                }

                i += run;
                pos += run;
                buckets[c] = pos;

                if (pos >= end) {
                    dst[i++] = kanzi::byte(c);

                    if (nbSymbols == 1)
                        continue;

                    nbSymbols--;
                    r07 = (r07 >> 8) | (uint64(r2s[8]) << 56);

                    if (nbSymbols > 8)
                        memmove(&r2s[8], &r2s[9], size_t(nbSymbols - 8));

                    c = uint8(r07);
                    continue;
                }
            }

            dst[i++] = kanzi::byte(c);
            const uint8 r = uint8(src[pos]);

            if (KANZI_UNLIKELY(int(r) >= nbSymbols))
                return false;

            buckets[c] = pos + 1;

            if (r < 8) {
                r07 = (r07 & KEEP_MASK[r]) | ((r07 >> 8) & SHIFT_MASK[r]) | (uint64(c) << (r << 3));
            }
            else {
                r07 = (r07 >> 8) | (uint64(r2s[8]) << 56);

                if (r > 8)
                    memmove(&r2s[8], &r2s[9], size_t(r - 8));

                r2s[r] = c;
            }

            c = uint8(r07);
        }
        else {
            dst[i++] = kanzi::byte(c);

            if (nbSymbols == 1)
                continue;

            nbSymbols--;
            r07 = (r07 >> 8) | (uint64(r2s[8]) << 56);

            if (nbSymbols > 8)
                memmove(&r2s[8], &r2s[9], size_t(nbSymbols - 8));

            c = uint8(r07);
        }
    }

    input._index += length;
    output._index += length;
    return true;
}

int SRT::preprocess(const uint freqs[], uint8 symbols[])
{
    int nbSymbols = 0;

    for (int i = 0; i < 256; i++) {
        if (freqs[i] == 0)
            continue;

        symbols[nbSymbols] = uint8(i);
        nbSymbols++;
    }

    int h = 4;

    while (h < nbSymbols)
        h = h * 3 + 1;

    do {
        h /= 3;

        for (int i = h; i < nbSymbols; i++) {
            uint8 t = symbols[i];
            int b;

            for (b = i - h; b >= 0; b -= h) {
                const int val = freqs[symbols[b]] - freqs[t];

                if ((val >= 0) && ((val != 0) || (t >= symbols[b])))
                   break;

                symbols[b + h] = symbols[b];
            }

            symbols[b + h] = t;
        }
    } while (h != 1);

    return nbSymbols;
}

int SRT::encodeHeader(const uint freqs[], kanzi::byte dst[])
{
    int dstIdx = 0;

    for (int i = 0; i < 256; i++) {
        uint f = freqs[i];

        if (f >= 128) {
            dst[dstIdx++] = kanzi::byte(0x80 | f);
            f >>= 7;

            if (f >= 128) {
                dst[dstIdx++] = kanzi::byte(0x80 | f);
                f >>= 7;

                if (f >= 128) {
                    dst[dstIdx++] = kanzi::byte(0x80 | f);
                    f >>= 7;

                    if (f >= 128) {
                        dst[dstIdx++] = kanzi::byte(0x80 | f);
                        f >>= 7;
                    }
                }
            }
        }

        dst[dstIdx++] = kanzi::byte(f);
    }

    return dstIdx;
}

int SRT::decodeHeader(const kanzi::byte src[], int srcEnd, uint freqs[])
{
    int srcIdx = 0;

    for (int i = 0; i < 256; i++) {
        uint res = 0;
        int shift = 0;

        // Frequencies are encoded as varints with up to 5 bytes.
        for (int j = 0; j < 5; j++) {
            if (srcIdx >= srcEnd)
                return -1;

            const uint val = uint(src[srcIdx++]);
            res |= ((val & 0x7F) << shift);

            if ((val & 0x80) == 0)
                break;

            if (j == 4)
                return -1;

            shift += 7;
        }

        freqs[i] = res;
    }

    return srcIdx;
}
