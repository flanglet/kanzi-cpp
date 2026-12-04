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
#include <sstream>
#include "HuffmanDecoder.hpp"
#include "EntropyUtils.hpp"
#include "ExpGolombDecoder.hpp"
#include "../BitStreamException.hpp"
#include "../Memory.hpp"

using namespace kanzi;
using namespace std;

const int HuffmanDecoder::DECODING_BATCH_SIZE = 12; // ensures decoding table fits in L1 cache
const int HuffmanDecoder::TABLE_MASK = (1 << DECODING_BATCH_SIZE) - 1;
static const uint HUFFMAN_FRAGMENT_GUARD_BYTES = 8;


// The chunk size indicates how many bytes are encoded (per block) before
// resetting the frequency stats.
HuffmanDecoder::HuffmanDecoder(InputBitStream& bitstream, int order, Context* pCtx, int chunkSize) : _bitstream(bitstream)
{
    if (chunkSize < 1024)
        throw invalid_argument("Huffman codec: The chunk size must be at least 1024");

    if (chunkSize > HuffmanCommon::MAX_CHUNK_SIZE) {
        stringstream ss;
        ss << "Huffman codec: The chunk size must be at most " << HuffmanCommon::MAX_CHUNK_SIZE;
        throw invalid_argument(ss.str());
    }

    if ((order != 0) && (order != 1))
        throw invalid_argument("Huffman codec: The order must be 0 or 1");

    _order = order;
    _chunkSize = chunkSize << (5 * order);
    _buffer = nullptr;
    _bufferSize = 0;
    _tablesOrder1 = nullptr;
    _pCtx = pCtx;
    reset();
}

HuffmanDecoder::~HuffmanDecoder()
{
    _dispose();
    delete[] _buffer;
    delete[] _tablesOrder1;
}

bool HuffmanDecoder::reset()
{
    // Default lengths & canonical codes
    for (uint16 i = 0; i < 256; i++) {
        _codes[i] = i;
        _sizes[i] = 8;
    }

    memset(_alphabet, 0, sizeof(_alphabet));
    memset(_table, 0, sizeof(_table));
    return true;
}

int HuffmanDecoder::readLengths()
{
    const int count = EntropyUtils::decodeAlphabet(_bitstream, _alphabet);

    if (count == 0)
        return 0;

    ExpGolombDecoder egdec(_bitstream, true);
    int8 curSize = 2;

    // Read lengths from bitstream
    for (int i = 0; i < count; i++) {
        const uint s = _alphabet[i];

        if (s > 255) {
            stringstream ss;
            ss << "Invalid bitstream: incorrect Huffman symbol " << s;
            throw BitStreamException(ss.str(), BitStreamException::INVALID_STREAM);
        }

        _codes[s] = 0;
        curSize += int8(egdec.decodeByte());

        if ((curSize <= 0) || (curSize > HuffmanCommon::MAX_SYMBOL_SIZE)) {
            stringstream ss;
            ss << "Invalid bitstream: incorrect size " << int(curSize);
            ss << " for Huffman symbol " << s;
            throw BitStreamException(ss.str(), BitStreamException::INVALID_STREAM);
        }

        _sizes[s] = uint16(curSize);
    }

    // Create canonical codes
    if (HuffmanCommon::generateCanonicalCodes(_sizes, _codes, _alphabet, count) < 0) {
        stringstream ss;
        ss << "Could not generate Huffman codes: max code length (";
        ss << HuffmanCommon::MAX_SYMBOL_SIZE;
        ss << " bits) exceeded";
        throw BitStreamException(ss.str(), BitStreamException::INVALID_STREAM);
    }

    return count;
}

// max(CodeLen) must be <= MAX_SYMBOL_SIZE
bool HuffmanDecoder::buildDecodingTable(int count)
{
    int prevEnd = 0;

    for (int i = 0; i < count; i++) {
        const uint s = _alphabet[i];
        const uint16 len = _sizes[s];
        const int shift = DECODING_BATCH_SIZE - len;
        const int w = 1 << shift;
        int idx = int(_codes[s]) << shift;
        const int end = idx + w;

        if ((idx < prevEnd) || (end > TABLE_MASK + 1))
            return false;

        // If the bitstream is altered, fill any unused prefix intervals with non-zero length.
        if (KANZI_UNLIKELY(idx > prevEnd))
            memset(&_table[prevEnd], 7, size_t(idx - prevEnd) * sizeof(uint16));

        // code -> size, symbol
        const uint16 val = (uint16(s) << 8) | len;

        while (idx < end)
            _table[idx++] = val;

        prevEnd = end;
    }

    if (KANZI_UNLIKELY(prevEnd < TABLE_MASK + 1))
        memset(&_table[prevEnd], 7, size_t(TABLE_MASK + 1 - prevEnd) * sizeof(uint16));

    return true;
}

