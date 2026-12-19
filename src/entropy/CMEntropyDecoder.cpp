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
#include "CMEntropyDecoder.hpp"
#include "EntropyUtils.hpp"
#include "../BitStreamException.hpp"
#include "../Memory.hpp"

using namespace kanzi;
using namespace std;

CMEntropyDecoder::CMEntropyDecoder(InputBitStream& bitstream, Context* ctx)
    : _model(ctx), _low(0), _high(TOP), _current(0), _bitstream(bitstream),
      _sba(nullptr, 0), _payloadEnd(0)
{
}


CMEntropyDecoder::~CMEntropyDecoder()
{
    if (_sba._array != nullptr)
        delete[] _sba._array;
}


void CMEntropyDecoder::ensureCapacity(int required)
{
    if (required <= _sba._length)
        return;

    const int grownSize = _sba._length + max(_sba._length >> 2, 1 << 20);
    const int newSize = max(required, max(grownSize, 1024));
    byte* buf = new byte[newSize];

    if ((_sba._array != nullptr) && (_sba._index > 0))
        memcpy(buf, _sba._array, size_t(_sba._index));

    delete[] _sba._array;
    _sba._array = buf;
    _sba._length = newSize;
}


void CMEntropyDecoder::readPayload(uint szBytes)
{
    if (szBytes <= uint(_sba._length)) {
        if (szBytes != 0)
            _bitstream.readBits(&_sba._array[0], 8 * szBytes);
    }
    else {
        // Read incrementally so a bogus szBytes in a truncated stream cannot
        // trigger a huge upfront allocation before hitting EOF.
        uint offset = 0;

        while (offset < szBytes) {
            const uint step = max(uint(_sba._length), 65536u);
            const uint toRead = min(szBytes - offset, step);

            if (offset + toRead > uint(_sba._length)) {
                _sba._index = int(offset);
                ensureCapacity(int(offset + toRead));
            }

            _bitstream.readBits(&_sba._array[offset], 8 * toRead);
            offset += toRead;
        }
    }
}


#define CM_RENORM_V7() \
    if (KANZI_UNLIKELY(((low ^ high) >> 24) == 0)) { \
        if (KANZI_UNLIKELY(inPtr + 4 > inEnd)) \
            throw BitStreamException("Invalid bitstream: binary entropy payload underrun", \
                BitStreamException::INVALID_STREAM); \
        low = (low << 32) & MASK_0_56; \
        high = ((high << 32) | MASK_0_32) & MASK_0_56; \
        const uint64 val = uint64(BigEndian::readInt32(inPtr)) & MASK_0_32; \
        current = ((current << 32) | val) & MASK_0_56; \
        inPtr += 4; \
    }

#define CM_DEC_BIT_V7() \
    pred = _model.getBitProbEx<false>(c1, c2, ctx, runMask, pc1, pc2, a, b); \
    split = ((((high - low) >> 4) * uint64(pred)) >> 8) + low; \
    if (split >= current) { \
        high = split; \
        _model.updateBitEx<false>(pc1, c1, pc2, a, b, 1); \
        ctx = (ctx << 1) | 1; \
        CM_RENORM_V7(); \
    } \
    else { \
        low = split + 1; \
        _model.updateBitEx<false>(pc1, c1, pc2, a, b, 0); \
        ctx = (ctx << 1); \
        CM_RENORM_V7(); \
    }

#define CM_RENORM_V8() \
    if (KANZI_UNLIKELY(range < MIN_RANGE)) { \
        if (KANZI_UNLIKELY(inPtr + 4 > inEnd)) \
            throw BitStreamException("Invalid bitstream: binary entropy payload underrun", \
                BitStreamException::INVALID_STREAM); \
        range <<= 32; \
        code = (code << 32) | uint64(uint32(BigEndian::readInt32(inPtr))); \
        inPtr += 4; \
    }

// Keep renorm inside each arm so the compiler preserves the conditional branch,
// allowing CPU branch speculation across the serial imul critical path.
#define CM_DEC_BIT_V8() \
    pred = _model.getBitProbEx<true>(c1, c2, ctx, runMask, pc1, pc2, a, b); \
    bound = (range >> 12) * uint64(pred); \
    if (code < bound) { \
        range = bound; \
        _model.updateBitEx<true>(pc1, c1, pc2, a, b, 1); \
        ctx = (ctx << 1) | 1; \
        CM_RENORM_V8(); \
    } \
    else { \
        code -= bound; \
        range -= bound; \
        _model.updateBitEx<true>(pc1, c1, pc2, a, b, 0); \
        ctx = (ctx << 1); \
        CM_RENORM_V8(); \
    }

int CMEntropyDecoder::decode(byte block[], uint blkptr, uint count)
{
    if (count >= MAX_BLOCK_SIZE)
        throw invalid_argument("Invalid block size parameter (max is 1<<30)");

    return (_model.getBsVersion() >= 8) ? decodeV8(block, blkptr, count) : decodeV7(block, blkptr, count);
}

