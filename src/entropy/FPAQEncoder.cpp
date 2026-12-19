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
#include "FPAQEncoder.hpp"
#include "EntropyUtils.hpp"

using namespace kanzi;
using namespace std;

const uint64 FPAQEncoder::TOP = 0x00FFFFFFFFFFFFFF;
const uint64 FPAQEncoder::MASK_0_24 = 0x0000000000FFFFFF;
const uint64 FPAQEncoder::MIN_RANGE = 0x0000000001000000;
const uint FPAQEncoder::DEFAULT_CHUNK_SIZE = 4 * 1024 * 1024;
const uint FPAQEncoder::MAX_BLOCK_SIZE = 1 << 30;
const int FPAQEncoder::PSCALE = 65536;


FPAQEncoder::FPAQEncoder(OutputBitStream& bitstream, Context* ctx)
    : _bitstream(bitstream)
    , _sba0(nullptr, 0)
    , _sba1(nullptr, 0)
    , _sba2(nullptr, 0)
    , _sba3(nullptr, 0)
{
    (void)ctx;
    reset();
}

FPAQEncoder::~FPAQEncoder()
{
    // Destructors must not replace an encoding error or terminate the process
    // while unwinding after a bitstream failure.
    try {
        _dispose();
    }
    catch (...) {
    }

    delete[] _sba0._array;
    delete[] _sba1._array;
    delete[] _sba2._array;
    delete[] _sba3._array;
}

void FPAQEncoder::ensureCapacity(SliceArray<kanzi::byte>& sba, uint required, uint preserve)
{
    if (int(required) <= sba._length)
        return;

    const uint curLen = uint(sba._length);
    const uint grownSize = curLen + max(curLen >> 2, uint(1 << 10));
    const uint newSize = max(required, max(grownSize, uint(1024)));
    kanzi::byte* buf = new kanzi::byte[newSize];

    if ((sba._array != nullptr) && (preserve > 0))
        memcpy(buf, sba._array, size_t(preserve));

    delete[] sba._array;
    sba._array = buf;
    sba._length = int(newSize);
}

bool FPAQEncoder::reset()
{
    _disposed = false;

    for (int k = 0; k < 4; k++) {
        for (int j = 0; j < 256; j++) {
            _probs[k][0][j] = PSCALE >> 1;
            _probs[k][1][j] = PSCALE >> 1;
            _probs[k][2][j] = PSCALE >> 1;
            _probs[k][3][j] = PSCALE >> 1;
        }
    }

    return true;
}

#define FPAQ_ENC_RENORM(lowV, rngV, cacheV, cszV, idxV, outV, capV, sbaV) \
    if (KANZI_UNLIKELY((rngV) < MIN_RANGE)) { \
        const uint32 carry_ = uint32((lowV) >> 56); \
        const uint32 top32_ = uint32((lowV) >> 24); \
        if (KANZI_LIKELY((top32_ != 0xFFFFFFFFU) || (carry_ != 0))) { \
            if (KANZI_UNLIKELY((idxV) + ((cszV) << 2) + 16 > (capV))) { \
                ensureCapacity((sbaV), (idxV) + ((cszV) << 2) + 16, (idxV)); \
                (outV) = (sbaV)._array; \
                (capV) = uint((sbaV)._length); \
            } \
            uint32 temp_ = (cacheV); \
            do { \
                BigEndian::writeInt32(&(outV)[idxV], int32(temp_ + carry_)); \
                (idxV) += 4; \
                temp_ = 0xFFFFFFFFU; \
            } while (--(cszV) != 0); \
            (cacheV) = top32_; \
        } \
        (cszV)++; \
        (lowV) = ((lowV) & MASK_0_24) << 32; \
        (rngV) <<= 32; \
    }

#define FPAQ_ENC_BIT_R(bExpr, cIdx, lowV, rngV, cacheV, cszV, pArr, rate, guard, idxV, outV, capV, sbaV) do { \
    const int b = (bExpr); \
    const int ci = (cIdx); \
    const int pr = int(pArr[ci]); \
    const uint64 bound = ((rngV) >> 16) * uint64(pr); \
    lowV = b ? lowV : (lowV + bound); \
    rngV = b ? bound : (rngV - bound); \
    pArr[ci] = uint16(pr - ((pr - ((PSCALE - (guard)) & -b)) >> (rate))); \
    FPAQ_ENC_RENORM(lowV, rngV, cacheV, cszV, idxV, outV, capV, sbaV); \
} while (0)

