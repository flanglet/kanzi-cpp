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
#include "DefaultInputBitStream.hpp"

#if defined(__GNUG__) || defined(__clang__)
    #define BS_RESTRICT __restrict__
#elif defined(_MSC_VER)
    #define BS_RESTRICT __restrict
#else
    #define BS_RESTRICT
#endif

using namespace kanzi;
using namespace std;

static inline void shiftCopyBytes(kanzi::byte* BS_RESTRICT dst,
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

DefaultInputBitStream::DefaultInputBitStream(InputStream& is, uint bufferSize) : _is(is)
{
    if (bufferSize < 1024)
        throw invalid_argument("Invalid buffer size (must be at least 1024)");

    if (bufferSize > 1 << 29)
        throw invalid_argument("Invalid buffer size (must be at most 536870912)");

    if ((bufferSize & 7) != 0)
        throw invalid_argument("Invalid buffer size (must be a multiple of 8)");

    _bufferSize = bufferSize;
    _buffer = new kanzi::byte[_bufferSize];
    _availBits = 0;
    _maxPosition = -1;
    _position = 0;
    _current = 0;
    _read = 0;
    _closed = false;
}

DefaultInputBitStream::~DefaultInputBitStream()
{
    _close();
    delete[] _buffer;
}

uint DefaultInputBitStream::readBits(kanzi::byte bits[], uint count)
{
    if (isClosed() == true)
        throw BitStreamException("Stream closed", BitStreamException::STREAM_CLOSED);

    if (count == 0)
        return 0;

    uint remaining = count;
    uint start = 0;

    // Byte aligned cursor ?
    if ((_availBits & 7) == 0) {
        // Empty _current
        while ((_availBits > 0) && (remaining >= 8)) {
            _availBits -= 8;
            bits[start++] = kanzi::byte(_current >> _availBits);
            remaining -= 8;
        }

        if (remaining >= 8) {
            uint availBytes = uint(_maxPosition + 1 - _position);
            uint remBytes = remaining >> 3;

            if (availBytes > 0) {
                const uint copyBytes = min(remBytes, availBytes);
                memcpy(&bits[start], &_buffer[_position], copyBytes);
                _position += int(copyBytes);
                start += copyBytes;
                remBytes -= copyBytes;
                remaining -= (copyBytes << 3);
            }

            if (remBytes >= _bufferSize) {
                // Direct read from underlying stream, bypassing _buffer
                _read += (int64(_position) << 3);
                _position = 0;
                _maxPosition = -1;

                while (remBytes >= _bufferSize) {
                    int size = -1;
                    bool isEOF = false;
                    bool hasReadError = false;

                    try {
                        _is.read(reinterpret_cast<char*>(&bits[start]), remBytes);
                        size = (_is.good() == true) ? int(remBytes) : int(_is.gcount());
                        isEOF = (_is.eof() == true);
                        hasReadError = (_is.bad() == true) || ((_is.fail() == true) && (isEOF == false));
                        _is.clear();
                    }
                    catch (const runtime_error& e) {
                        throw BitStreamException(e.what(), BitStreamException::INPUT_OUTPUT);
                    }

                    if (hasReadError == true)
                        throw BitStreamException("Read from bitstream failed", BitStreamException::INPUT_OUTPUT);

                    if (size <= 0)
                        throw BitStreamException((isEOF == true) ?
                            "No more data to read in the bitstream" : "Read from bitstream failed",
                            (isEOF == true) ? BitStreamException::END_OF_STREAM : BitStreamException::INPUT_OUTPUT);

                    _read += (int64(size) << 3);
                    start += uint(size);
                    remBytes -= uint(size);
                    remaining -= (uint(size) << 3);

                    if (isEOF == true)
                        break;
                }
            }

            while (remBytes > 0) {
                const int got = readFromInputStream(_bufferSize);
                const uint copyBytes = min(remBytes, uint(got));
                memcpy(&bits[start], &_buffer[_position], copyBytes);
                _position += int(copyBytes);
                start += copyBytes;
                remBytes -= copyBytes;
                remaining -= (copyBytes << 3);

                if (got < int(_bufferSize))
                    break;
            }
        }
    }
    else if (remaining >= 64) {
        // Drain whole bytes from _current so _availBits is in [1..7]
        while (_availBits >= 8) {
            _availBits -= 8;
            bits[start++] = kanzi::byte(_current >> _availBits);
            remaining -= 8;
        }

        const uint shr = _availBits;
        const uint shl = 8 - shr;
        uint remBytes = remaining >> 3;

        while (remBytes > 0) {
            if (_position > _maxPosition)
                readFromInputStream(_bufferSize);

            const uint availBytes = uint(_maxPosition + 1 - _position);
            const uint n = min(remBytes, availBytes);
            const kanzi::byte* src = &_buffer[_position];
            kanzi::byte* dst = &bits[start];

            dst[0] = kanzi::byte((uint(uint8(_current)) << shl) | (uint(uint8(src[0])) >> shr));

            if (n > 1)
                shiftCopyBytes(&dst[1], &src[0], &src[1], n - 1, shl, shr);

            _current = uint64(uint8(src[n - 1]));
            _position += int(n);
            start += n;
            remBytes -= n;
            remaining -= (n << 3);
        }
    }

    // Last bytes
    while (remaining >= 8) {
        bits[start] = kanzi::byte(readBits(8));
        start++;
        remaining -= 8;
    }

    if (remaining > 0)
        bits[start] = kanzi::byte(readBits(remaining) << (8 - remaining));

    return count;
}

void DefaultInputBitStream::_close()
{
    if (isClosed() == true)
        return;

    _closed = true;

    // Reset fields to force a readFromInputStream() and trigger an exception
    // on readBit() or readBits()
    _read -= int64(_availBits); // can be negative
    _availBits = 0;
    _maxPosition = -1;
}

int DefaultInputBitStream::readFromInputStream(uint count)
{
    if (isClosed() == true)
        throw BitStreamException("Stream closed", BitStreamException::STREAM_CLOSED);

    if (count == 0)
        return 0;

    int size = -1;
    bool isEOF = false;
    bool hasReadError = false;

    try {
        _read += (int64(_position) << 3);
        _is.read(reinterpret_cast<char*>(_buffer), count);
        _position = 0;
        size = (_is.good() == true) ? int(count) : int(_is.gcount());
        _maxPosition = (size <= 0) ? -1 : size - 1;
        isEOF = (_is.eof() == true);
        hasReadError = (_is.bad() == true) || ((_is.fail() == true) && (isEOF == false));
        // Clear flags (required for future seeks when EOF is reached)
        _is.clear();
    }
    catch (const runtime_error& e) {
        // Catch IOException without depending on io package
        throw BitStreamException(e.what(), BitStreamException::INPUT_OUTPUT);
    }

    if (hasReadError == true)
        throw BitStreamException("Read from bitstream failed",
            BitStreamException::INPUT_OUTPUT);

    if (size <= 0) {
        throw BitStreamException((isEOF == true) ?
            "No more data to read in the bitstream" : "Read from bitstream failed",
            (isEOF == true) ? BitStreamException::END_OF_STREAM : BitStreamException::INPUT_OUTPUT);
    }

    return size;
}

// Return false when the bitstream is closed or the End-Of-Stream has been reached
bool DefaultInputBitStream::hasMoreToRead()
{
    if (isClosed() == true)
        return false;

    if ((_position <= _maxPosition) || (_availBits > 0))
        return true;

    try {
        readFromInputStream(_bufferSize);
    }
    catch (const BitStreamException& e) {
        if (e.error() != BitStreamException::END_OF_STREAM)
            throw;

        return false;
    }

    return true;
}