int CMEntropyDecoder::decodeV7(byte block[], uint blkptr, uint count)
{
    uint startChunk = blkptr;
    const uint end = blkptr + count;
    uint length = max(count, 64u);

    if (length >= MAX_CHUNK_SIZE)
        length = (length / 8 < MAX_CHUNK_SIZE) ? count >> 3 : count >> 4;

    ensureCapacity(int(length + (length >> 3)));

    while (startChunk < end) {
        const uint chunkSize = min(length, end - startChunk);
        const uint szBytes = uint(EntropyUtils::readVarInt(_bitstream));
        const uint64 maxEncodedSize = min(uint64(chunkSize) << 5, uint64(uint(-1) >> 3));

        if (uint64(szBytes) > maxEncodedSize)
            return 0;

        _payloadEnd = szBytes;
        _current = _bitstream.readBits(56);
        readPayload(szBytes);
        _sba._index = 0;
        const uint endChunk = startChunk + chunkSize;

        int c1, c2, runMask;
        _model.loadToLocals(c1, c2, runMask);
        uint64 low = _low;
        uint64 high = _high;
        uint64 current = _current;
        const byte* inPtr = &_sba._array[_sba._index];
        const byte* inEnd = &_sba._array[_payloadEnd];
        byte* outBlk = block;

        for (uint i = startChunk; i < endChunk; i++) {
            int ctx = 1;
            uint16* pc1;
            int* pc2;
            int pred, a, b;
            uint64 split;

            CM_DEC_BIT_V7();
            CM_DEC_BIT_V7();
            CM_DEC_BIT_V7();
            CM_DEC_BIT_V7();
            CM_DEC_BIT_V7();
            CM_DEC_BIT_V7();
            CM_DEC_BIT_V7();
            CM_DEC_BIT_V7();

            const int value = ctx & 0xFF;
            c2 = c1;
            c1 = value;
            runMask = (c1 == c2) ? 0x100 : 0;
            outBlk[i] = byte(value);
        }

        _sba._index = int(inPtr - &_sba._array[0]);
        _low = low;
        _high = high;
        _current = current;
        _model.syncFromLocals(c1, c2, runMask);

        if (uint(_sba._index) != _payloadEnd)
            return 0;

        startChunk = endChunk;
    }

    return int(count);
}

int CMEntropyDecoder::decodeV8(byte block[], uint blkptr, uint count)
{
    uint startChunk = blkptr;
    const uint end = blkptr + count;
    uint length = max(count, 64u);

    if (length >= MAX_CHUNK_SIZE)
        length = (length / 8 < MAX_CHUNK_SIZE) ? count >> 3 : count >> 4;

    ensureCapacity(int(length + (length >> 3)));

    while (startChunk < end) {
        const uint chunkSize = min(length, end - startChunk);
        const uint szBytes = uint(EntropyUtils::readVarInt(_bitstream));
        const uint64 maxEncodedSize = min(uint64(chunkSize) << 5, uint64(uint(-1) >> 3));

        if ((szBytes < 7) || (uint64(szBytes) > maxEncodedSize))
            return 0;

        _payloadEnd = szBytes;
        readPayload(szBytes);
        _sba._index = 0;
        const uint endChunk = startChunk + chunkSize;

        int c1, c2, runMask;
        _model.loadToLocals(c1, c2, runMask);
        uint64 range = TOP;
        const byte* inPtr = &_sba._array[0];
        const byte* inEnd = &_sba._array[_payloadEnd];
        uint64 code = (uint64(uint32(BigEndian::readInt32(inPtr))) << 24) |
                      (uint64(uint8(inPtr[4])) << 16) | (uint64(uint8(inPtr[5])) << 8) | uint64(uint8(inPtr[6]));
        inPtr += 7;
        byte* outBlk = block;

        for (uint i = startChunk; i < endChunk; i++) {
            int ctx = 1;
            uint16* pc1;
            int* pc2;
            int pred, a, b;
            uint64 bound;

            CM_DEC_BIT_V8();
            CM_DEC_BIT_V8();
            CM_DEC_BIT_V8();
            CM_DEC_BIT_V8();
            CM_DEC_BIT_V8();
            CM_DEC_BIT_V8();
            CM_DEC_BIT_V8();
            CM_DEC_BIT_V8();

            const int value = ctx & 0xFF;
            c2 = c1;
            c1 = value;
            runMask = (c1 == c2) ? 0x100 : 0;
            outBlk[i] = byte(value);
        }

        _sba._index = int(inPtr - &_sba._array[0]);
        _model.syncFromLocals(c1, c2, runMask);

        if (uint(_sba._index) != _payloadEnd)
            return 0;

        startChunk = endChunk;
    }

    return int(count);
}

#undef CM_DEC_BIT_V8
#undef CM_RENORM_V8
#undef CM_DEC_BIT_V7
#undef CM_RENORM_V7