// V8 mixes adaptation rates by bit depth: faster (rate=5) on the upper 4 bits
// and steadier (rate=6) on the lower 4 bits.
#define FPAQ_ENC_BYTE_R56(valV, lowV, rngV, cacheV, cszV, pArr, idxV, outV, capV, sbaV) do { \
    const int bitsV = (valV) + 256; \
    FPAQ_ENC_BIT_R(((valV) >> 7) & 1, 1,          lowV, rngV, cacheV, cszV, pArr, 5, 32, idxV, outV, capV, sbaV); \
    FPAQ_ENC_BIT_R(((valV) >> 6) & 1, bitsV >> 7, lowV, rngV, cacheV, cszV, pArr, 5, 32, idxV, outV, capV, sbaV); \
    FPAQ_ENC_BIT_R(((valV) >> 5) & 1, bitsV >> 6, lowV, rngV, cacheV, cszV, pArr, 5, 32, idxV, outV, capV, sbaV); \
    FPAQ_ENC_BIT_R(((valV) >> 4) & 1, bitsV >> 5, lowV, rngV, cacheV, cszV, pArr, 5, 32, idxV, outV, capV, sbaV); \
    FPAQ_ENC_BIT_R(((valV) >> 3) & 1, bitsV >> 4, lowV, rngV, cacheV, cszV, pArr, 6, 64, idxV, outV, capV, sbaV); \
    FPAQ_ENC_BIT_R(((valV) >> 2) & 1, bitsV >> 3, lowV, rngV, cacheV, cszV, pArr, 6, 64, idxV, outV, capV, sbaV); \
    FPAQ_ENC_BIT_R(((valV) >> 1) & 1, bitsV >> 2, lowV, rngV, cacheV, cszV, pArr, 6, 64, idxV, outV, capV, sbaV); \
    FPAQ_ENC_BIT_R((valV) & 1,        bitsV >> 1, lowV, rngV, cacheV, cszV, pArr, 6, 64, idxV, outV, capV, sbaV); \
} while (0)

#define FPAQ_ENC_BIT_4L(shift, ctxShift, rate, guard) do { \
    FPAQ_ENC_BIT_R((val0 >> (shift)) & 1, bits0 >> (ctxShift), low0, rng0, cache0, csz0, pL0, rate, guard, idx0, out0, cap0, _sba0); \
    FPAQ_ENC_BIT_R((val1 >> (shift)) & 1, bits1 >> (ctxShift), low1, rng1, cache1, csz1, pL1, rate, guard, idx1, out1, cap1, _sba1); \
    FPAQ_ENC_BIT_R((val2 >> (shift)) & 1, bits2 >> (ctxShift), low2, rng2, cache2, csz2, pL2, rate, guard, idx2, out2, cap2, _sba2); \
    FPAQ_ENC_BIT_R((val3 >> (shift)) & 1, bits3 >> (ctxShift), low3, rng3, cache3, csz3, pL3, rate, guard, idx3, out3, cap3, _sba3); \
} while (0)

