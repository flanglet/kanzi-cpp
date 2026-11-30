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
        kanzi::byte* buffer = new kanzi::byte[minBufSize];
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
    int idx0 = base0;
    int idx1 = base1;
    int idx2 = base2;
    int idx3 = base3;

    // Read all compressed data from bitstream
    _bitstream.readBits(&_buffer[idx0], szBits0);
    _bitstream.readBits(&_buffer[idx1], szBits1);
    _bitstream.readBits(&_buffer[idx2], szBits2);
    _bitstream.readBits(&_buffer[idx3], szBits3);
    memset(&_buffer[idx0 + ((szBits0 + 7) >> 3)], 0, HUFFMAN_FRAGMENT_GUARD_BYTES);
    memset(&_buffer[idx1 + ((szBits1 + 7) >> 3)], 0, HUFFMAN_FRAGMENT_GUARD_BYTES);
    memset(&_buffer[idx2 + ((szBits2 + 7) >> 3)], 0, HUFFMAN_FRAGMENT_GUARD_BYTES);
    memset(&_buffer[idx3 + ((szBits3 + 7) >> 3)], 0, HUFFMAN_FRAGMENT_GUARD_BYTES);

    // State variables for each of the four parallel streams
    uint64 state0 = 0, state1 = 0, state2 = 0, state3 = 0; // bits read from bitstream
    uint8 bits0 = 0, bits1 = 0, bits2 = 0, bits3 = 0;      // number of available bits in state

