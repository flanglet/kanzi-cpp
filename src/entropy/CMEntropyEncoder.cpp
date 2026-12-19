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
#include <stdexcept>
#include "CMEntropyEncoder.hpp"
#include "EntropyUtils.hpp"
#include "../Memory.hpp"

using namespace kanzi;
using namespace std;

CMEntropyEncoder::CMEntropyEncoder(OutputBitStream& bitstream, Context* ctx)
    : _model(ctx), _bitstream(bitstream),
      _disposed(false), _sba(nullptr, 0)
{
}


CMEntropyEncoder::~CMEntropyEncoder()
{
    try {
        _dispose();
    }
    catch (...) {
    }

    if (_sba._array != nullptr)
        delete[] _sba._array;
}


void CMEntropyEncoder::ensureCapacity(int required)
{
    if (required <= _sba._length)
        return;

    const int grownSize = _sba._length + max(_sba._length >> 2, 1 << 10);
    const int newSize = max(required, max(grownSize, 1024));
    byte* buf = new byte[newSize];

    if ((_sba._array != nullptr) && (_sba._index > 0))
        memcpy(buf, _sba._array, size_t(_sba._index));

    delete[] _sba._array;
    _sba._array = buf;
    _sba._length = newSize;
}


int CMEntropyEncoder::encode(const byte block[], uint blkptr, uint count)
{
    if (count >= MAX_BLOCK_SIZE)
        throw invalid_argument("Invalid block size parameter (max is 1<<30)");

    uint startChunk = blkptr;
    const uint end = blkptr + count;
    uint length = max(count, 64u);

    if (length >= MAX_CHUNK_SIZE)
        length = (length / 8 < MAX_CHUNK_SIZE) ? count >> 3 : count >> 4;

    const uint extra = max(length >> 3, min(length, uint(1 << 16)));
    ensureCapacity(int(min(uint64(length) + uint64(extra), uint64(0x7FFFFFFF))));

    while (startChunk < end) {
        const uint chunkSize = min(length, end - startChunk);
        const uint endChunk = startChunk + chunkSize;
        _sba._index = 0;

        int c1, c2, runMask;
        _model.loadToLocals(c1, c2, runMask);
        uint64 low = 0;
        uint64 range = TOP;
        uint32 cache = 0;
        uint32 csz = 1;
        byte* out = _sba._array;
        int outIdx = _sba._index;
        int outCap = _sba._length;
        const byte* inBlk = block;

        #define CM_ENC_BIT(CTX_EXPR, BP) do { \
            uint16* pc1; \
            int* pc2; \
            int a, b; \
            const int pred = _model.getBitProbEx<true>(c1, c2, (CTX_EXPR), runMask, pc1, pc2, a, b); \
            const uint64 bound = (range >> 12) * uint64(pred); \
            const int bit = (v >> (BP)) & 1; \
            low = (bit != 0) ? low : (low + bound); \
            range = (bit != 0) ? bound : (range - bound); \
            _model.updateBitEx<true>(pc1, c1, pc2, a, b, bit); \
            if (KANZI_UNLIKELY(range < MIN_RANGE)) { \
                const uint32 carry = uint32(low >> 56); \
                const uint32 top32 = uint32(low >> 24); \
                if (KANZI_LIKELY((top32 != 0xFFFFFFFFU) || (carry != 0))) { \
                    if (KANZI_UNLIKELY(outCap - outIdx < int((csz << 2) + 16))) { \
                        _sba._index = outIdx; \
                        ensureCapacity(outIdx + int((csz << 2) + 16)); \
                        out = _sba._array; \
                        outCap = _sba._length; \
                    } \
                    uint32 temp = cache; \
                    do { \
                        BigEndian::writeInt32(&out[outIdx], int32(temp + carry)); \
                        outIdx += 4; \
                        temp = 0xFFFFFFFFU; \
                    } while (--csz != 0); \
                    cache = top32; \
                } \
                csz++; \
                low = (low & MASK_0_24) << 32; \
                range <<= 32; \
            } \
        } while (0)

        for (uint i = startChunk; i < endChunk; i++) {
            const uint v = uint(inBlk[i]);
            CM_ENC_BIT(1, 7);
            CM_ENC_BIT(2 | ((v >> 7) & 1), 6);
            CM_ENC_BIT(4 | ((v >> 6) & 3), 5);
            CM_ENC_BIT(8 | ((v >> 5) & 7), 4);
            CM_ENC_BIT(16 | ((v >> 4) & 15), 3);
            CM_ENC_BIT(32 | ((v >> 3) & 31), 2);
            CM_ENC_BIT(64 | ((v >> 2) & 63), 1);
            CM_ENC_BIT(128 | ((v >> 1) & 127), 0);

            c2 = c1;
            c1 = int(v);
            runMask = (c1 == c2) ? 0x100 : 0;
        }

        #undef CM_ENC_BIT

        if (outCap - outIdx < int((csz << 2) + 16)) {
            _sba._index = outIdx;
            ensureCapacity(outIdx + int((csz << 2) + 16));
            out = _sba._array;
        }

        {
            const uint32 carry = uint32(low >> 56);
            const uint32 top32 = uint32(low >> 24);
            uint32 temp = cache;

            do {
                BigEndian::writeInt32(&out[outIdx], int32(temp + carry));
                outIdx += 4;
                temp = 0xFFFFFFFFU;
            } while (--csz != 0);

            BigEndian::writeInt32(&out[outIdx], int32(top32));
            outIdx += 4;
            out[outIdx++] = byte(low >> 16);
            out[outIdx++] = byte(low >> 8);
            out[outIdx++] = byte(low);
        }

        // The initial dummy cache word at offset 0 is always 0 and omitted.
        _sba._index = outIdx - 4;
        _model.syncFromLocals(c1, c2, runMask);

        EntropyUtils::writeVarInt(_bitstream, uint32(_sba._index));
        _bitstream.writeBits(&_sba._array[4], 8 * _sba._index);
        startChunk = endChunk;
    }

    return int(count);
}


void CMEntropyEncoder::_dispose()
{
    if (_disposed)
        return;

    _disposed = true;
}