int HuffmanDecoder::decode(kanzi::byte block[], uint blkptr, uint count)
{
    if (count == 0)
        return 0;

    switch (_order) {
    case 0:
        return decodeOrder0(block, blkptr, count);

    case 1:
        return decodeOrder1(block, blkptr, count);

    default:
        throw invalid_argument("Huffman codec: The order must be 0 or 1");
    }
}


int HuffmanDecoder::decodeOrder0(kanzi::byte block[], uint blkptr, uint count)
{
    int bsVersion = _pCtx == nullptr ? 6 : _pCtx->getInt("bsVersion", 6);

    if (bsVersion < 6)
        return decodeV5(block, blkptr, count);

    return decodeV6(block, blkptr, count);
}


int HuffmanDecoder::decodeV6(kanzi::byte block[], uint blkptr, uint count)
{
    const uint minBufSize = 2 * uint(_chunkSize) + (4 * HUFFMAN_FRAGMENT_GUARD_BYTES);

    if (_bufferSize < minBufSize) {
        kanzi::byte* buffer = new kanzi::byte[minBufSize]();
        delete[] _buffer;
        _buffer = buffer;
        _bufferSize = minBufSize;
    }

    uint startChunk = blkptr;
    const uint end = blkptr + count;

    while (startChunk < end) {
        const uint sizeChunk = min(uint(_chunkSize), end - startChunk);

        if (sizeChunk < 32) {
            // Special case for small chunks
            _bitstream.readBits(&block[startChunk], 8 * sizeChunk);
        }
        else {
            // For each chunk, read code lengths, rebuild codes, rebuild decoding table
            const int alphabetSize = readLengths();

            if (alphabetSize <= 0)
                return startChunk - blkptr;

            if (alphabetSize == 1) {
                // Shortcut for chunks with only one symbol
                memset(&block[startChunk], _alphabet[0], size_t(sizeChunk));
            }
            else {
                if (buildDecodingTable(alphabetSize) == false)
                    return -1;

                if (decodeChunk(&block[startChunk], sizeChunk) == false)
                    return -1;
            }
        }

        startChunk += sizeChunk;
    }

    return count;
}

