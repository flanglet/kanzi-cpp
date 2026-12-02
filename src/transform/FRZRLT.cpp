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
#include "FRZRLT.hpp"

using namespace kanzi;
using namespace std;


FRZRLT::FRZRLT()
{
}

FRZRLT::FRZRLT(Context&)
{
}

FRZRLT::~FRZRLT()
{
}

int FRZRLT::getMaxEncodedLength(int srcLen) const
{
    return srcLen;
}

bool FRZRLT::forward(SliceArray<kanzi::byte>& input, SliceArray<kanzi::byte>& output, int length)
{
    if (length < 0)
        return false;

    if (length == 0)
        return true;

    if (!SliceArray<kanzi::byte>::isValid(input))
        throw invalid_argument("FRZRLT: Invalid input block");

    if (!SliceArray<kanzi::byte>::isValid(output))
        throw invalid_argument("FRZRLT: Invalid output block");

    if (length > input._length - input._index)
        return false;

    if (output._length - output._index < getMaxEncodedLength(length))
        return false;

    const kanzi::byte* src = &input._array[input._index];
    kanzi::byte* dst = &output._array[output._index];
    uint srcIdx = 0;
    uint dstIdx = 0;
    const uint srcEnd = uint(length);
    // Reject expansion so TransformSequence can skip the stage when ineffective.
    const uint dstEnd = uint(length);
    bool res = true;

    // Bijective rank/symbol tables: r2s[r] holds symbol at rank r, s2r[c] holds rank of c.
    uint8 r2s[256];
    uint8 s2r[256];

    for (int i = 0; i < 256; i++) {
        r2s[i] = uint8(i);
        s2r[i] = uint8(i);
    }

    while (srcIdx < srcEnd) {
        const uint8 c0 = r2s[0];

        // Fast path for rank-0 runs: repeated occurrences of r2s[0] leave rank tables unchanged.
        if (uint8(src[srcIdx]) == c0) {
            uint runLength = 1;

            // Only enter the 64-bit word scan for runs of length >= 2 to avoid overhead on length-1 runs.
            if ((srcIdx + 1 < srcEnd) && (uint8(src[srcIdx + 1]) == c0)) {
                runLength = 2;
#if (__cplusplus >= 201103L) || (defined(_MSVC_LANG) && _MSVC_LANG >= 201103L)
                const uint64 c0_8 = uint64(c0) * 0x0101010101010101ULL;
#else
                const uint64 c0_8 = uint64(c0) * ((uint64(0x01010101U) << 32) | uint64(0x01010101U));
#endif

                while (srcIdx + runLength + 8 <= srcEnd) {
                    const uint64 w = uint64(LittleEndian::readLong64(&src[srcIdx + runLength])) ^ c0_8;

                    if (w != 0) {
                        runLength += uint(Global::trailingZeros(w) >> 3);
                        break;
                    }

                    runLength += 8;
                }

                while ((srcIdx + runLength < srcEnd) && (uint8(src[srcIdx + runLength]) == c0))
                    runLength++;
            }

            srcIdx += runLength;

            // Fast emit for 1-byte run codes (length 1 -> 0, length 2 -> 1).
            if (runLength <= 2) {
                if (KANZI_UNLIKELY(dstIdx >= dstEnd)) {
                    res = false;
                    break;
                }

                dst[dstIdx++] = kanzi::byte(runLength - 1);
                continue;
            }

            // Encode runLength in base-2: emit bits of (runLength + 1) except the MSB.
            runLength++;
            uint log = uint(Global::_log2(uint32(runLength)));

            if (KANZI_UNLIKELY(log > dstEnd - dstIdx)) {
                res = false;
                break;
            }

            while (log >= 4) {
                const uint32 w = (uint32(((runLength >> (log - 1)) & 1) << 24) |
                                  uint32(((runLength >> (log - 2)) & 1) << 16) |
                                  uint32(((runLength >> (log - 3)) & 1) << 8)  |
                                  uint32( (runLength >> (log - 4)) & 1));
                BigEndian::writeInt32(&dst[dstIdx], int32(w));
                dstIdx += 4;
                log -= 4;
            }

            while (log > 0) {
                log--;
                dst[dstIdx++] = kanzi::byte((runLength >> log) & 1);
            }

            continue;
        }

        // Non-zero rank: encode r in [1..253] as (r + 1), or escape r in [254..255] via 0xFF.
        const uint8 c = uint8(src[srcIdx]);
        const int r = int(s2r[c]);
        const uint needed = (r >= 0xFE) ? uint(2) : uint(1);

        if (KANZI_UNLIKELY(needed > dstEnd - dstIdx)) {
            res = false;
            break;
        }

        if (r >= 0xFE) {
            dst[dstIdx] = kanzi::byte(0xFF);
            dst[dstIdx + 1] = kanzi::byte(r - 0xFE);
            dstIdx += 2;
        }
        else {
            dst[dstIdx++] = kanzi::byte(r + 1);
        }

        srcIdx++;

        // Move-Quarter update: promote c from rank r to pos = r >> 2 (r = 1..3 go to rank 0).
        const int pos = r >> 2;

        for (int k = r; k > pos; k--) {
            const uint8 prev = r2s[k - 1];
            r2s[k] = prev;
            s2r[prev] = uint8(k);
        }

        r2s[pos] = c;
        s2r[c] = uint8(pos);
    }

    input._index += srcIdx;
    output._index += dstIdx;
    return res && (srcIdx == srcEnd);
}

