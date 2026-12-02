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

#include "HuffmanEncoder.hpp"
#include "EntropyUtils.hpp"
#include "ExpGolombEncoder.hpp"
#include "../Global.hpp"
#include "../Memory.hpp"

using namespace kanzi;
using namespace std;

// The chunk size indicates how many bytes are encoded (per block) before
// resetting the frequency stats. 0 means that frequencies calculated at the
// beginning of the block apply to the whole block.
HuffmanEncoder::HuffmanEncoder(OutputBitStream& bitstream, int order, int chunkSize) : _bitstream(bitstream)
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
    _freqs = nullptr;
    _codesOrder1 = nullptr;
    reset();
}

HuffmanEncoder::~HuffmanEncoder()
{
    _dispose();
    delete[] _buffer;
    delete[] _freqs;
    delete[] _codesOrder1;
}

bool HuffmanEncoder::reset()
{
    for (uint16 i = 0; i < 256; i++)
        _codes[i] = i;

    return true;
}

// Rebuild Huffman codes
int HuffmanEncoder::updateFrequencies(uint freqs[])
{
    int count = 0;
    uint16 sizes[256] = { 0 };
    uint alphabet[256] = { 0 };

    for (int i = 0; i < 256; i++) {
        _codes[i] = 0;

        if (freqs[i] > 0)
            alphabet[count++] = i;
    }

    EntropyUtils::encodeAlphabet(_bitstream, alphabet, 256, count);

    if (count == 0)
        return 0;

    if (count == 1) {
        _codes[alphabet[0]] = 1 << 12;
        sizes[alphabet[0]] = 1;
    }
    else {
        uint ranks[256]; // sorted ranks

        for (int i = 0; i < count; i++)
            ranks[i] = (freqs[alphabet[i]] << 8) | alphabet[i];

        int maxCodeLen = computeCodeLengths(sizes, ranks, count);

        if (maxCodeLen == 0)
            throw invalid_argument("Could not generate Huffman codes: invalid code length 0");

        if (maxCodeLen > HuffmanCommon::MAX_SYMBOL_SIZE) {
            maxCodeLen = limitCodeLengths(alphabet, freqs, sizes, ranks, count);

            if (maxCodeLen == 0)
                throw invalid_argument("Could not generate Huffman codes: invalid code length 0");
        }

        if (maxCodeLen > HuffmanCommon::MAX_SYMBOL_SIZE) {
            uint16 n = 0;

            for (int i = 0; i < count; i++) {
                _codes[alphabet[i]] = n;
                sizes[alphabet[i]] = 8;
                n++;
            }
        }
        else {
            memcpy(ranks, alphabet, size_t(count) * sizeof(uint));
            HuffmanCommon::generateCanonicalCodes(sizes, _codes, ranks, count);
        }
    }

    // Transmit code lengths only, freqs and codes do not matter
    ExpGolombEncoder egenc(_bitstream, true);
    uint16 prevSize = 2;

    // Pack size and code (size <= MAX_SYMBOL_SIZE bits)
    // Unary encode the code length differences
    for (int i = 0; i < count; i++) {
        const int s = alphabet[i];
        _codes[s] |= uint16(sizes[s] << 12);
        egenc.encodeByte(kanzi::byte(sizes[s] - prevSize));
        prevSize = sizes[s];
    }

    return count;
}