// count is at least 32
bool HuffmanDecoder::decodeChunk(kanzi::byte block[], uint count)
{
    // Read fragment sizes
    const int szBits0 = EntropyUtils::readVarInt(_bitstream);
    const int szBits1 = EntropyUtils::readVarInt(_bitstream);
    const int szBits2 = EntropyUtils::readVarInt(_bitstream);
    const int szBits3 = EntropyUtils::readVarInt(_bitstream);

    if ((szBits0 < 0) || (szBits1 < 0) || (szBits2 < 0) || (szBits3 < 0))
        return false;

    const uint fragCapacity = (_bufferSize - (4 * HUFFMAN_FRAGMENT_GUARD_BYTES)) >> 2;
    const uint fragStride = fragCapacity + HUFFMAN_FRAGMENT_GUARD_BYTES;
    const int maxFragBits = int(fragCapacity << 3);

    if ((szBits0 > maxFragBits) || (szBits1 > maxFragBits) || (szBits2 > maxFragBits) || (szBits3 > maxFragBits))
        return false;

    const int base0 = 0 * fragStride;
    const int base1 = 1 * fragStride;
    const int base2 = 2 * fragStride;
    const int base3 = 3 * fragStride;
    // Read all compressed data from bitstream
    _bitstream.readBits(&_buffer[base0], szBits0);
    _bitstream.readBits(&_buffer[base1], szBits1);
    _bitstream.readBits(&_buffer[base2], szBits2);
    _bitstream.readBits(&_buffer[base3], szBits3);
    memset(&_buffer[base0 + ((szBits0 + 7) >> 3)], 0, HUFFMAN_FRAGMENT_GUARD_BYTES);
    memset(&_buffer[base1 + ((szBits1 + 7) >> 3)], 0, HUFFMAN_FRAGMENT_GUARD_BYTES);
    memset(&_buffer[base2 + ((szBits2 + 7) >> 3)], 0, HUFFMAN_FRAGMENT_GUARD_BYTES);
    memset(&_buffer[base3 + ((szBits3 + 7) >> 3)], 0, HUFFMAN_FRAGMENT_GUARD_BYTES);

    const kanzi::byte* const buf0 = &_buffer[base0];
    const kanzi::byte* const buf1 = &_buffer[base1];
    const kanzi::byte* const buf2 = &_buffer[base2];
    const kanzi::byte* const buf3 = &_buffer[base3];
    const uint16* const table = _table;
    uint bitPos0 = 0, bitPos1 = 0, bitPos2 = 0, bitPos3 = 0;

    const int szFrag = count / 4;
    kanzi::byte* block0 = &block[0 * szFrag];
    kanzi::byte* block1 = &block[1 * szFrag];
    kanzi::byte* block2 = &block[2 * szFrag];
    kanzi::byte* block3 = &block[3 * szFrag];
    int n = 0;

    while (n <= szFrag - 4) {
        // Load 64 bits MSB-aligned per stream (at least 57 valid bits >= 4 * 12)
        uint64 state0 = uint64(BigEndian::readLong64(&buf0[bitPos0 >> 3])) << (bitPos0 & 7);
        uint64 state1 = uint64(BigEndian::readLong64(&buf1[bitPos1 >> 3])) << (bitPos1 & 7);
        uint64 state2 = uint64(BigEndian::readLong64(&buf2[bitPos2 >> 3])) << (bitPos2 & 7);
        uint64 state3 = uint64(BigEndian::readLong64(&buf3[bitPos3 >> 3])) << (bitPos3 & 7);

        // Decompress 4 symbols per stream
        const uint16 val00 = table[state0 >> 52]; state0 <<= uint8(val00);
        const uint16 val10 = table[state1 >> 52]; state1 <<= uint8(val10);
        const uint16 val20 = table[state2 >> 52]; state2 <<= uint8(val20);
        const uint16 val30 = table[state3 >> 52]; state3 <<= uint8(val30);

        const uint16 val01 = table[state0 >> 52]; state0 <<= uint8(val01);
        const uint16 val11 = table[state1 >> 52]; state1 <<= uint8(val11);
        const uint16 val21 = table[state2 >> 52]; state2 <<= uint8(val21);
        const uint16 val31 = table[state3 >> 52]; state3 <<= uint8(val31);

        const uint16 val02 = table[state0 >> 52]; state0 <<= uint8(val02);
        const uint16 val12 = table[state1 >> 52]; state1 <<= uint8(val12);
        const uint16 val22 = table[state2 >> 52]; state2 <<= uint8(val22);
        const uint16 val32 = table[state3 >> 52]; state3 <<= uint8(val32);

        const uint16 val03 = table[state0 >> 52];
        const uint16 val13 = table[state1 >> 52];
        const uint16 val23 = table[state2 >> 52];
        const uint16 val33 = table[state3 >> 52];

        LittleEndian::writeInt32(&block0[n], int32(uint32(val00 >> 8) | (uint32(val01 >> 8) << 8) | (uint32(val02 >> 8) << 16) | (uint32(val03 >> 8) << 24)));
        LittleEndian::writeInt32(&block1[n], int32(uint32(val10 >> 8) | (uint32(val11 >> 8) << 8) | (uint32(val12 >> 8) << 16) | (uint32(val13 >> 8) << 24)));
        LittleEndian::writeInt32(&block2[n], int32(uint32(val20 >> 8) | (uint32(val21 >> 8) << 8) | (uint32(val22 >> 8) << 16) | (uint32(val23 >> 8) << 24)));
        LittleEndian::writeInt32(&block3[n], int32(uint32(val30 >> 8) | (uint32(val31 >> 8) << 8) | (uint32(val32 >> 8) << 16) | (uint32(val33 >> 8) << 24)));

        bitPos0 += uint8(val00 + val01 + val02 + val03);
        bitPos1 += uint8(val10 + val11 + val12 + val13);
        bitPos2 += uint8(val20 + val21 + val22 + val23);
        bitPos3 += uint8(val30 + val31 + val32 + val33);
        n += 4;
    }

    if (n < szFrag) {
        uint64 state0 = uint64(BigEndian::readLong64(&buf0[bitPos0 >> 3])) << (bitPos0 & 7);
        uint64 state1 = uint64(BigEndian::readLong64(&buf1[bitPos1 >> 3])) << (bitPos1 & 7);
        uint64 state2 = uint64(BigEndian::readLong64(&buf2[bitPos2 >> 3])) << (bitPos2 & 7);
        uint64 state3 = uint64(BigEndian::readLong64(&buf3[bitPos3 >> 3])) << (bitPos3 & 7);

        while (n < szFrag) {
            const uint16 val0 = table[state0 >> 52]; state0 <<= uint8(val0); bitPos0 += uint8(val0);
            const uint16 val1 = table[state1 >> 52]; state1 <<= uint8(val1); bitPos1 += uint8(val1);
            const uint16 val2 = table[state2 >> 52]; state2 <<= uint8(val2); bitPos2 += uint8(val2);
            const uint16 val3 = table[state3 >> 52]; state3 <<= uint8(val3); bitPos3 += uint8(val3);

            block0[n] = kanzi::byte(val0 >> 8);
            block1[n] = kanzi::byte(val1 >> 8);
            block2[n] = kanzi::byte(val2 >> 8);
            block3[n] = kanzi::byte(val3 >> 8);
            n++;
        }
    }

    // Process any remaining bytes at the end of the whole chunk
    const uint count4 = 4 * szFrag;

    for (uint i = count4; i < count; i++)
        block[i] = kanzi::byte(_bitstream.readBits(8));

    return (int(bitPos0) == szBits0) && (int(bitPos1) == szBits1) &&
           (int(bitPos2) == szBits2) && (int(bitPos3) == szBits3);
}

