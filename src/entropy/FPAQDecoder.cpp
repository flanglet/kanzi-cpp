/*
Copyright 2011-2026 Frederic Langlet
Licensed under the Apache License, Version 2.0 (the "License");
you may not use this file except in compliance with the License.
You may obtain a copy of the License at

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
#include "FPAQDecoder.hpp"
#include "EntropyUtils.hpp"
#include "../BitStreamException.hpp"

using namespace kanzi;
using namespace std;


const uint64 FPAQDecoder::TOP = 0x00FFFFFFFFFFFFFF;
const uint64 FPAQDecoder::MASK_0_56 = 0x00FFFFFFFFFFFFFF;
const uint64 FPAQDecoder::MASK_0_32 = 0x00000000FFFFFFFF;
const uint64 FPAQDecoder::MIN_RANGE = 0x0000000001000000;
const uint FPAQDecoder::DEFAULT_CHUNK_SIZE = 4 * 1024 * 1024;
const uint FPAQDecoder::MAX_BLOCK_SIZE = 1 << 30;
const int FPAQDecoder::PSCALE = 65536;

struct FpaqLanePtr {
    const kanzi::byte* in;
    const kanzi::byte* end;
};

static inline uint64 slowRenorm(uint64 current, FpaqLanePtr& lp)
{
    if (KANZI_UNLIKELY(lp.end - lp.in < 4))
        throw BitStreamException("Invalid bitstream: FPAQ payload underrun",
            BitStreamException::INVALID_STREAM);

#if (__cplusplus >= 201103L) || (defined(_MSVC_LANG) && _MSVC_LANG >= 201103L)
    const uint64 val = uint64(BigEndian::readInt32(lp.in)) & 0xFFFFFFFFULL;
#else
    const uint64 val = uint64(uint32(BigEndian::readInt32(lp.in)));
#endif
    lp.in += 4;
#if (__cplusplus >= 201103L) || (defined(_MSVC_LANG) && _MSVC_LANG >= 201103L)
    return ((current << 32) | val) & 0x00FFFFFFFFFFFFFFULL;
#else
    const uint64 mask = (uint64(0x00FFFFFFU) << 32) | uint64(0xFFFFFFFFU);
    return ((current << 32) | val) & mask;
#endif
}

static inline uint64 readLaneSeed(const kanzi::byte* p)
{
    return (uint64(uint32(BigEndian::readInt32(p))) << 24) |
           (uint64(p[4]) << 16) | (uint64(p[5]) << 8) | uint64(p[6]);
}

FPAQDecoder::FPAQDecoder(InputBitStream& bitstream, Context* ctx)
    : _bitstream(bitstream)
    , _sba(nullptr, 0)
    , _bsVersion((ctx == nullptr) ? 8 : ctx->getInt("bsVersion", 8))
{
    reset();
}

FPAQDecoder::~FPAQDecoder()
{
    _dispose();
    delete[] _sba._array;
}

void FPAQDecoder::ensureCapacity(uint required)
{
    if (int(required) <= _sba._length)
        return;

    const uint curLen = uint(_sba._length);
    const uint grownSize = curLen + max(curLen >> 2, uint(1 << 10));
    const uint newSize = max(required, max(grownSize, uint(1024)));
    kanzi::byte* buf = new kanzi::byte[newSize];
    delete[] _sba._array;
    _sba._array = buf;
    _sba._length = int(newSize);
}

bool FPAQDecoder::reset()
{
    _low = 0;
    _high = TOP;
    _current = 0;
    _ctx = 1;
    _bufLimit = 0;
    _index = 0;

    for (int k = 0; k < 4; k++) {
        for (int j = 0; j < 256; j++) {
            _probs[k][0][j] = PSCALE >> 1;
            _probs[k][1][j] = PSCALE >> 1;
            _probs[k][2][j] = PSCALE >> 1;
            _probs[k][3][j] = PSCALE >> 1;
        }
    }

    _p = _probs[0][0];
    return true;
}

#define FPAQ_DEC_RENORM(lowV, highV, curV, k) \
    if (KANZI_UNLIKELY(((lowV ^ highV) >> 24) == 0)) { \
        lowV = (lowV << 32) & MASK_0_56; \
        highV = ((highV << 32) | MASK_0_32) & MASK_0_56; \
        curV = slowRenorm(curV, lp[k]); \
    }

#define FPAQ_DEC_BIT_R(lowV, highV, curV, pArr, ctxV, rate, guard, k) do { \
    const int prob = int(pArr[ctxV]); \
    const uint64 split = ((((highV - lowV) >> 8) * uint64(prob)) >> 8) + lowV; \
    const int bit = (split >= curV) ? 1 : 0; \
    highV = bit ? split : highV; \
    lowV = bit ? lowV : split + 1; \
    pArr[ctxV] = uint16(prob - ((prob - ((PSCALE - (guard)) & -bit)) >> (rate))); \
    ctxV = (ctxV << 1) | bit; \
    FPAQ_DEC_RENORM(lowV, highV, curV, k); \
} while (0)

#define FPAQ_DEC_BYTE_R(outByte, lowV, highV, curV, pArr, rate, guard, k) do { \
    int ctxB = 1; \
    FPAQ_DEC_BIT_R(lowV, highV, curV, pArr, ctxB, rate, guard, k); \
    FPAQ_DEC_BIT_R(lowV, highV, curV, pArr, ctxB, rate, guard, k); \
    FPAQ_DEC_BIT_R(lowV, highV, curV, pArr, ctxB, rate, guard, k); \
    FPAQ_DEC_BIT_R(lowV, highV, curV, pArr, ctxB, rate, guard, k); \
    FPAQ_DEC_BIT_R(lowV, highV, curV, pArr, ctxB, rate, guard, k); \
    FPAQ_DEC_BIT_R(lowV, highV, curV, pArr, ctxB, rate, guard, k); \
    FPAQ_DEC_BIT_R(lowV, highV, curV, pArr, ctxB, rate, guard, k); \
    FPAQ_DEC_BIT_R(lowV, highV, curV, pArr, ctxB, rate, guard, k); \
    outByte = ctxB & 0xFF; \
} while (0)

#define FPAQ_DEC_RENORM_V8(rngV, codeV, k) \
    if (KANZI_UNLIKELY((rngV) < MIN_RANGE)) { \
        (rngV) <<= 32; \
        (codeV) = ((codeV) << 32) | uint64(uint32(BigEndian::readInt32(lp[k].in))); \
        lp[k].in += 4; \
    }

#define FPAQ_DEC_BIT_V8(rngV, codeV, pArr, ctxV, rate, guard, k) do { \
    const int prob = int(pArr[ctxV]); \
    const uint64 bound = ((rngV) >> 16) * uint64(prob); \
    const int bit = ((codeV) < bound) ? 1 : 0; \
    codeV = bit ? codeV : (codeV - bound); \
    rngV = bit ? bound : (rngV - bound); \
    pArr[ctxV] = uint16(prob - ((prob - ((PSCALE - (guard)) & -bit)) >> (rate))); \
    ctxV = (ctxV << 1) | bit; \
    FPAQ_DEC_RENORM_V8(rngV, codeV, k); \
} while (0)

#define FPAQ_DEC_BYTE_R56(outByte, rngV, codeV, pArr, k) do { \
    int ctxB = 1; \
    FPAQ_DEC_BIT_V8(rngV, codeV, pArr, ctxB, 5, 32, k); \
    FPAQ_DEC_BIT_V8(rngV, codeV, pArr, ctxB, 5, 32, k); \
    FPAQ_DEC_BIT_V8(rngV, codeV, pArr, ctxB, 5, 32, k); \
    FPAQ_DEC_BIT_V8(rngV, codeV, pArr, ctxB, 5, 32, k); \
    FPAQ_DEC_BIT_V8(rngV, codeV, pArr, ctxB, 6, 64, k); \
    FPAQ_DEC_BIT_V8(rngV, codeV, pArr, ctxB, 6, 64, k); \
    FPAQ_DEC_BIT_V8(rngV, codeV, pArr, ctxB, 6, 64, k); \
    FPAQ_DEC_BIT_V8(rngV, codeV, pArr, ctxB, 6, 64, k); \
    outByte = ctxB & 0xFF; \
} while (0)

#define FPAQ_DEC_BIT_4L(rate, guard) do { \
    FPAQ_DEC_BIT_V8(rng0, code0, pL0, ctx0, rate, guard, 0); \
    FPAQ_DEC_BIT_V8(rng1, code1, pL1, ctx1, rate, guard, 1); \
    FPAQ_DEC_BIT_V8(rng2, code2, pL2, ctx2, rate, guard, 2); \
    FPAQ_DEC_BIT_V8(rng3, code3, pL3, ctx3, rate, guard, 3); \
} while (0)

int FPAQDecoder::decode(kanzi::byte block[], uint blkptr, uint count)
{
    if (count >= MAX_BLOCK_SIZE)
        throw invalid_argument("Invalid block size parameter (max is 1<<30)");

    uint startChunk = blkptr;
    const uint end = blkptr + count;

    if (_bsVersion < 8) {
        // V7 continues the range and probability state across chunks. Each
        // chunk starts in probability context zero and has its own payload.
        while (startChunk < end) {
            const uint chunkSize = min(DEFAULT_CHUNK_SIZE, end - startChunk);
            const uint szBytes = uint(EntropyUtils::readVarInt(_bitstream));

            // A payload belongs to one chunk, not to the whole block.  Besides
            // preventing excessive allocations, this keeps the bit count below
            // the range where '8 * szBytes' could overflow.
            if (uint64(szBytes) > (uint64(chunkSize) << 1))
                return 0;

            ensureCapacity(szBytes);
            _current = _bitstream.readBits(56);

            // A zero-byte payload needs no buffer read; the range seed was
            // still read from the bitstream above.
            if (szBytes != 0)
                _bitstream.readBits(_sba._array, szBytes << 3);

            _bufLimit = szBytes;
            _index = 0;
            const uint endChunk = startChunk + chunkSize;
            _p = _probs[0][0];

            // Keep range and context state local across the bit updates.
            uint64 low = _low;
            uint64 high = _high;
            uint64 current = _current;
            uint16* p = _p;
            const kanzi::byte* buf = szBytes ? _sba._array : 0;
            FpaqLanePtr lp[1];
            lp[0].in = buf;
            lp[0].end = buf ? buf + szBytes : 0;

            for (uint i = startChunk; i < endChunk; i++) {
                int bv = 0;
                FPAQ_DEC_BYTE_R(bv, low, high, current, p, 6, 64, 0);
                block[i] = kanzi::byte(bv);
                p = _probs[0][bv >> 6];
            }

            _index = uint(lp[0].in - buf);

            // Reject a chunk whose declared payload was not fully consumed.
            if (_index != szBytes)
                return 0;

            _low = low;
            _high = high;
            _current = current;
            _ctx = 256 | int(uint8(block[endChunk - 1]));
            _p = p;
            startChunk = endChunk;
        }

        return count;
    }

    // V8 stores four independently range-coded quarter-lanes per chunk. Their
    // probability tables persist across chunks, while lane ranges restart.
    while (startChunk < end) {
        const uint chunkSize = min(DEFAULT_CHUNK_SIZE, end - startChunk);
        const uint total = uint(EntropyUtils::readVarInt(_bitstream));

        // All four lanes need seven initial bytes. Bound the declared payload
        // before allocating or converting its size to a bit count.
        if ((total < 28) || (uint64(total) > (uint64(chunkSize) << 1) + 28))
            return 0;

        const uint sz0 = uint(EntropyUtils::readVarInt(_bitstream));

        if ((sz0 < 7) || (sz0 > total - 21))
            return 0;

        const uint sz1 = uint(EntropyUtils::readVarInt(_bitstream));

        if ((sz1 < 7) || (sz1 > total - sz0 - 14))
            return 0;

        const uint sz2 = uint(EntropyUtils::readVarInt(_bitstream));

        if ((sz2 < 7) || (sz2 > total - sz0 - sz1 - 7))
            return 0;

        const uint sz3 = total - sz0 - sz1 - sz2;

        // Split the payload using the declared lane sizes. Each lane starts
        // with the seven bytes that initialize its range-coder value. Pad 32
        // zero guard bytes past the payload so per-byte underrun checks cannot
        // read out of bounds within a single byte of bits.
        ensureCapacity(total + 32);
        _bitstream.readBits(_sba._array, total << 3);
        memset(&_sba._array[total], 0, 32);
        const kanzi::byte* ptr = _sba._array;
        const uint q = chunkSize >> 2;
        const uint endChunk = startChunk + chunkSize;
        const uint laneSz[4] = { sz0, sz1, sz2, sz3 };
        FpaqLanePtr lp[4];
        uint64 curSeed[4];

        for (int l = 0; l < 4; l++) {
            lp[l].in = ptr + 7;
            lp[l].end = ptr + laneSz[l];
            curSeed[l] = readLaneSeed(ptr);
            ptr += laneSz[l];
        }

        uint64 rng0 = TOP, code0 = curSeed[0];
        uint64 rng1 = TOP, code1 = curSeed[1];
        uint64 rng2 = TOP, code2 = curSeed[2];
        uint64 rng3 = TOP, code3 = curSeed[3];
        uint16* pL0 = _probs[0][0];
        uint16* pL1 = _probs[1][0];
        uint16* pL2 = _probs[2][0];
        uint16* pL3 = _probs[3][0];
        const uint start0 = startChunk;
        const uint start1 = start0 + q;
        const uint start2 = start1 + q;
        const uint start3 = start2 + q;

        // Decode the corresponding bytes of all four quarters together.
        for (uint i = 0; i < q; i++) {
            int ctx0 = 1, ctx1 = 1, ctx2 = 1, ctx3 = 1;
            FPAQ_DEC_BIT_4L(5, 32);
            FPAQ_DEC_BIT_4L(5, 32);
            FPAQ_DEC_BIT_4L(5, 32);
            FPAQ_DEC_BIT_4L(5, 32);
            FPAQ_DEC_BIT_4L(6, 64);
            FPAQ_DEC_BIT_4L(6, 64);
            FPAQ_DEC_BIT_4L(6, 64);
            FPAQ_DEC_BIT_4L(6, 64);
            const int bv0 = ctx0 & 0xFF;
            const int bv1 = ctx1 & 0xFF;
            const int bv2 = ctx2 & 0xFF;
            const int bv3 = ctx3 & 0xFF;
            block[start0 + i] = kanzi::byte(bv0);
            block[start1 + i] = kanzi::byte(bv1);
            block[start2 + i] = kanzi::byte(bv2);
            block[start3 + i] = kanzi::byte(bv3);
            pL0 = _probs[0][bv0 >> 6];
            pL1 = _probs[1][bv1 >> 6];
            pL2 = _probs[2][bv2 >> 6];
            pL3 = _probs[3][bv3 >> 6];

            if (KANZI_UNLIKELY((lp[0].in > lp[0].end) || (lp[1].in > lp[1].end) ||
                               (lp[2].in > lp[2].end) || (lp[3].in > lp[3].end)))
                throw BitStreamException("Invalid bitstream: FPAQ payload underrun",
                    BitStreamException::INVALID_STREAM);
        }

        // Decode up to three trailing bytes in lane 3.
        for (uint k = startChunk + (q << 2); k < endChunk; k++) {
            int bv = 0;
            FPAQ_DEC_BYTE_R56(bv, rng3, code3, pL3, 3);
            block[k] = kanzi::byte(bv);
            pL3 = _probs[3][bv >> 6];
        }

        // A valid chunk consumes exactly the declared bytes of all four lanes.
        if ((lp[0].in != lp[0].end) || (lp[1].in != lp[1].end) ||
            (lp[2].in != lp[2].end) || (lp[3].in != lp[3].end))
            return 0;

        startChunk = endChunk;
    }

    return count;
}

#undef FPAQ_DEC_BIT_4L
#undef FPAQ_DEC_BYTE_R56
#undef FPAQ_DEC_BIT_V8
#undef FPAQ_DEC_RENORM_V8
#undef FPAQ_DEC_BYTE_R
#undef FPAQ_DEC_BIT_R
#undef FPAQ_DEC_RENORM
