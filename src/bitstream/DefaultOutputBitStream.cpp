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
#include "DefaultOutputBitStream.hpp"

#if defined(__GNUG__) || defined(__clang__)
    #define BS_RESTRICT __restrict__
#elif defined(_MSC_VER)
    #define BS_RESTRICT __restrict
#else
    #define BS_RESTRICT
#endif

using namespace kanzi;
using namespace std;

static inline void shiftCopyBytesOut(kanzi::byte* BS_RESTRICT dst,
                                     const kanzi::byte* BS_RESTRICT srcPrev,
                                     const kanzi::byte* BS_RESTRICT srcNext,
                                     uint count, uint shl, uint shr)
{
    uint k = 0;
#if defined(USE_INTRINSICS) && defined(__AVX2__)
    const __m256i maskLo = _mm256_set1_epi8(char((1u << shl) - 1u));
    const __m256i maskHi = _mm256_set1_epi8(char(~((1u << shl) - 1u)));
    const int ishl = int(shl);
    const int ishr = int(shr);

    for (; k + 32 <= count; k += 32) {
        const __m256i prev = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(&srcPrev[k]));
        const __m256i next = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(&srcNext[k]));
        const __m256i hi = _mm256_and_si256(_mm256_slli_epi16(prev, ishl), maskHi);
        const __m256i lo = _mm256_and_si256(_mm256_srli_epi16(next, ishr), maskLo);
        _mm256_storeu_si256(reinterpret_cast<__m256i*>(&dst[k]), _mm256_or_si256(hi, lo));
    }
#elif defined(USE_INTRINSICS) && defined(__SSE2__)
    const __m128i maskLo = _mm_set1_epi8(char((1u << shl) - 1u));
    const __m128i maskHi = _mm_set1_epi8(char(~((1u << shl) - 1u)));
    const int ishl = int(shl);
    const int ishr = int(shr);

    for (; k + 16 <= count; k += 16) {
        const __m128i prev = _mm_loadu_si128(reinterpret_cast<const __m128i*>(&srcPrev[k]));
        const __m128i next = _mm_loadu_si128(reinterpret_cast<const __m128i*>(&srcNext[k]));
        const __m128i hi = _mm_and_si128(_mm_slli_epi16(prev, ishl), maskHi);
        const __m128i lo = _mm_and_si128(_mm_srli_epi16(next, ishr), maskLo);
        _mm_storeu_si128(reinterpret_cast<__m128i*>(&dst[k]), _mm_or_si128(hi, lo));
    }
#elif defined(USE_INTRINSICS) && (defined(__ARM_NEON) || defined(__aarch64__))
    const int8x16_t vshl = vdupq_n_s8(int8(shl));
    const int8x16_t vshr = vdupq_n_s8(-int8(shr));

    for (; k + 16 <= count; k += 16) {
        const uint8x16_t prev = vld1q_u8(reinterpret_cast<const uint8*>(&srcPrev[k]));
        const uint8x16_t next = vld1q_u8(reinterpret_cast<const uint8*>(&srcNext[k]));
        const uint8x16_t out = vorrq_u8(vshlq_u8(prev, vshl), vshlq_u8(next, vshr));
        vst1q_u8(reinterpret_cast<uint8*>(&dst[k]), out);
    }
#else
    for (; k + 8 <= count; k += 8) {
        const uint64 prev = uint64(BigEndian::readLong64(&srcPrev[k]));
        const uint64 out = (prev << shl) | (uint64(uint8(srcNext[k + 7])) >> shr);
        BigEndian::writeLong64(&dst[k], int64(out));
    }
#endif
    for (; k < count; k++)
        dst[k] = kanzi::byte((uint(uint8(srcPrev[k])) << shl) | (uint(uint8(srcNext[k])) >> shr));
}

DefaultOutputBitStream::DefaultOutputBitStream(OutputStream& os, uint bufferSize) : _os(os)
{
    if (bufferSize < 1024)
        throw invalid_argument("Invalid buffer size (must be at least 1024)");

    if (bufferSize > 1 << 29)
        throw invalid_argument("Invalid buffer size (must be at most 536870912)");

    if ((bufferSize & 7) != 0)
        throw invalid_argument("Invalid buffer size (must be a multiple of 8)");

    _availBits = 64;
    _bufferSize = bufferSize;
    _buffer = new kanzi::byte[_bufferSize];
    _position = 0;
    _current = 0;
    _written = 0;
    _closed = false;
}