int HuffmanDecoder::decodeV5(kanzi::byte block[], uint blkptr, uint count)
{
    uint startChunk = blkptr;
    const uint end = blkptr + count;

    while (startChunk < end) {
        const uint endChunk = min(startChunk + _chunkSize, end);
        const uint sizeChunk = endChunk - startChunk;

        // For each chunk, read code lengths, rebuild codes, rebuild decoding table
        const int alphabetSize = readLengths();

        if (alphabetSize <= 0)
            return startChunk - blkptr;

        if (alphabetSize == 1) {
            // Shortcut for chunks with only one symbol
            memset(&block[startChunk], _alphabet[0], size_t(endChunk - startChunk));
            startChunk = endChunk;
            continue;
        }

        if (buildDecodingTable(alphabetSize) == false)
            return -1;

        // Read number of streams. Only 1 steam supported for now
        if (_bitstream.readBits(2) != 0)
            return -1;

        // Read chunk size
        const int szBits = EntropyUtils::readVarInt(_bitstream);

        // A non-empty chunk with multiple symbols cannot have an empty
        // encoded payload. Treat it as malformed instead of reporting a
        // successful decode while leaving the destination untouched.
        if ((szBits <= 0) || (szBits > int(sizeChunk) * HuffmanCommon::MAX_SYMBOL_SIZE))
            return -1;

        // Read compressed data from bitstream
        {
            const int sz = (szBits + 7) >> 3;
            const uint minLenBuf = uint(max(sz + (sz >> 3), 1024));

            if (_bufferSize < minLenBuf) {
                kanzi::byte* buffer = new kanzi::byte[minLenBuf];
                delete[] _buffer;
                _buffer = buffer;
                _bufferSize = minLenBuf;
            }

            _bitstream.readBits(&_buffer[0], szBits);

            uint64 state = 0; // holds bits read from bitstream
            uint8 bits = 0; // number of available bits in state
            int idx = 0;
            uint n = startChunk;

            // Decode groups of four only while they fit in the requested
            // output chunk. A malformed payload can otherwise make the last
            // group write up to three bytes past endChunk before the final
            // payload-size check is reached.
            while ((idx < sz - 8) && (n <= endChunk) && (endChunk - n >= 4)) {
                const uint8 shift = (56 - bits) & -8;
                state = (state << shift) | (uint64(BigEndian::readLong64(&_buffer[idx])) >> 1 >> (63 - shift)); // handle shift = 0
                idx += (shift >> 3);
                uint8 bs = bits + shift - DECODING_BATCH_SIZE;
                const uint16 val0 = _table[(state >> bs) & TABLE_MASK];
                bs -= uint8(val0);
                const uint16 val1 = _table[(state >> bs) & TABLE_MASK];
                bs -= uint8(val1);
                const uint16 val2 = _table[(state >> bs) & TABLE_MASK];
                bs -= uint8(val2);
                const uint16 val3 = _table[(state >> bs) & TABLE_MASK];
                bs -= uint8(val3);
                bits = bs + DECODING_BATCH_SIZE;
                block[n + 0] = kanzi::byte(val0 >> 8);
                block[n + 1] = kanzi::byte(val1 >> 8);
                block[n + 2] = kanzi::byte(val2 >> 8);
                block[n + 3] = kanzi::byte(val3 >> 8);
                n += 4;
            }

            // Last bytes
            while (n < endChunk) {
                while ((bits < HuffmanCommon::MAX_SYMBOL_SIZE) && (idx < sz)) {
                    state = (state << 8) | uint64(_buffer[idx] & kanzi::byte(0xFF));
                    idx++;

                    // 'bits' may overshoot when idx == sz due to padding state bits
                    // It is necessary to compute proper _table indexes
                    // and has no consequence (except bits != 0 at end of chunk)
                    bits += 8;
                }

                // Sanity check
                if (bits > 64)
                    return n;

                uint16 val;

                if (bits >= DECODING_BATCH_SIZE)
                    val = _table[(state >> (bits - DECODING_BATCH_SIZE)) & TABLE_MASK];
                else
                    val = _table[(state << (DECODING_BATCH_SIZE - bits)) & TABLE_MASK];

                bits -= uint8(val);
                block[n++] = kanzi::byte(val >> 8);
            }

            if (((idx << 3) - int(int8(bits))) != szBits)
                return -1;
        }

        startChunk = endChunk;
    }

    return count;
}