bool FRZRLT::inverse(SliceArray<kanzi::byte>& input, SliceArray<kanzi::byte>& output, int length)
{
    if (length < 0)
        return false;

    if (length == 0)
        return true;

    if (!SliceArray<kanzi::byte>::isValid(input))
        throw invalid_argument("FRZRLT: Invalid input block");

    if (!SliceArray<kanzi::byte>::isValid(output))
        throw invalid_argument("FRZRLT: Invalid output block");

    if (length > input._length - input._index)
        return false;

    const kanzi::byte* src = &input._array[input._index];
    kanzi::byte* dst = &output._array[output._index];
    uint srcIdx = 0;
    uint dstIdx = 0;
    const uint srcEnd = uint(length);
    const uint dstEnd = uint(output._length - output._index);

    // Inverse only needs r2s[256] (s2r is not required when decoding ranks).
    uint8 r2s[256];

    for (int i = 0; i < 256; i++)
        r2s[i] = uint8(i);

    while (srcIdx < srcEnd) {
        uint val = uint(src[srcIdx]);

        // Decode zero-run codes (bytes 0 and 1) directly as repeated emissions of r2s[0].
        if (val <= 1) {
            const uint8 c0 = r2s[0];

            // Fast path for 1-byte zero-run codes (length 1 or 2) followed by a non-zero rank byte.
            if ((srcIdx + 1 < srcEnd) && (uint(src[srcIdx + 1]) > 1)) {
                const uint rl = 1 + val;

                if (KANZI_UNLIKELY(rl > dstEnd - dstIdx))
                    return false;

                dst[dstIdx] = kanzi::byte(c0);

                if (val != 0)
                    dst[dstIdx + 1] = kanzi::byte(c0);

                dstIdx += rl;
                srcIdx++;
                val = uint(src[srcIdx]);
            }
            else {
                // Multi-byte bijective base-2 run length: reconstruct (runLength + 1) with forced MSB = 1.
                uint runLength = 1;

                do {
                    runLength += runLength + val;

                    if (KANZI_UNLIKELY(runLength - 1 > dstEnd - dstIdx))
                        return false;

                    srcIdx++;

                    if (srcIdx >= srcEnd)
                        break;

                    val = uint(src[srcIdx]);
                } while (val <= 1);

                runLength--;

                if (runLength > 0) {
                    if (KANZI_UNLIKELY(runLength > dstEnd - dstIdx))
                        return false;

                    memset(&dst[dstIdx], c0, size_t(runLength));
                    dstIdx += runLength;
                }

                if (srcIdx >= srcEnd)
                    break;
            }
        }

        // Decode non-zero rank symbol.
        if (KANZI_UNLIKELY(dstIdx >= dstEnd))
            return false;

        int r;

        if (val == 0xFF) {
            srcIdx++;

            if (KANZI_UNLIKELY(srcIdx >= srcEnd))
                return false;

            const uint ext = uint(src[srcIdx++]);

            if (KANZI_UNLIKELY(ext > 1))
                return false;

            r = 0xFE + int(ext);
        }
        else {
            r = int(val) - 1;
            srcIdx++;
        }

        const uint8 c = r2s[r];
        dst[dstIdx++] = kanzi::byte(c);

        // Move-Quarter update: shift r2s[pos..r-1] right by 1 without s2r updates.
        const int pos = r >> 2;
        const int shiftLen = r - pos;

        if (shiftLen <= 8) {
            for (int k = r; k > pos; k--)
                r2s[k] = r2s[k - 1];
        }
        else {
            memmove(&r2s[pos + 1], &r2s[pos], size_t(shiftLen));
        }

        r2s[pos] = c;
    }

    input._index += srcIdx;
    output._index += dstIdx;
    return srcIdx == srcEnd;
}
