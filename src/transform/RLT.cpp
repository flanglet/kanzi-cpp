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
#include <stdexcept>

#include "RLT.hpp"
#include "../Global.hpp"
#include "../Memory.hpp"
#include "../util/strings.hpp"


using namespace kanzi;
using namespace std;


const int RLT::RUN_LEN_ENCODE1 = 224; // used to encode run length
const int RLT::RUN_LEN_ENCODE2 = (255 - RUN_LEN_ENCODE1) << 8; // used to encode run length
const int RLT::RUN_THRESHOLD = 3;
const int RLT::MAX_RUN = 0xFFFF + RUN_LEN_ENCODE2 + RUN_THRESHOLD - 1;
const int RLT::MAX_RUN8 = MAX_RUN - 8;
const int RLT::MIN_BLOCK_LENGTH = 16;
const kanzi::byte RLT::DEFAULT_ESCAPE = kanzi::byte(0xFB);


bool RLT::forward(SliceArray<kanzi::byte>& input, SliceArray<kanzi::byte>& output, int count)
{
    if (count == 0)
        return true;

    if (count < MIN_BLOCK_LENGTH)
        return false;

    if (!SliceArray<kanzi::byte>::isValid(input))
        throw invalid_argument("RLT: Invalid input block");

    if (!SliceArray<kanzi::byte>::isValid(output))
        throw invalid_argument("RLT: Invalid output block");

    if ((count > input._length - input._index) ||
        (output._length - output._index < getMaxEncodedLength(count)))
        return false;

    const kanzi::byte* src = &input._array[input._index];
    kanzi::byte* dst = &output._array[output._index];
    Global::DataType dt = Global::UNDEFINED;
    bool isTPAQ = false;

    if (_pCtx != nullptr) {
        dt = (Global::DataType) _pCtx->getInt("dataType", Global::UNDEFINED);

        if ((dt == Global::DNA) || (dt == Global::BASE64) || (dt == Global::UTF8))
            return false;

        string entropy = _pCtx->getString("entropy");
        transform(entropy.begin(), entropy.end(), entropy.begin(), safeToUpper);
        isTPAQ = (entropy == "TPAQ") || (entropy == "TPAQX");
    }

    uint freqs[256] = { 0 };
    Global::computeHistogram(&src[0], count, freqs);

    if (dt == Global::UNDEFINED) {
        dt = Global::detectSimpleType(count, freqs);

        if ((_pCtx != nullptr) && (dt != Global::UNDEFINED))
            _pCtx->putInt("dataType", dt);

        if ((dt == Global::DNA) || (dt == Global::BASE64) || (dt == Global::UTF8))
            return false;
    }

    int minRun = 4;

    if (isTPAQ == true) {
        uint binBytes = 0;
        uint maxFreq = 0;

        for (int i = 0; i < 256; i++) {
            if (freqs[i] > maxFreq)
                maxFreq = freqs[i];

            if (i >= 128)
                binBytes += freqs[i];
        }

        // Keep 4-byte runs as literals for TPAQ on text/structured data (binBytes < 12.5%)
        // and on heavily skewed blocks (maxFreq >= 50%); encode them on binaries.
        if ((binBytes < uint(count >> 3)) || (maxFreq >= uint(count >> 1)))
            minRun = 5;
    }

    int minIdx = 0;

    if (freqs[minIdx] > 0) {
        for (int i = 1; i < 256; i++) {
            if (freqs[i] < freqs[minIdx]) {
                minIdx = i;

                if (freqs[i] == 0)
                    break;
            }
        }
    }

    const kanzi::byte escape = kanzi::byte(minIdx);
    const bool hasEscape = (freqs[minIdx] > 0);

    int srcIdx = 0;
    int dstIdx = 0;
    const int srcEnd = count;
    const int srcEnd8 = srcEnd - 8;
    const int dstEnd = output._length - output._index;
    bool res = true;
    dst[dstIdx++] = escape;
    dst[dstIdx++] = kanzi::byte(minRun);

    const uint64 MASK_01_6 = (uint64(0x00000101u) << 32) | uint64(0x01010101u);
    const uint64 MASK_80_6 = (uint64(0x00008080u) << 32) | uint64(0x80808080u);
    const uint64 MASK_01_8 = (uint64(0x01010101u) << 32) | uint64(0x01010101u);
    const uint64 escMask = MASK_01_6 * uint64(uint8(escape));
    const uint64 runMask = (minRun == 5) ? uint64(0xFFFFFFFFu) : uint64(0x00FFFFFFu);

    // Main loop: load 8 bytes at a time and test whether the leading minRun bytes
    // are identical ((d1 & runMask) == 0). If not, copy 6 literal bytes at once
    // whenever the 6 leading positions contain no 3-byte repeat and no escape byte.
    if (hasEscape == false) {
        while (srcIdx < srcEnd8) {
            const uint64 x = uint64(LittleEndian::readLong64(&src[srcIdx]));
            const uint64 d1 = x ^ (x >> 8);

            if ((d1 & runMask) != 0) {
                const uint64 d2 = d1 | (d1 >> 8);
                const uint64 z = ((d2 - MASK_01_6) & ~d2) & MASK_80_6;

                if ((z == 0) && (dstIdx + 8 <= dstEnd)) {
                    LittleEndian::writeLong64(&dst[dstIdx], int64(x));
                    srcIdx += 6;
                    dstIdx += 6;
                    continue;
                }

                if (dstIdx >= dstEnd) {
                    res = false;
                    break;
                }

                dst[dstIdx++] = kanzi::byte(x & 0xFF);
                srcIdx++;
                continue;
            }

            const kanzi::byte cur = kanzi::byte(x & 0xFF);
            const uint64 v64 = MASK_01_8 * uint64(uint8(cur));
            const uint64 diff0 = x ^ v64;
            int run;

            if (diff0 != 0) {
                run = Global::trailingZeros(diff0) >> 3;
                srcIdx += run;
            }
            else {
                run = 8;
                srcIdx += 8;

                while ((run < MAX_RUN8) && (srcIdx <= srcEnd8)) {
                    const uint64 diff = uint64(LittleEndian::readLong64(&src[srcIdx])) ^ v64;

                    if (diff == 0) {
                        srcIdx += 8;
                        run += 8;
                    }
                    else {
                        const int n = Global::trailingZeros(diff) >> 3;
                        srcIdx += n;
                        run += n;
                        break;
                    }
                }

                while ((run < MAX_RUN) && (srcIdx < srcEnd) && (src[srcIdx] == cur)) {
                    srcIdx++;
                    run++;
                }
            }

            if (dstIdx + 6 >= dstEnd) {
                res = false;
                break;
            }

            dstIdx += emitRunLength(&dst[dstIdx], run, escape, cur);
        }
    }
    else {
        while (srcIdx < srcEnd8) {
            const uint64 x = uint64(LittleEndian::readLong64(&src[srcIdx]));
            const uint64 d1 = x ^ (x >> 8);

            if ((d1 & runMask) != 0) {
                const uint64 d2 = d1 | (d1 >> 8);
                const uint64 e = x ^ escMask;
                const uint64 z = (((d2 - MASK_01_6) & ~d2) | ((e - MASK_01_6) & ~e)) & MASK_80_6;

                if ((z == 0) && (dstIdx + 8 <= dstEnd)) {
                    LittleEndian::writeLong64(&dst[dstIdx], int64(x));
                    srcIdx += 6;
                    dstIdx += 6;
                    continue;
                }

                const kanzi::byte cur = kanzi::byte(x & 0xFF);

                if (cur != escape) {
                    if (dstIdx >= dstEnd) {
                        res = false;
                        break;
                    }

                    dst[dstIdx++] = cur;
                    srcIdx++;
                }
                else {
                    if (dstIdx + 2 >= dstEnd) {
                        res = false;
                        break;
                    }

                    dst[dstIdx++] = escape;
                    dst[dstIdx++] = kanzi::byte(0);
                    srcIdx++;
                }

                continue;
            }

            const kanzi::byte cur = kanzi::byte(x & 0xFF);
            const uint64 v64 = MASK_01_8 * uint64(uint8(cur));
            const uint64 diff0 = x ^ v64;
            int run;

            if (diff0 != 0) {
                run = Global::trailingZeros(diff0) >> 3;
                srcIdx += run;
            }
            else {
                run = 8;
                srcIdx += 8;

                while ((run < MAX_RUN8) && (srcIdx <= srcEnd8)) {
                    const uint64 diff = uint64(LittleEndian::readLong64(&src[srcIdx])) ^ v64;

                    if (diff == 0) {
                        srcIdx += 8;
                        run += 8;
                    }
                    else {
                        const int n = Global::trailingZeros(diff) >> 3;
                        srcIdx += n;
                        run += n;
                        break;
                    }
                }

                while ((run < MAX_RUN) && (srcIdx < srcEnd) && (src[srcIdx] == cur)) {
                    srcIdx++;
                    run++;
                }
            }

            if (dstIdx + 6 >= dstEnd) {
                res = false;
                break;
            }

            dstIdx += emitRunLength(&dst[dstIdx], run, escape, cur);
        }
    }

    if (res == true) {
        // Emit the last few bytes
        while (srcIdx < srcEnd) {
            const kanzi::byte cur = src[srcIdx++];
            int run = 1;

            while ((srcIdx < srcEnd) && (src[srcIdx] == cur)) {
                srcIdx++;
                run++;
            }

            if (run >= minRun) {
                if (dstIdx + 6 >= dstEnd) {
                    res = false;
                    break;
                }

                dstIdx += emitRunLength(&dst[dstIdx], run, escape, cur);
            }
            else if (cur != escape) {
                if (dstIdx + run >= dstEnd) {
                    res = false;
                    break;
                }

                while (run-- > 0)
                    dst[dstIdx++] = cur;
            }
            else {
                if (dstIdx + (2 * run) >= dstEnd) {
                    res = false;
                    break;
                }

                while (run-- > 0) {
                    dst[dstIdx++] = escape;
                    dst[dstIdx++] = kanzi::byte(0);
                }
            }
        }

        res &= (srcIdx == srcEnd);
    }

    input._index += srcIdx;
    output._index += dstIdx;
    // Require a stronger reduction (>= 3.1%) when every byte value is present so
    // literal escape pairs do not hurt downstream compression on binary/multimedia blocks.
    const int shift = (hasEscape == true) ? 5 : 10;
    const int maxDst = (srcIdx >= 1024) ? (srcIdx - (srcIdx >> shift)) : srcIdx;
    return res && (dstIdx < maxDst);
}