uint DefaultOutputBitStream::writeBits(const kanzi::byte bits[], uint count)
{
    if (isClosed() == true)
        throw BitStreamException("Stream closed", BitStreamException::STREAM_CLOSED);

    if (count == 0)
        return 0;

    uint remaining = count;
    uint start = 0;

    // Byte aligned cursor ?
    if ((_availBits & 7) == 0) {
        // Flush whole bytes in _current directly into _buffer
        while (_availBits < 64) {
            _buffer[_position++] = kanzi::byte(_current >> 56);
            _current <<= 8;
            _availBits += 8;

            if (_position >= _bufferSize - 8)
                flush();
        }

        uint remBytes = remaining >> 3;

        if (remBytes >= _bufferSize) {
            // Flush any buffered bytes and write directly to underlying stream
            if (_position > 0)
                flush();

            try {
                _os.write(reinterpret_cast<const char*>(&bits[start]), remBytes);

                if (_os.fail())
                    throw BitStreamException("Write to bitstream failed", BitStreamException::INPUT_OUTPUT);

                _written += (int64(remBytes) << 3);
            }
            catch (const ios_base::failure& e) {
                throw BitStreamException(e.what(), BitStreamException::INPUT_OUTPUT);
            }

            start += remBytes;
            remaining -= (remBytes << 3);
            remBytes = 0;
        }

        const uint maxPos = _bufferSize - 8;

        while (remBytes > 0) {
            const uint space = maxPos - _position;

            if (remBytes >= space) {
                memcpy(&_buffer[_position], &bits[start], space);
                start += space;
                remBytes -= space;
                remaining -= (space << 3);
                _position = maxPos;
                flush();
            }
            else {
                memcpy(&_buffer[_position], &bits[start], remBytes);
                start += remBytes;
                _position += remBytes;
                remaining -= (remBytes << 3);
                break;
            }
        }
    }
    else if (remaining >= 64) {
        // Flush whole bytes in _current into _buffer so 64 - _availBits is in [1..7]
        while (_availBits <= 56) {
            _buffer[_position++] = kanzi::byte(_current >> 56);
            _current <<= 8;
            _availBits += 8;

            if (_position >= _bufferSize - 8)
                flush();
        }

        const uint shr = 64 - _availBits; // usedBits in [1..7]
        const uint shl = 8 - shr;         // freeBits in [1..7]
        const uint maxPos = _bufferSize - 8;
        uint remBytes = remaining >> 3;

        while (remBytes > 0) {
            if (_position >= maxPos)
                flush();

            const uint n = min(remBytes, maxPos - _position);
            const kanzi::byte* src = &bits[start];
            kanzi::byte* dst = &_buffer[_position];

            dst[0] = kanzi::byte(uint(uint8(_current >> 56)) | (uint(uint8(src[0])) >> shr));

            if (n > 1)
                shiftCopyBytesOut(&dst[1], &src[0], &src[1], n - 1, shl, shr);

            _current = uint64(uint8(uint(uint8(src[n - 1])) << shl)) << 56;
            _position += n;
            start += n;
            remBytes -= n;
            remaining -= (n << 3);
        }
    }

    // Last bytes
    while (remaining >= 8) {
        writeBits(uint64(bits[start]), 8);
        start++;
        remaining -= 8;
    }

    if (remaining > 0)
        writeBits(uint64(bits[start]) >> (8 - remaining), remaining);

    return count;
}

void DefaultOutputBitStream::_close()
{
    if (isClosed() == true)
        return;

    uint savedBitIndex = _availBits;
    uint savedPosition = _position;
    uint64 savedCurrent = _current;

    try {
        // Push last bytes (the very last kanzi::byte may be incomplete)
        uint shift = 56;

        while (_availBits < 64) {
            _buffer[_position++] = kanzi::byte(_current >> shift);
            shift -= 8;
            _availBits += 8;
        }

        _written -= int64(_availBits - 64); // can be negative
        _availBits = 64;
        flush();
    }
    catch (const BitStreamException&) {
        // Revert fields to allow subsequent attempts in case of transient failure
        _position = savedPosition;
        _availBits = savedBitIndex;
        _current = savedCurrent;
        throw; // re-throw
    }

    try {
        _os.flush();

        if (_os.fail())
            throw BitStreamException("Write to bitstream failed.", BitStreamException::INPUT_OUTPUT);
    }
    catch (const ios_base::failure& e) {
        throw BitStreamException(e.what(), BitStreamException::INPUT_OUTPUT);
    }

    _closed = true;
    _position = 0;
    _availBits = 0;
    _written -= 64; // adjust because _availBits = 0

    // Reset fields to force a flush() and trigger an exception
    // on writeBit() or writeBits()
    kanzi::byte* buffer = new kanzi::byte[8];
    memset(&buffer[0], 0, size_t(8));
    delete[] _buffer;
    _buffer = buffer;
    _bufferSize = 8;
}

// Write buffer to underlying stream
void DefaultOutputBitStream::flush()
{
    if (isClosed() == true)
        throw BitStreamException("Stream closed", BitStreamException::STREAM_CLOSED);

    try {
        if (_position > 0) {
            _os.write(reinterpret_cast<char*>(_buffer), _position);

            if (_os.fail())
                throw BitStreamException("Write to bitstream failed", BitStreamException::INPUT_OUTPUT);

            _written += (int64(_position) << 3);
            _position = 0;
        }
    }
    catch (const ios_base::failure& e) {
        throw BitStreamException(e.what(), BitStreamException::INPUT_OUTPUT);
    }
}

DefaultOutputBitStream::~DefaultOutputBitStream()
{
    try {
        _close();
    }
    catch (const exception&) {
        // Ignore and continue
    }

    delete[] _buffer;
}