int FPAQEncoder::encode(const kanzi::byte block[], uint blkptr, uint count)
{
    if (count >= MAX_BLOCK_SIZE)
        throw invalid_argument("Invalid block size parameter (max is 1<<30)");

    uint startChunk = blkptr;
    const uint end = blkptr + count;
    const uint size = min(DEFAULT_CHUNK_SIZE, count);
    const uint quarterMax = (min(size, DEFAULT_CHUNK_SIZE) >> 2) + 3;
    const uint bufSize = max(quarterMax + max(quarterMax >> 3, uint(1 << 16)), uint(1024));
    ensureCapacity(_sba0, bufSize, 0);
    ensureCapacity(_sba1, bufSize, 0);
    ensureCapacity(_sba2, bufSize, 0);
    ensureCapacity(_sba3, bufSize, 0);

    // V8 splits each chunk into four contiguous quarter-lanes. Each lane has its
    // own 56-bit carry-propagating range coder and probability tables; tables
    // carry across chunks while lane ranges restart.
    while (startChunk < end) {
        const uint chunkSize = min(DEFAULT_CHUNK_SIZE, end - startChunk);
        const uint q = chunkSize >> 2;
        const uint endChunk = startChunk + chunkSize;
        uint64 low0 = 0, rng0 = TOP;
        uint64 low1 = 0, rng1 = TOP;
        uint64 low2 = 0, rng2 = TOP;
        uint64 low3 = 0, rng3 = TOP;
        uint32 cache0 = 0, cache1 = 0, cache2 = 0, cache3 = 0;
        uint32 csz0 = 1, csz1 = 1, csz2 = 1, csz3 = 1;
        uint idx0 = 0, idx1 = 0, idx2 = 0, idx3 = 0;
        uint cap0 = uint(_sba0._length), cap1 = uint(_sba1._length);
        uint cap2 = uint(_sba2._length), cap3 = uint(_sba3._length);
        kanzi::byte* out0 = _sba0._array;
        kanzi::byte* out1 = _sba1._array;
        kanzi::byte* out2 = _sba2._array;
        kanzi::byte* out3 = _sba3._array;
        uint16* pL0 = _probs[0][0];
        uint16* pL1 = _probs[1][0];
        uint16* pL2 = _probs[2][0];
        uint16* pL3 = _probs[3][0];
        const uint start0 = startChunk;
        const uint start1 = start0 + q;
        const uint start2 = start1 + q;
        const uint start3 = start2 + q;

        // Encode every byte through the adaptive bit model.
        for (uint i = 0; i < q; i++) {
            const int val0 = int(block[start0 + i]);
            const int val1 = int(block[start1 + i]);
            const int val2 = int(block[start2 + i]);
            const int val3 = int(block[start3 + i]);
            const int bits0 = val0 + 256;
            const int bits1 = val1 + 256;
            const int bits2 = val2 + 256;
            const int bits3 = val3 + 256;
            FPAQ_ENC_BIT_4L(7, 8, 5, 32);
            FPAQ_ENC_BIT_4L(6, 7, 5, 32);
            FPAQ_ENC_BIT_4L(5, 6, 5, 32);
            FPAQ_ENC_BIT_4L(4, 5, 5, 32);
            FPAQ_ENC_BIT_4L(3, 4, 6, 64);
            FPAQ_ENC_BIT_4L(2, 3, 6, 64);
            FPAQ_ENC_BIT_4L(1, 2, 6, 64);
            FPAQ_ENC_BIT_4L(0, 1, 6, 64);
            pL0 = _probs[0][val0 >> 6];
            pL1 = _probs[1][val1 >> 6];
            pL2 = _probs[2][val2 >> 6];
            pL3 = _probs[3][val3 >> 6];
        }

        // A chunk size not divisible by 4 leaves 1..3 trailing bytes in lane 3.
        for (uint k = startChunk + (q << 2); k < endChunk; k++) {
            const int val = int(block[k]);
            FPAQ_ENC_BYTE_R56(val, low3, rng3, cache3, csz3, pL3, idx3, out3, cap3, _sba3);
            pL3 = _probs[3][val >> 6];
        }

        // Flush each lane's pending carry cache and final 7-byte range state.
        // The initial dummy cache word at offset 0 is always 0 and omitted.
        SliceArray<kanzi::byte>* laneSbas[4] = { &_sba0, &_sba1, &_sba2, &_sba3 };
        uint* laneIdx[4] = { &idx0, &idx1, &idx2, &idx3 };
        const uint laneCap[4] = { cap0, cap1, cap2, cap3 };
        kanzi::byte* laneOut[4] = { out0, out1, out2, out3 };
        const uint64 laneLow[4] = { low0, low1, low2, low3 };
        const uint32 laneCache[4] = { cache0, cache1, cache2, cache3 };
        uint32 laneCsz[4] = { csz0, csz1, csz2, csz3 };

        for (int l = 0; l < 4; l++) {
            uint idx = *laneIdx[l];
            const uint need = idx + (laneCsz[l] << 2) + 16;

            if (need > laneCap[l]) {
                ensureCapacity(*laneSbas[l], need, idx);
                laneOut[l] = laneSbas[l]->_array;
            }

            const uint32 carry = uint32(laneLow[l] >> 56);
            const uint32 top32 = uint32(laneLow[l] >> 24);
            uint32 temp = laneCache[l];

            do {
                BigEndian::writeInt32(&laneOut[l][idx], int32(temp + carry));
                idx += 4;
                temp = 0xFFFFFFFFU;
            } while (--laneCsz[l] != 0);

            BigEndian::writeInt32(&laneOut[l][idx], int32(top32));
            idx += 4;
            laneOut[l][idx++] = kanzi::byte(laneLow[l] >> 16);
            laneOut[l][idx++] = kanzi::byte(laneLow[l] >> 8);
            laneOut[l][idx++] = kanzi::byte(laneLow[l]);
            *laneIdx[l] = idx - 4;
        }

        // Store the total payload size, first 3 lane sizes, then all 4 lanes.
        const uint total = idx0 + idx1 + idx2 + idx3;
        EntropyUtils::writeVarInt(_bitstream, uint32(total));
        EntropyUtils::writeVarInt(_bitstream, uint32(idx0));
        EntropyUtils::writeVarInt(_bitstream, uint32(idx1));
        EntropyUtils::writeVarInt(_bitstream, uint32(idx2));
        _bitstream.writeBits(_sba0._array + 4, 8 * idx0);
        _bitstream.writeBits(_sba1._array + 4, 8 * idx1);
        _bitstream.writeBits(_sba2._array + 4, 8 * idx2);
        _bitstream.writeBits(_sba3._array + 4, 8 * idx3);
        startChunk = endChunk;
    }

    return count;
}

void FPAQEncoder::_dispose()
{
    if (_disposed == true)
        return;

    _disposed = true;
}

#undef FPAQ_ENC_BIT_4L
#undef FPAQ_ENC_BYTE_R56
#undef FPAQ_ENC_BIT_R
#undef FPAQ_ENC_RENORM