int HuffmanDecoder::decodeOrder1(kanzi::byte block[], uint blkptr, uint count)
{
    if (_tablesOrder1 == nullptr) {
        _tablesOrder1 = new uint16[256 * (1 << 12)];
        memset(_tablesOrder1, 0, 256 * (1 << 12) * sizeof(uint16));
    }

    uint16* const tables = _tablesOrder1;

    for (uint start = 0; start < count;) {
        const uint size = min(uint(_chunkSize), count - start);
        kanzi::byte* dst = &block[blkptr + start];

        if (size < 32) {
            _bitstream.readBits(dst, size * 8);
            start += size;
            continue;
        }

        for (uint ctx = 0; ctx < 256; ctx++) {
            const int n = readLengths();
            uint16* table = &tables[ctx << 12];

            if (n == 0) {
                if (table[0] != 0)
                    memset(table, 0, (1 << 12) * sizeof(uint16));

                continue;
            }

            uint prevEnd = 0;

            for (int i = 0; i < n; i++) {
                const uint sym = _alphabet[i];
                const uint len = _sizes[sym];
                const uint begin = uint(_codes[sym]) << (12 - len);
                const uint end = begin + (1U << (12 - len));

                if ((begin < prevEnd) || (end > 4096))
                    return -1;

                if (begin > prevEnd)
                    memset(&table[prevEnd], 0, (begin - prevEnd) * sizeof(uint16));

                const uint16 val = uint16((sym << 8) | len);

                for (uint k = begin; k < end; k++)
                    table[k] = val;

                prevEnd = end;
            }

            if (prevEnd < 4096)
                memset(&table[prevEnd], 0, (4096 - prevEnd) * sizeof(uint16));
        }

        const uint fragSize = size / 4;
        uint nbBits[4];

        for (uint j = 0; j < 4; j++) {
            const int bits = EntropyUtils::readVarInt(_bitstream);

            if ((bits < int(fragSize)) || (bits > int(fragSize * 12)))
                return -1;

            nbBits[j] = uint(bits);
        }

        const uint fragStride = ((fragSize * 12 + 7) >> 3) + HUFFMAN_FRAGMENT_GUARD_BYTES;
        const uint minBufSize = 4 * fragStride;

        if (_bufferSize < minBufSize) {
            kanzi::byte* buffer = new kanzi::byte[minBufSize]();
            delete[] _buffer;
            _buffer = buffer;
            _bufferSize = minBufSize;
        }

        const int base0 = 0 * int(fragStride);
        const int base1 = 1 * int(fragStride);
        const int base2 = 2 * int(fragStride);
        const int base3 = 3 * int(fragStride);
        _bitstream.readBits(&_buffer[base0], nbBits[0]);
        _bitstream.readBits(&_buffer[base1], nbBits[1]);
        _bitstream.readBits(&_buffer[base2], nbBits[2]);
        _bitstream.readBits(&_buffer[base3], nbBits[3]);
        memset(&_buffer[base0 + ((nbBits[0] + 7) >> 3)], 0, HUFFMAN_FRAGMENT_GUARD_BYTES);
        memset(&_buffer[base1 + ((nbBits[1] + 7) >> 3)], 0, HUFFMAN_FRAGMENT_GUARD_BYTES);
        memset(&_buffer[base2 + ((nbBits[2] + 7) >> 3)], 0, HUFFMAN_FRAGMENT_GUARD_BYTES);
        memset(&_buffer[base3 + ((nbBits[3] + 7) >> 3)], 0, HUFFMAN_FRAGMENT_GUARD_BYTES);

        const kanzi::byte* const buf0 = &_buffer[base0];
        const kanzi::byte* const buf1 = &_buffer[base1];
        const kanzi::byte* const buf2 = &_buffer[base2];
        const kanzi::byte* const buf3 = &_buffer[base3];
        uint bitPos0 = 0, bitPos1 = 0, bitPos2 = 0, bitPos3 = 0;
        uint prev0 = 0, prev1 = 0, prev2 = 0, prev3 = 0;
        kanzi::byte* dst0 = &dst[0 * fragSize];
        kanzi::byte* dst1 = &dst[1 * fragSize];
        kanzi::byte* dst2 = &dst[2 * fragSize];
        kanzi::byte* dst3 = &dst[3 * fragSize];
        uint32 invalid = 0;
        uint n = 0;

        while (n + 4 <= fragSize) {
            uint64 state0 = uint64(BigEndian::readLong64(&buf0[bitPos0 >> 3])) << (bitPos0 & 7);
            uint64 state1 = uint64(BigEndian::readLong64(&buf1[bitPos1 >> 3])) << (bitPos1 & 7);
            uint64 state2 = uint64(BigEndian::readLong64(&buf2[bitPos2 >> 3])) << (bitPos2 & 7);
            uint64 state3 = uint64(BigEndian::readLong64(&buf3[bitPos3 >> 3])) << (bitPos3 & 7);

            const uint16 v00 = tables[(prev0 << 12) | uint(state0 >> 52)];
            const uint16 v10 = tables[(prev1 << 12) | uint(state1 >> 52)];
            const uint16 v20 = tables[(prev2 << 12) | uint(state2 >> 52)];
            const uint16 v30 = tables[(prev3 << 12) | uint(state3 >> 52)];
            const uint32 l00 = uint8(v00), l10 = uint8(v10), l20 = uint8(v20), l30 = uint8(v30);
            invalid |= (l00 - 1) | (l10 - 1) | (l20 - 1) | (l30 - 1);
            state0 <<= l00; state1 <<= l10; state2 <<= l20; state3 <<= l30;
            prev0 = v00 >> 8; prev1 = v10 >> 8; prev2 = v20 >> 8; prev3 = v30 >> 8;
            dst0[n + 0] = kanzi::byte(prev0); dst1[n + 0] = kanzi::byte(prev1);
            dst2[n + 0] = kanzi::byte(prev2); dst3[n + 0] = kanzi::byte(prev3);

            const uint16 v01 = tables[(prev0 << 12) | uint(state0 >> 52)];
            const uint16 v11 = tables[(prev1 << 12) | uint(state1 >> 52)];
            const uint16 v21 = tables[(prev2 << 12) | uint(state2 >> 52)];
            const uint16 v31 = tables[(prev3 << 12) | uint(state3 >> 52)];
            const uint32 l01 = uint8(v01), l11 = uint8(v11), l21 = uint8(v21), l31 = uint8(v31);
            invalid |= (l01 - 1) | (l11 - 1) | (l21 - 1) | (l31 - 1);
            state0 <<= l01; state1 <<= l11; state2 <<= l21; state3 <<= l31;
            prev0 = v01 >> 8; prev1 = v11 >> 8; prev2 = v21 >> 8; prev3 = v31 >> 8;
            dst0[n + 1] = kanzi::byte(prev0); dst1[n + 1] = kanzi::byte(prev1);
            dst2[n + 1] = kanzi::byte(prev2); dst3[n + 1] = kanzi::byte(prev3);

            const uint16 v02 = tables[(prev0 << 12) | uint(state0 >> 52)];
            const uint16 v12 = tables[(prev1 << 12) | uint(state1 >> 52)];
            const uint16 v22 = tables[(prev2 << 12) | uint(state2 >> 52)];
            const uint16 v32 = tables[(prev3 << 12) | uint(state3 >> 52)];
            const uint32 l02 = uint8(v02), l12 = uint8(v12), l22 = uint8(v22), l32 = uint8(v32);
            invalid |= (l02 - 1) | (l12 - 1) | (l22 - 1) | (l32 - 1);
            state0 <<= l02; state1 <<= l12; state2 <<= l22; state3 <<= l32;
            prev0 = v02 >> 8; prev1 = v12 >> 8; prev2 = v22 >> 8; prev3 = v32 >> 8;
            dst0[n + 2] = kanzi::byte(prev0); dst1[n + 2] = kanzi::byte(prev1);
            dst2[n + 2] = kanzi::byte(prev2); dst3[n + 2] = kanzi::byte(prev3);

            const uint16 v03 = tables[(prev0 << 12) | uint(state0 >> 52)];
            const uint16 v13 = tables[(prev1 << 12) | uint(state1 >> 52)];
            const uint16 v23 = tables[(prev2 << 12) | uint(state2 >> 52)];
            const uint16 v33 = tables[(prev3 << 12) | uint(state3 >> 52)];
            const uint32 l03 = uint8(v03), l13 = uint8(v13), l23 = uint8(v23), l33 = uint8(v33);
            invalid |= (l03 - 1) | (l13 - 1) | (l23 - 1) | (l33 - 1);
            prev0 = v03 >> 8; prev1 = v13 >> 8; prev2 = v23 >> 8; prev3 = v33 >> 8;
            dst0[n + 3] = kanzi::byte(prev0); dst1[n + 3] = kanzi::byte(prev1);
            dst2[n + 3] = kanzi::byte(prev2); dst3[n + 3] = kanzi::byte(prev3);

            bitPos0 += l00 + l01 + l02 + l03;
            bitPos1 += l10 + l11 + l12 + l13;
            bitPos2 += l20 + l21 + l22 + l23;
            bitPos3 += l30 + l31 + l32 + l33;
            n += 4;
        }

        if ((invalid >> 31) != 0)
            return -1;

        if (n < fragSize) {
            uint64 state0 = uint64(BigEndian::readLong64(&buf0[bitPos0 >> 3])) << (bitPos0 & 7);
            uint64 state1 = uint64(BigEndian::readLong64(&buf1[bitPos1 >> 3])) << (bitPos1 & 7);
            uint64 state2 = uint64(BigEndian::readLong64(&buf2[bitPos2 >> 3])) << (bitPos2 & 7);
            uint64 state3 = uint64(BigEndian::readLong64(&buf3[bitPos3 >> 3])) << (bitPos3 & 7);

            while (n < fragSize) {
                const uint16 v0 = tables[(prev0 << 12) | uint(state0 >> 52)];
                const uint16 v1 = tables[(prev1 << 12) | uint(state1 >> 52)];
                const uint16 v2 = tables[(prev2 << 12) | uint(state2 >> 52)];
                const uint16 v3 = tables[(prev3 << 12) | uint(state3 >> 52)];
                const uint8 l0 = uint8(v0), l1 = uint8(v1), l2 = uint8(v2), l3 = uint8(v3);

                if ((l0 == 0) || (l1 == 0) || (l2 == 0) || (l3 == 0))
                    return -1;

                state0 <<= l0; state1 <<= l1; state2 <<= l2; state3 <<= l3;
                bitPos0 += l0; bitPos1 += l1; bitPos2 += l2; bitPos3 += l3;
                prev0 = v0 >> 8; prev1 = v1 >> 8; prev2 = v2 >> 8; prev3 = v3 >> 8;
                dst0[n] = kanzi::byte(prev0);
                dst1[n] = kanzi::byte(prev1);
                dst2[n] = kanzi::byte(prev2);
                dst3[n] = kanzi::byte(prev3);
                n++;
            }
        }

        if ((bitPos0 != nbBits[0]) || (bitPos1 != nbBits[1]) ||
            (bitPos2 != nbBits[2]) || (bitPos3 != nbBits[3]))
            return -1;

        _bitstream.readBits(dst + 4 * fragSize, (size - 4 * fragSize) * 8);
        start += size;
    }

    return count;
}