#define READ_STATE(state, idx, bits) do {\
       const uint8 shift = (56 - bits) & -8; \
       bits += (shift - DECODING_BATCH_SIZE); \
       state = (state << shift) | (uint64(BigEndian::readLong64(&_buffer[idx])) >> 1 >> (63 - shift)); /* handle shift = 0 */ \
       idx += (shift >> 3); \
    } while (0);

    const int szFrag = count / 4;
    kanzi::byte* block0 = &block[0 * szFrag];
    kanzi::byte* block1 = &block[1 * szFrag];
    kanzi::byte* block2 = &block[2 * szFrag];
    kanzi::byte* block3 = &block[3 * szFrag];
    int n = 0;

    while (n < szFrag - 4) {
        // Fill 64 bits of state from the bitstream for each stream
        READ_STATE(state0, idx0, bits0);
        READ_STATE(state1, idx1, bits1);
        READ_STATE(state2, idx2, bits2);
        READ_STATE(state3, idx3, bits3);

        // Decompress 4 symbols per stream while keeping the decoded values short-lived.
        const uint16 val00 = _table[(state0 >> bits0) & TABLE_MASK]; bits0 -= uint8(val00);
        const uint16 val10 = _table[(state1 >> bits1) & TABLE_MASK]; bits1 -= uint8(val10);
        const uint16 val20 = _table[(state2 >> bits2) & TABLE_MASK]; bits2 -= uint8(val20);
        const uint16 val30 = _table[(state3 >> bits3) & TABLE_MASK]; bits3 -= uint8(val30);

        block0[n + 0] = kanzi::byte(val00 >> 8);
        block1[n + 0] = kanzi::byte(val10 >> 8);
        block2[n + 0] = kanzi::byte(val20 >> 8);
        block3[n + 0] = kanzi::byte(val30 >> 8);

        const uint16 val01 = _table[(state0 >> bits0) & TABLE_MASK]; bits0 -= uint8(val01);
        const uint16 val11 = _table[(state1 >> bits1) & TABLE_MASK]; bits1 -= uint8(val11);
        const uint16 val21 = _table[(state2 >> bits2) & TABLE_MASK]; bits2 -= uint8(val21);
        const uint16 val31 = _table[(state3 >> bits3) & TABLE_MASK]; bits3 -= uint8(val31);

        block0[n + 1] = kanzi::byte(val01 >> 8);
        block1[n + 1] = kanzi::byte(val11 >> 8);
        block2[n + 1] = kanzi::byte(val21 >> 8);
        block3[n + 1] = kanzi::byte(val31 >> 8);

        const uint16 val02 = _table[(state0 >> bits0) & TABLE_MASK]; bits0 -= uint8(val02);
        const uint16 val12 = _table[(state1 >> bits1) & TABLE_MASK]; bits1 -= uint8(val12);
        const uint16 val22 = _table[(state2 >> bits2) & TABLE_MASK]; bits2 -= uint8(val22);
        const uint16 val32 = _table[(state3 >> bits3) & TABLE_MASK]; bits3 -= uint8(val32);

        block0[n + 2] = kanzi::byte(val02 >> 8);
        block1[n + 2] = kanzi::byte(val12 >> 8);
        block2[n + 2] = kanzi::byte(val22 >> 8);
        block3[n + 2] = kanzi::byte(val32 >> 8);

        const uint16 val03 = _table[(state0 >> bits0) & TABLE_MASK]; bits0 -= uint8(val03);
        const uint16 val13 = _table[(state1 >> bits1) & TABLE_MASK]; bits1 -= uint8(val13);
        const uint16 val23 = _table[(state2 >> bits2) & TABLE_MASK]; bits2 -= uint8(val23);
        const uint16 val33 = _table[(state3 >> bits3) & TABLE_MASK]; bits3 -= uint8(val33);

        block0[n + 3] = kanzi::byte(val03 >> 8);
        block1[n + 3] = kanzi::byte(val13 >> 8);
        block2[n + 3] = kanzi::byte(val23 >> 8);
        block3[n + 3] = kanzi::byte(val33 >> 8);

        bits0 += DECODING_BATCH_SIZE;
        bits1 += DECODING_BATCH_SIZE;
        bits2 += DECODING_BATCH_SIZE;
        bits3 += DECODING_BATCH_SIZE;
        n += 4;
    }

    // Fill 64 bits of state from the bitstream for each stream
    READ_STATE(state0, idx0, bits0);
    READ_STATE(state1, idx1, bits1);
    READ_STATE(state2, idx2, bits2);
    READ_STATE(state3, idx3, bits3);

    while (n < szFrag) {
        // Decompress 1 symbol per stream
        const uint16 val0 = _table[(state0 >> bits0) & TABLE_MASK]; bits0 -= uint8(val0);
        const uint16 val1 = _table[(state1 >> bits1) & TABLE_MASK]; bits1 -= uint8(val1);
        const uint16 val2 = _table[(state2 >> bits2) & TABLE_MASK]; bits2 -= uint8(val2);
        const uint16 val3 = _table[(state3 >> bits3) & TABLE_MASK]; bits3 -= uint8(val3);

        block0[n] = kanzi::byte(val0 >> 8);
        block1[n] = kanzi::byte(val1 >> 8);
        block2[n] = kanzi::byte(val2 >> 8);
        block3[n] = kanzi::byte(val3 >> 8);
        n++;
    }

    // Process any remaining bytes at the end of the whole chunk
    const uint count4 = 4 * szFrag;

    for (uint i = count4; i < count; i++)
        block[i] = kanzi::byte(_bitstream.readBits(8));

    const int used0 = ((idx0 - base0) << 3) - (int(int8(bits0)) + DECODING_BATCH_SIZE);
    const int used1 = ((idx1 - base1) << 3) - (int(int8(bits1)) + DECODING_BATCH_SIZE);
    const int used2 = ((idx2 - base2) << 3) - (int(int8(bits2)) + DECODING_BATCH_SIZE);
    const int used3 = ((idx3 - base3) << 3) - (int(int8(bits3)) + DECODING_BATCH_SIZE);

    return (used0 == szBits0) && (used1 == szBits1) &&
           (used2 == szBits2) && (used3 == szBits3);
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
            kanzi::byte* buffer = new kanzi::byte[minBufSize];
            delete[] _buffer;
            _buffer = buffer;
            _bufferSize = minBufSize;
        }

        const int base0 = 0 * int(fragStride);
        const int base1 = 1 * int(fragStride);
        const int base2 = 2 * int(fragStride);
        const int base3 = 3 * int(fragStride);
        int idx0 = base0, idx1 = base1, idx2 = base2, idx3 = base3;

        _bitstream.readBits(&_buffer[idx0], nbBits[0]);
        _bitstream.readBits(&_buffer[idx1], nbBits[1]);
        _bitstream.readBits(&_buffer[idx2], nbBits[2]);
        _bitstream.readBits(&_buffer[idx3], nbBits[3]);
        memset(&_buffer[idx0 + ((nbBits[0] + 7) >> 3)], 0, HUFFMAN_FRAGMENT_GUARD_BYTES);
        memset(&_buffer[idx1 + ((nbBits[1] + 7) >> 3)], 0, HUFFMAN_FRAGMENT_GUARD_BYTES);
        memset(&_buffer[idx2 + ((nbBits[2] + 7) >> 3)], 0, HUFFMAN_FRAGMENT_GUARD_BYTES);
        memset(&_buffer[idx3 + ((nbBits[3] + 7) >> 3)], 0, HUFFMAN_FRAGMENT_GUARD_BYTES);

        uint64 state0 = 0, state1 = 0, state2 = 0, state3 = 0;
        uint8 bits0 = 0, bits1 = 0, bits2 = 0, bits3 = 0;
        uint prev0 = 0, prev1 = 0, prev2 = 0, prev3 = 0;
        kanzi::byte* dst0 = &dst[0 * fragSize];
        kanzi::byte* dst1 = &dst[1 * fragSize];
        kanzi::byte* dst2 = &dst[2 * fragSize];
        kanzi::byte* dst3 = &dst[3 * fragSize];
        uint8 invalid = 0;
        uint n = 0;

        while (n + 4 < fragSize) {
            READ_STATE(state0, idx0, bits0);
            READ_STATE(state1, idx1, bits1);
            READ_STATE(state2, idx2, bits2);
            READ_STATE(state3, idx3, bits3);

            for (uint k = 0; k < 4; k++) {
                const uint16 v0 = tables[(prev0 << 12) | ((state0 >> bits0) & TABLE_MASK)];
                const uint16 v1 = tables[(prev1 << 12) | ((state1 >> bits1) & TABLE_MASK)];
                const uint16 v2 = tables[(prev2 << 12) | ((state2 >> bits2) & TABLE_MASK)];
                const uint16 v3 = tables[(prev3 << 12) | ((state3 >> bits3) & TABLE_MASK)];
                const uint8 l0 = uint8(v0), l1 = uint8(v1), l2 = uint8(v2), l3 = uint8(v3);
                invalid |= (l0 == 0) | (l1 == 0) | (l2 == 0) | (l3 == 0);
                bits0 -= l0; bits1 -= l1; bits2 -= l2; bits3 -= l3;
                prev0 = v0 >> 8; prev1 = v1 >> 8; prev2 = v2 >> 8; prev3 = v3 >> 8;
                dst0[n + k] = kanzi::byte(prev0);
                dst1[n + k] = kanzi::byte(prev1);
                dst2[n + k] = kanzi::byte(prev2);
                dst3[n + k] = kanzi::byte(prev3);
            }

            bits0 += DECODING_BATCH_SIZE;
            bits1 += DECODING_BATCH_SIZE;
            bits2 += DECODING_BATCH_SIZE;
            bits3 += DECODING_BATCH_SIZE;
            n += 4;
        }

        if (invalid != 0)
            return -1;

        READ_STATE(state0, idx0, bits0);
        READ_STATE(state1, idx1, bits1);
        READ_STATE(state2, idx2, bits2);
        READ_STATE(state3, idx3, bits3);

        while (n < fragSize) {
            const uint16 v0 = tables[(prev0 << 12) | ((state0 >> bits0) & TABLE_MASK)];
            const uint16 v1 = tables[(prev1 << 12) | ((state1 >> bits1) & TABLE_MASK)];
            const uint16 v2 = tables[(prev2 << 12) | ((state2 >> bits2) & TABLE_MASK)];
            const uint16 v3 = tables[(prev3 << 12) | ((state3 >> bits3) & TABLE_MASK)];
            const uint8 l0 = uint8(v0), l1 = uint8(v1), l2 = uint8(v2), l3 = uint8(v3);

            if ((l0 == 0) || (l1 == 0) || (l2 == 0) || (l3 == 0))
                return -1;

            bits0 -= l0; bits1 -= l1; bits2 -= l2; bits3 -= l3;
            prev0 = v0 >> 8; prev1 = v1 >> 8; prev2 = v2 >> 8; prev3 = v3 >> 8;
            dst0[n] = kanzi::byte(prev0);
            dst1[n] = kanzi::byte(prev1);
            dst2[n] = kanzi::byte(prev2);
            dst3[n] = kanzi::byte(prev3);
            n++;
        }

        const int used0 = ((idx0 - base0) << 3) - (int(int8(bits0)) + DECODING_BATCH_SIZE);
        const int used1 = ((idx1 - base1) << 3) - (int(int8(bits1)) + DECODING_BATCH_SIZE);
        const int used2 = ((idx2 - base2) << 3) - (int(int8(bits2)) + DECODING_BATCH_SIZE);
        const int used3 = ((idx3 - base3) << 3) - (int(int8(bits3)) + DECODING_BATCH_SIZE);

        if ((used0 != int(nbBits[0])) || (used1 != int(nbBits[1])) ||
            (used2 != int(nbBits[2])) || (used3 != int(nbBits[3])))
            return -1;

        _bitstream.readBits(dst + 4 * fragSize, (size - 4 * fragSize) * 8);
        start += size;
    }

    return count;
}