int HuffmanEncoder::limitCodeLengths(const uint alphabet[], uint freqs[], uint16 sizes[], uint ranks[], int count) const
{
    (void)alphabet;
    int kSum = 0;

    // Clamp over-the-limit sizes to MAX_SYMBOL_SIZE and sum Kraft weights in units of 2^-MAX_SYMBOL_SIZE
    for (int i = 0; i < count; i++) {
        const uint s = ranks[i];

        if (sizes[s] > HuffmanCommon::MAX_SYMBOL_SIZE)
            sizes[s] = HuffmanCommon::MAX_SYMBOL_SIZE;

        kSum += (1 << (HuffmanCommon::MAX_SYMBOL_SIZE - sizes[s]));
    }

    int debt = kSum - (1 << HuffmanCommon::MAX_SYMBOL_SIZE);

    if (debt <= 0)
        return HuffmanCommon::MAX_SYMBOL_SIZE;

    // Repay Kraft excess by lengthening lowest-cost symbols (freqs[s] / 2^idx)
    while (debt > 0) {
        int bestI = -1;
        int bestStep = 0;
        uint64 bestCost = ~uint64(0);

        for (int i = 0; i < count; i++) {
            const uint s = ranks[i];
            const int idx = HuffmanCommon::MAX_SYMBOL_SIZE - 1 - sizes[s];

            if (idx < 0)
                continue;

            const int step = 1 << idx;

            if (step > debt)
                break;

            const uint64 cost = (uint64(freqs[s]) << (HuffmanCommon::MAX_SYMBOL_SIZE - 1)) >> idx;

            if (cost < bestCost) {
                bestCost = cost;
                bestI = i;
                bestStep = step;
            }
        }

        if (bestI >= 0) {
            sizes[ranks[bestI]]++;
            debt -= bestStep;
        }
        else {
            for (int i = 0; i < count; i++) {
                const uint s = ranks[i];

                if (sizes[s] < HuffmanCommon::MAX_SYMBOL_SIZE) {
                    const int idx = HuffmanCommon::MAX_SYMBOL_SIZE - 1 - sizes[s];
                    sizes[s]++;
                    debt -= (1 << idx);
                    break;
                }
            }
        }
    }

    // Reclaim any Kraft surplus (-debt) by shortening the highest-frequency eligible symbols
    int spare = -debt;

    while (spare > 0) {
        int bestI = -1;
        int bestStep = 0;

        for (int i = count - 1; i >= 0; i--) {
            const uint s = ranks[i];

            if (sizes[s] <= 1)
                continue;

            const int step = 1 << (HuffmanCommon::MAX_SYMBOL_SIZE - sizes[s]);

            if (step <= spare) {
                bestI = i;
                bestStep = step;
                break;
            }
        }

        if (bestI < 0)
            break;

        sizes[ranks[bestI]]--;
        spare -= bestStep;
    }

    return HuffmanCommon::MAX_SYMBOL_SIZE;
}


// Called only when more than 1 symbol
int HuffmanEncoder::computeCodeLengths(uint16 sizes[], uint ranks[], int count) const
{
    // Sort ranks by increasing freqs (first key) and increasing value (second key).
    // Since ranks[] is populated in ascending symbol order and max freq <= 524288,
    // use a branchless counting/radix sort for count >= 24, or insertion sort for small count.
    uint freqs[256];

    if (count < 24) {
        for (int i = 1; i < count; i++) {
            const uint v = ranks[i];
            int j = i - 1;

            while ((j >= 0) && (ranks[j] > v)) {
                ranks[j + 1] = ranks[j];
                j--;
            }

            ranks[j + 1] = v;
        }
    }
    else {
        uint16 c0[256] = { 0 };
        uint16 c1[256] = { 0 };
        uint maxF = 0;

        for (int i = 0; i < count; i++) {
            const uint f = ranks[i] >> 8;
            maxF |= f;
            c0[f & 0xFF]++;
            c1[(f >> 8) & 0xFF]++;
        }

        uint16 o0 = 0, o1 = 0;

        for (int i = 0; i < 256; i++) {
            const uint16 n0 = c0[i];
            c0[i] = o0;
            o0 += n0;
            const uint16 n1 = c1[i];
            c1[i] = o1;
            o1 += n1;
        }

        uint tmp[256];

        for (int i = 0; i < count; i++) {
            const uint r = ranks[i];
            tmp[c0[(r >> 8) & 0xFF]++] = r;
        }

        if (maxF < 256) {
            memcpy(ranks, tmp, size_t(count) * sizeof(uint));
        }
        else if (maxF < 65536) {
            for (int i = 0; i < count; i++) {
                const uint r = tmp[i];
                ranks[c1[(r >> 16) & 0xFF]++] = r;
            }
        }
        else {
            uint16 c2[16] = { 0 };

            for (int i = 0; i < count; i++) {
                const uint r = tmp[i];
                c2[(r >> 24) & 0x0F]++;
                ranks[c1[(r >> 16) & 0xFF]++] = r;
            }

            uint16 o2 = 0;

            for (int i = 0; i < 16; i++) {
                const uint16 n2 = c2[i];
                c2[i] = o2;
                o2 += n2;
            }

            for (int i = 0; i < count; i++) {
                const uint r = ranks[i];
                tmp[c2[(r >> 24) & 0x0F]++] = r;
            }

            memcpy(ranks, tmp, size_t(count) * sizeof(uint));
        }
    }

    if ((ranks[0] >> 8) == 0)
        return 0;

    for (int i = 0; i < count; i++) {
        freqs[i] = ranks[i] >> 8;
        ranks[i] = ranks[i] & 0xFF;
    }

    // See [In-Place Calculation of Minimum-Redundancy Codes]
    // by Alistair Moffat & Jyrki Katajainen
    computeInPlaceSizesPhase1(freqs, count);
    const int maxCodeLen = computeInPlaceSizesPhase2(freqs, count);

    for (int i = 0; i < count; i++)
        sizes[ranks[i]] = uint16(freqs[i]);

    return maxCodeLen;
}