int RLT::emitRunLength(kanzi::byte dst[], int run, kanzi::byte escape, kanzi::byte val) {
    dst[0] = val;
    dst[1] = kanzi::byte(0);
    int dstIdx = (val == escape) ? 2 : 1;
    dst[dstIdx++] = escape;
    run -= RUN_THRESHOLD;

    // Encode run length
    if (run >= RUN_LEN_ENCODE1) {
        if (run < RUN_LEN_ENCODE2) {
            run -= RUN_LEN_ENCODE1;
            dst[dstIdx++] = kanzi::byte(RUN_LEN_ENCODE1 + (run >> 8));
        }
        else {
            run -= RUN_LEN_ENCODE2;
            dst[dstIdx++] = kanzi::byte(0xFF);
            dst[dstIdx++] = kanzi::byte(run >> 8);
        }
    }

    dst[dstIdx] = kanzi::byte(run);
    return dstIdx + 1;
}

bool RLT::inverse(SliceArray<kanzi::byte>& input, SliceArray<kanzi::byte>& output, int count)
{
    if (count == 0)
        return true;

    if (!SliceArray<kanzi::byte>::isValid(input))
        throw invalid_argument("RLT: Invalid input block");

    if (!SliceArray<kanzi::byte>::isValid(output))
        throw invalid_argument("RLT: Invalid output block");

    if ((count < 0) || (count > input._length - input._index))
        return false;

    const kanzi::byte* src = &input._array[input._index];
    kanzi::byte* dst = &output._array[output._index];
    int srcIdx = 0;
    int dstIdx = 0;
    const int srcEnd = srcIdx + count;
    const int dstEnd = output._length - output._index;
    bool res = true;
    const kanzi::byte escape = src[srcIdx++];

    // Older streams have no minimum field and allow runs of four.
    const int bsVersion = (_pCtx == nullptr) ? 8 : _pCtx->getInt("bsVersion", 8);
    int minRun = 4;

    if (bsVersion >= 8) {
        if (srcIdx >= srcEnd)
            return false;

        minRun = int(src[srcIdx++]);

        if ((minRun != 4) && (minRun != 5))
            return false;
    }

    if (srcIdx >= srcEnd)
        return false;

    if (src[srcIdx] == escape) {
        srcIdx++;

        if (srcIdx >= srcEnd)
            return false;

        // The data cannot start with a run but may start with an escape literal
        if (src[srcIdx] != kanzi::byte(0))
            return false;

        if (dstIdx >= dstEnd)
            return false;

        dst[dstIdx++] = escape;
        srcIdx++;
    }

    // Main loop
    while (srcIdx < srcEnd) {
        // Copy a span of literals in one operation. Escaped literals are
        // encoded as escape, 0, so the first escape always terminates the
        // current literal span.
        const byte* const esc = static_cast<const byte*>(
            std::memchr(&src[srcIdx], int(uint8(escape)), size_t(srcEnd - srcIdx)));
        const int literalLen = (esc == nullptr) ? (srcEnd - srcIdx) : int(esc - &src[srcIdx]);

        if (literalLen > 0) {
            if (literalLen > dstEnd - dstIdx) {
                res = false;
                break;
            }

            std::memcpy(&dst[dstIdx], &src[srcIdx], size_t(literalLen));
            srcIdx += literalLen;
            dstIdx += literalLen;
        }

        if (srcIdx >= srcEnd)
            break;

        // An escape marker was found
        srcIdx++;

        if (srcIdx >= srcEnd) {
            res = false;
            break;
        }

        int run = int(src[srcIdx++]);

        if (run == 0) {
            // Just an escape symbol, not a run
            if (dstIdx >= dstEnd) {
                  res = false;
                  break;
            }

            dst[dstIdx++] = escape;
            continue;
        }

        // Decode run length
        if (run == 0xFF) {
            if (srcIdx + 1 >= srcEnd) {
                  res = false;
                  break;
            }

            run = (int(src[srcIdx]) << 8) | int(src[srcIdx + 1]);
            srcIdx += 2;
            run += RUN_LEN_ENCODE2;
        }
        else if (run >= RUN_LEN_ENCODE1) {
            if (srcIdx >= srcEnd) {
                  res = false;
                  break;
            }

            run = ((run - RUN_LEN_ENCODE1) << 8) | int(src[srcIdx]);
            srcIdx++;
            run += RUN_LEN_ENCODE1;
        }

        run += (RUN_THRESHOLD - 1); // First literal already decoded

        if ((run < minRun - 1) || (run > dstEnd - dstIdx)) {
            res = false;
            break;
        }

        if (dstIdx == 0) {
            res = false;
            break;
        }

        memset(&dst[dstIdx], int(dst[dstIdx - 1]), size_t(run));
        dstIdx += run;
    }

    input._index += srcIdx;
    output._index += dstIdx;
    return res && (srcIdx == srcEnd);
}
