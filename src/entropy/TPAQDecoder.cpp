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
#include "TPAQDecoder.hpp"
#include "EntropyUtils.hpp"
#include "../BitStreamException.hpp"
#include "../Memory.hpp"

using namespace kanzi;
using namespace std;

template <bool T>
TPAQDecoder<T>::TPAQDecoder(InputBitStream& bitstream, Context* ctx)
    : _model(ctx), _low(0), _high(TOP), _current(0), _bitstream(bitstream),
      _byteBypass(false), _sba(nullptr, 0), _payloadEnd(0)
{
    // The decoder gets the mode from the payload, not from a context option; v7 has no bit.
    if ((ctx == nullptr) || (ctx->getInt("bsVersion", 8) >= 8))
        _byteBypass = (_bitstream.readBits(1) != 0);
}

template <bool T>
TPAQDecoder<T>::~TPAQDecoder()
{
    delete[] _sba._array;
}

template <bool T>
void TPAQDecoder<T>::ensureCapacity(int required)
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

template <bool T>
int TPAQDecoder<T>::decode(byte block[], uint blkptr, uint count)
{
    if (count >= MAX_BLOCK_SIZE)
        throw invalid_argument("Invalid block size parameter (max is 1<<30)");

    uint startChunk = blkptr;
    const uint end = blkptr + count;
    const uint length = tpaqChunkLength(count);

    ensureCapacity(int(length + (length >> 3)));

    while (startChunk < end) {
        const uint chunkSize = min(length, end - startChunk);
        const uint szBytes = uint(EntropyUtils::readVarInt(_bitstream));
        const uint64 maxEncodedSize = min(uint64(chunkSize) << 5, uint64(uint(-1) >> 3));

        if (uint64(szBytes) > maxEncodedSize)
            return 0;

        _payloadEnd = szBytes;
        _current = _bitstream.readBits(56);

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

        _sba._index = 0;
        const uint endChunk = startChunk + chunkSize;

        for (uint i = startChunk; i < endChunk; i++)
            block[i] = decodeByte();

        if (uint(_sba._index) != _payloadEnd)
            return 0;

        startChunk = endChunk;
    }

    return count;
}

template <bool T>
void TPAQDecoder<T>::read()
{
    if (KANZI_UNLIKELY(uint(_sba._index) + 4 > _payloadEnd))
        throw BitStreamException("Invalid bitstream: TPAQ payload underrun",
            BitStreamException::INVALID_STREAM);

    _low = (_low << 32) & MASK_0_56;
    _high = ((_high << 32) | MASK_0_32) & MASK_0_56;
    const uint64 val = BigEndian::readInt32(&_sba._array[_sba._index]) & MASK_0_32;
    _current = ((_current << 32) | val) & MASK_0_56;
    _sba._index += 4;
}

template <bool T>
int TPAQDecoder<T>::decodeBypassBit(int pred)
{
    const uint64 split = ((((_high - _low) >> 4) * uint64(pred)) >> 8) + _low;
    const int bit = (split >= _current) ? 1 : 0;

    if (bit != 0)
        _high = split;
    else
        _low = split + 1;

    if (((_low ^ _high) >> 24) == 0)
        read();

    return bit;
}

template <bool T>
byte TPAQDecoder<T>::decodeByte()
{
    int value = 0;

    // A confident match uses one match-success decision instead of eight bit decisions.
    if (_byteBypass) {
        const int p = _model.getByteBypassProbability(value);

        if (p >= 0) {
            if (decodeBypassBit(p) != 0) {
                // Update match statistics and advance byte contexts without bit-level updates.
                _model.updateByteBypass(value);
                _model.skipByte(value);
                return byte(value);
            }
        }
    }

    // No confident match, or a rejected one: decode the byte through the regular bit model.
    value = decodeFirstBit() << 7;
    value |= decodeBit() << 6;
    value |= decodeBit() << 5;
    value |= decodeBit() << 4;
    value |= decodeBit() << 3;
    value |= decodeBit() << 2;
    value |= decodeBit() << 1;
    value |= decodeLastBit();

    // Train match confidence on the decoded byte so later bypass decisions are calibrated.
    if (_byteBypass)
        _model.updateByteBypass(value);

    return byte(value);
}

namespace kanzi {
template class TPAQDecoder<false>;
template class TPAQDecoder<true>;
}