void HuffmanEncoder::computeInPlaceSizesPhase1(uint data[], int n)
{
    for (int s = 0, r = 0, t = 0; t < n - 1; t++) {
        uint sum = 0;

        for (int i = 0; i < 2; i++) {
            if ((s >= n) || ((r < t) && (data[r] < data[s]))) {
                sum += data[r];
                data[r] = t;
                r++;
                continue;
            }

            sum += data[s];

            if (s > t)
                data[s] = 0;

            s++;
        }

        data[t] = sum;
    }
}

// n must be at least 2
// return max symbol length
uint HuffmanEncoder::computeInPlaceSizesPhase2(uint data[], int n)
{
    if (n < 2)
        return 0;

    uint topLevel = n - 2; //root
    uint depth = 1;
    uint totalNodesAtLevel = 2;

    while (n > 0) {
        uint k = topLevel;

        while ((k != 0) && (data[k - 1] >= topLevel))
            k--;

        const int internalNodesAtLevel = topLevel - k;
        const int leavesAtLevel = totalNodesAtLevel - internalNodesAtLevel;

        for (int j = 0; j < leavesAtLevel; j++)
            data[--n] = depth;

        totalNodesAtLevel = internalNodesAtLevel << 1;
        topLevel = k;
        depth++;
    }

    return depth - 1;
}


int HuffmanEncoder::encode(const kanzi::byte block[], uint blkptr, uint count)
{
    if (count == 0)
        return 0;

    switch (_order) {
    case 0:
        return encodeOrder0(block, blkptr, count);

    case 1:
        return encodeOrder1(block, blkptr, count);

    default:
        throw invalid_argument("Huffman codec: The order must be 0 or 1");
    }
}


// Dynamically compute the frequencies for every chunk of data in the block
int HuffmanEncoder::encodeOrder0(const kanzi::byte block[], uint blkptr, uint count)
{
    const uint sz = uint(_chunkSize);
    const uint minLenBuf = max(min(sz + (sz >> 3), 2 * count), uint(65536));

    if (_bufferSize < minLenBuf) {
        kanzi::byte* buffer = new kanzi::byte[minLenBuf];
        delete[] _buffer;
        _buffer = buffer;
        _bufferSize = minLenBuf;
    }

    uint startChunk = blkptr;
    const uint end = startChunk + count;

    while (startChunk < end) {
        // Update frequencies and rebuild Huffman codes
        const uint sizeChunk = min(uint(_chunkSize), end - startChunk);

        if (sizeChunk < 32) {
            // Special case for small chunks
            _bitstream.writeBits(&block[startChunk], 8 * sizeChunk);
        }
        else {
            uint freqs[256] = { 0 };
            Global::computeHistogram(&block[startChunk], sizeChunk, freqs);

            // Skip chunk if only one symbol
            if (updateFrequencies(freqs) > 1) {
                encodeChunk(&block[startChunk], sizeChunk);
            }
        }

        startChunk += sizeChunk;
    }

    return count;
}


