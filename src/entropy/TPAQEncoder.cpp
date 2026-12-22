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
#include "TPAQEncoder.hpp"
#include "EntropyUtils.hpp"
#include "../Memory.hpp"

using namespace kanzi;
using namespace std;

template <bool T>
TPAQEncoder<T>::TPAQEncoder(OutputBitStream& bitstream, Context* ctx, bool byteBypass)
    : _model(ctx), _low(0), _high(TOP), _bitstream(bitstream),
      _disposed(false), _byteBypass(byteBypass),
      _sba(nullptr, 0)
{
    // Encoders now emit v8, so always store the selected mode in the entropy payload.
    _bitstream.writeBits(uint64(_byteBypass), 1);
}

template <bool T>
TPAQEncoder<T>::~TPAQEncoder()
{
    try {
        _dispose();
    }
    catch (...) {
    }

    delete[] _sba._array;
}

template <bool T>
void TPAQEncoder<T>::ensureCapacity(int required)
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

template <bool T>
int TPAQEncoder<T>::encode(const byte block[], uint blkptr, uint count)
{
    if (count >= MAX_BLOCK_SIZE)
        throw invalid_argument("Invalid block size parameter (max is 1<<30)");

    uint startChunk = blkptr;
    const uint end = blkptr + count;
    const uint length = tpaqChunkLength(count);

    const uint extra = max(length >> 3, min(length, uint(1 << 16)));
    const uint64 bufSize = uint64(length) + uint64(extra);
    ensureCapacity(int(min(bufSize, uint64(0x7FFFFFFF))));

    while (startChunk < end) {
        const uint chunkSize = min(length, end - startChunk);
        const uint endChunk = startChunk + chunkSize;
        _sba._index = 0;

        for (uint i = startChunk; i < endChunk; i++)
            encodeByte(block[i]);

        EntropyUtils::writeVarInt(_bitstream, uint32(_sba._index));
        _bitstream.writeBits(&_sba._array[0], 8 * _sba._index);
        startChunk = endChunk;

        if (startChunk < end)
            _bitstream.writeBits(_low | MASK_0_24, 56);
    }

    return count;
}

template <bool T>
void TPAQEncoder<T>::_dispose()
{
    if (_disposed)
        return;

    _disposed = true;
    _bitstream.writeBits(_low | MASK_0_24, 56);
}

template <bool T>
void TPAQEncoder<T>::flush()
{
    if (_sba._length - _sba._index < 4)
        ensureCapacity(_sba._index + 4);

    BigEndian::writeInt32(&_sba._array[_sba._index], int32(_high >> 24));
    _sba._index += 4;
    _low = (_low << 32) & TOP;
    _high = ((_high << 32) | MASK_0_32) & TOP;
}

template <bool T>
void TPAQEncoder<T>::encodeBypassBit(int bit, int pred)
{
    const uint64 mid = _low + ((((_high - _low) >> 4) * uint64(pred)) >> 8);
    (bit != 0) ? _high = mid : _low = mid + 1;

    if (((_low ^ _high) >> 24) == 0)
        flush();
}

template <bool T>
void TPAQEncoder<T>::encodeByte(byte value)
{
    int expected = 0;

    // A confident match uses one match-success decision instead of eight bit decisions.
    if (_byteBypass) {
        const int p = _model.getByteBypassProbability(expected);

        if (p >= 0) {
            const bool matched = int(value) == expected;
            encodeBypassBit(matched, p);

            if (matched) {
                // Update match statistics and advance byte contexts without bit-level updates.
                _model.updateByteBypass(int(value));
                _model.skipByte(int(value));
                return;
            }
        }
    }

    // No confident match, or a rejected one: code the byte through the regular bit model.
    encodeFirstBit(int(value) & 0x80);
    encodeBit(int(value) & 0x40);
    encodeBit(int(value) & 0x20);
    encodeBit(int(value) & 0x10);
    encodeBit(int(value) & 0x08);
    encodeBit(int(value) & 0x04);
    encodeBit(int(value) & 0x02);
    encodeLastBit(int(value) & 0x01);

    // Train match confidence on the actual byte so later bypass decisions are calibrated.
    if (_byteBypass)
        _model.updateByteBypass(int(value));
}

namespace kanzi {
template class TPAQEncoder<false>;
template class TPAQEncoder<true>;
}