// count is at least 32
void HuffmanEncoder::encodeChunk(const kanzi::byte block[], uint count)
{
    uint nbBits[4] = { 0 };
    const uint szFrag = count / 4;
    const uint szFrag4 = szFrag & ~3;
    const uint szBuf = _bufferSize / 4;

    // Encode chunk
    for (int j = 0; j < 4; j++) {
        const kanzi::byte* src = &block[j * szFrag];
        kanzi::byte* buf = &_buffer[j * szBuf];
        int idx = 0;
        int bits = 0; // number of accumulated bits
        uint64 state = 0;

        // Encode fragments sequentially
        for (uint i = 0; i < szFrag4; i += 4) {
            const uint16 code0 = _codes[int(src[i])];
            const uint16 codeLen0 = code0 >> 12;
            const uint16 code1 = _codes[int(src[i + 1])];
            const uint16 codeLen1 = code1 >> 12;
            const uint16 code2 = _codes[int(src[i + 2])];
            const uint16 codeLen2 = code2 >> 12;
            const uint16 code3 = _codes[int(src[i + 3])];
            const uint16 codeLen3 = code3 >> 12;

            const uint32 pack01 = (uint32(code0 & 0x0FFF) << codeLen1) | uint32(code1 & 0x0FFF);
            const uint32 pack23 = (uint32(code2 & 0x0FFF) << codeLen3) | uint32(code3 & 0x0FFF);
            state = (state << (codeLen0 + codeLen1)) | uint64(pack01);
            state = (state << (codeLen2 + codeLen3)) | uint64(pack23);

            bits += (codeLen0 + codeLen1 + codeLen2 + codeLen3);
            BigEndian::writeLong64(&buf[idx], state << (64 - bits)); // bits cannot be 0
            idx += (bits >> 3);
            bits &= 7;
        }

        // Fragment last bytes
        for (uint i = szFrag4; i < szFrag; i++) {
            const uint16 code = _codes[int(src[i])];
            const uint16 codeLen = code >> 12;
            state = (state << codeLen) | uint64(code & 0x0FFF);
            bits += codeLen;
        }

        nbBits[j] = (idx * 8) + bits;

        while (bits >= 8) {
            bits -= 8;
            buf[idx++] = kanzi::byte(state >> bits);
        }

        if (bits > 0)
            buf[idx++] = kanzi::byte(state << (8 - bits));
    }

    // Write chunk size in bits
    EntropyUtils::writeVarInt(_bitstream, nbBits[0]);
    EntropyUtils::writeVarInt(_bitstream, nbBits[1]);
    EntropyUtils::writeVarInt(_bitstream, nbBits[2]);
    EntropyUtils::writeVarInt(_bitstream, nbBits[3]);

    // Write compressed data to bitstream
    _bitstream.writeBits(&_buffer[0 * szBuf], nbBits[0]);
    _bitstream.writeBits(&_buffer[1 * szBuf], nbBits[1]);
    _bitstream.writeBits(&_buffer[2 * szBuf], nbBits[2]);
    _bitstream.writeBits(&_buffer[3 * szBuf], nbBits[3]);

    // Chunk last bytes
    const uint count4 = 4 * szFrag;

    for (uint i = count4; i < count; i++)
        _bitstream.writeBits(uint64(block[i]), 8);
}

// Four independent fragments, each starting with context zero.
// Headers use the same alphabet and canonical lengths as order zero.
int HuffmanEncoder::encodeOrder1(const kanzi::byte block[], uint blkptr, uint count)
{
    if (_freqs == nullptr)
        _freqs = new uint[256 * 256];

    if (_codesOrder1 == nullptr)
        _codesOrder1 = new uint16[256 * 256];

    uint* const freqs = _freqs;
    uint16* const codes = _codesOrder1;

    for (uint start = 0; start < count;) {
        const uint size = min(uint(_chunkSize), count - start);
        const kanzi::byte* src = &block[blkptr + start];

        if (size < 32) {
            _bitstream.writeBits(src, size * 8);
            start += size;
            continue;
        }

        memset(freqs, 0, 256 * 256 * sizeof(uint));
        const uint fragSize = size / 4;
        Global::computeHistogram(&src[0 * fragSize], int(fragSize), freqs, false, false);
        Global::computeHistogram(&src[1 * fragSize], int(fragSize), freqs, false, false);
        Global::computeHistogram(&src[2 * fragSize], int(fragSize), freqs, false, false);
        Global::computeHistogram(&src[3 * fragSize], int(fragSize), freqs, false, false);

        for (uint ctx = 0; ctx < 256; ctx++) {
            uint* const f = &freqs[ctx << 8];
            int count = 0;

            for (int i = 0; i < 256; i++)
                count += (f[i] != 0 ? 1 : 0);

            if (count == 0) {
                // FULL_ALPHABET (0) + ALPHABET_0 (1)
                _bitstream.writeBits(1, 2);
                continue;
            }

            updateFrequencies(f);
            memcpy(&codes[ctx << 8], _codes, sizeof(_codes));
        }

        // At most twelve bits per symbol, plus padding for the final byte.
        const uint stride = ((fragSize * 12 + 7) >> 3) + 1;
        // Keep a write-ahead guard for the 64-bit batch stores below.
        const uint minBufSize = 4 * stride + 8;

        if (_bufferSize < minBufSize) {
            kanzi::byte* buffer = new kanzi::byte[minBufSize];
            delete[] _buffer;
            _buffer = buffer;
            _bufferSize = minBufSize;
        }

        kanzi::byte* const payload = _buffer;
        uint nbBits[4] = { 0 };
        const uint start0 = 0 * fragSize;
        const uint start1 = 1 * fragSize;
        const uint start2 = 2 * fragSize;
        const uint start3 = 3 * fragSize;
        uint prev0 = 0, prev1 = 0, prev2 = 0, prev3 = 0;
        uint64 state0 = 0, state1 = 0, state2 = 0, state3 = 0;
        uint bits0 = 0, bits1 = 0, bits2 = 0, bits3 = 0;
        uint pos0 = 0 * stride, pos1 = 1 * stride, pos2 = 2 * stride, pos3 = 3 * stride;
        const uint fragSize4 = fragSize & ~3U;

        for (uint i = 0; i < fragSize4; i += 4) {
#define ENCODE_O1_QUAD(base, prev, state, bits, pos) do { \
                const uint s0 = uint(src[base + i]); \
                const uint16 c0 = codes[(prev << 8) | s0]; \
                const uint s1 = uint(src[base + i + 1]); \
                const uint16 c1 = codes[(s0 << 8) | s1]; \
                const uint s2 = uint(src[base + i + 2]); \
                const uint16 c2 = codes[(s1 << 8) | s2]; \
                const uint s3 = uint(src[base + i + 3]); \
                const uint16 c3 = codes[(s2 << 8) | s3]; \
                prev = s3; \
                const uint l0 = c0 >> 12, l1 = c1 >> 12, l2 = c2 >> 12, l3 = c3 >> 12; \
                const uint32 p01 = (uint32(c0 & 0x0FFF) << l1) | uint32(c1 & 0x0FFF); \
                const uint32 p23 = (uint32(c2 & 0x0FFF) << l3) | uint32(c3 & 0x0FFF); \
                state = (state << (l0 + l1)) | uint64(p01); \
                state = (state << (l2 + l3)) | uint64(p23); \
                bits += l0 + l1 + l2 + l3; \
                BigEndian::writeLong64(&payload[pos], state << (64 - bits)); \
                pos += bits >> 3; \
                bits &= 7; \
            } while (0)

            ENCODE_O1_QUAD(start0, prev0, state0, bits0, pos0);
            ENCODE_O1_QUAD(start1, prev1, state1, bits1, pos1);
            ENCODE_O1_QUAD(start2, prev2, state2, bits2, pos2);
            ENCODE_O1_QUAD(start3, prev3, state3, bits3, pos3);
#undef ENCODE_O1_QUAD
        }

        uint prevs[4] = { prev0, prev1, prev2, prev3 };
        uint64 states[4] = { state0, state1, state2, state3 };
        uint bitss[4] = { bits0, bits1, bits2, bits3 };
        uint poss[4] = { pos0, pos1, pos2, pos3 };

        for (uint j = 0; j < 4; j++) {
            uint prev = prevs[j];
            uint64 state = states[j];
            uint bits = bitss[j];
            uint pos = poss[j];
            const uint fStart = j * fragSize;
            const uint fEnd = fStart + fragSize;

            for (uint i = fStart + fragSize4; i < fEnd; i++) {
                const uint16 code = codes[(prev << 8) | uint(src[i])];
                const uint codeLen = code >> 12;
                state = (state << codeLen) | uint64(code & 0x0FFF);
                bits += codeLen;
                prev = uint(src[i]);
            }

            nbBits[j] = (pos - j * stride) * 8 + bits;

            while (bits >= 8) {
                bits -= 8;
                payload[pos++] = kanzi::byte(state >> bits);
            }

            if (bits != 0)
                payload[pos] = kanzi::byte(state << (8 - bits));
        }

        for (uint j = 0; j < 4; j++)
            EntropyUtils::writeVarInt(_bitstream, nbBits[j]);

        for (uint j = 0; j < 4; j++)
            _bitstream.writeBits(&payload[j * stride], nbBits[j]);

        _bitstream.writeBits(src + 4 * fragSize, (size - 4 * fragSize) * 8);
        start += size;
    }

    return count;
}
