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
#include <cstring>
#include <stdexcept>
#include "LXFCodec.hpp"
#include "../Global.hpp"
#include "../Memory.hpp"

using namespace kanzi;

const int LXFCodec::HASH_MULT = 192;
const uint LXFCodec::HASH_LOG = 18;
const int LXFCodec::CHUNK_LOG = 22;
const int LXFCodec::MIN_MATCH = 2;
const int LXFCodec::MIN_ABSENT_CODES = 16;
const int LXFCodec::MAX_DISTINCT = 240;
const int LXFCodec::MIN_BLOCK_LENGTH = 64;
const int LXFCodec::HEADER_SIZE = 3;


LXFCodec::LXFCodec(const Context& ctx)
{
    _hashMult = ctx.getInt("lxfHashMult", HASH_MULT);
    const int hashLog = ctx.getInt("lxfHashLog", int(HASH_LOG));
    _chunkLog = ctx.getInt("lxfChunkLog", CHUNK_LOG);

    // Validate and clamp parameters
    if ((_hashMult < 2) || (_hashMult > 255))
        _hashMult = HASH_MULT;

    int validatedHashLog = hashLog;
    if ((validatedHashLog < 8) || (validatedHashLog > 24))
        validatedHashLog = int(HASH_LOG);

    if ((_chunkLog < 12) || (_chunkLog > 26))
        _chunkLog = CHUNK_LOG;

    _hashSize = 1 << validatedHashLog;
    _hashes = new int32[_hashSize];
}


LXFCodec::~LXFCodec()
{
    delete[] _hashes;
}


int LXFCodec::getMaxEncodedLength(int srcLen) const
{
    if (srcLen <= 0)
        return HEADER_SIZE;

    // Matches never expand. Overhead is 33 bytes/chunk (32-byte bitmap + EOC).
    // Chunks can be cut short by the 240-distinct cap (min chunk 241 bytes),
    // so bound with the worst-case chunk count.
    const int chunks = (srcLen + MAX_DISTINCT) / (MAX_DISTINCT + 1) + 1;
    return srcLen + 33 * chunks + HEADER_SIZE + 64;
}


inline int LXFCodec::findMatch(const byte src[], int pos, int ref, int limit)
{
    // Overlap-aware match extension: when k >= dist, compare against already
    // matched source bytes (standard LZ77 overlapping match semantics).
    const int dist = pos - ref;
    int k = 0;

    while ((k < limit) && (k < dist) && (src[pos + k] == src[ref + k]))
        k++;

    while ((k < limit) && (src[pos + k] == src[pos + k - dist]))
        k++;

    return k;
}


bool LXFCodec::forward(SliceArray<byte>& input, SliceArray<byte>& output, int count)
{
    if (count == 0)
        return true;

    if (count < MIN_BLOCK_LENGTH)
        return false;

    if (!SliceArray<byte>::isValid(input))
        throw std::invalid_argument("LXF codec: Invalid input block");

    if (!SliceArray<byte>::isValid(output))
        throw std::invalid_argument("LXF codec: Invalid output block");

    if ((count > input._length - input._index) || (input._array == output._array))
        return false;

    if (output._length - output._index < getMaxEncodedLength(count))
        return false;

    const byte* src = &input._array[input._index];
    byte* dst = &output._array[output._index];
    const int dstCapacity = output._length - output._index;
    const uint32 maskH = uint32(_hashSize - 1);
    const uint32 mult = uint32(_hashMult);
    const int chunkSize = 1 << _chunkLog;
    int32* const hashes = _hashes;

    memset(hashes, 0, sizeof(int32) * _hashSize);

    // Emit header: [M, H, chunkLog]
    dst[0] = byte(_hashMult);
    dst[1] = byte(Global::log2(uint32(_hashSize)));
    dst[2] = byte(_chunkLog);
    int dstIdx = HEADER_SIZE;
    uint32 hh = 0;
    int pos = 0;

    while (pos < count) {
        // Determine chunk extent: cap by chunk size and distinct-byte alphabet
        bool seen[256] = { false };
        int distinct = 0;
        int cend = pos;
        const int limit = std::min(pos + chunkSize, count);

        while (cend < limit) {
            const int c = int(src[cend]);

            if (seen[c] == false) {
                if (distinct == MAX_DISTINCT)
                    break; // keep >= MIN_ABSENT_CODES absent codes

                seen[c] = true;
                distinct++;
            }

            cend++;
        }

        const int K = 256 - distinct; // absent count
        const int maxShort = K - 1;   // MIN_MATCH = 2

        // Build absent codes array (ascending order)
        byte codes[256];
        int nbCodes = 0;

        for (int b = 0; b < 256; b++) {
            if (seen[b] == false)
                codes[nbCodes++] = byte(b);
        }

        // Emit 32-byte literal bitmap (LSB first)
        if (dstIdx + 32 > dstCapacity)
            return false;

        for (int b = 0; b < 32; b++) {
            int byteVal = 0;

            for (int j = 0; j < 8; j++) {
                if (seen[b * 8 + j])
                    byteVal |= 1 << j;
            }

            dst[dstIdx++] = byte(byteVal);
        }

        // Encode tokens
        while (pos < cend) {
            const int c = int(src[pos]);
            const int32 ref = hashes[hh & maskH];
            int len = 0;

            if ((ref != pos) && (int(src[ref]) == c)) {
                int lim = cend - pos;
                len = findMatch(src, pos, ref, lim);
            }

            if (len < MIN_MATCH) {
                // Emit literal
                if (dstIdx >= dstCapacity)
                    return false;

                dst[dstIdx++] = byte(c);
                hashes[hh & maskH] = pos;
                hh = hashUpdate(hh, uint32(c), mult);
                pos++;
                continue;
            }

            // Emit match
            if (len <= maxShort) {
                if (dstIdx >= dstCapacity)
                    return false;

                dst[dstIdx++] = codes[len - 1];
            }
            else {
                if (dstIdx >= dstCapacity)
                    return false;

                dst[dstIdx++] = codes[K - 1]; // LONG marker

                // Emit ULEB128 of (len - maxShort)
                uint32 excess = uint32(len - maxShort);

                while (excess >= 128) {
                    if (dstIdx >= dstCapacity)
                        return false;

                    dst[dstIdx++] = byte((excess & 127) | 128);
                    excess >>= 7;
                }

                if (dstIdx >= dstCapacity)
                    return false;

                dst[dstIdx++] = byte(excess);
            }

            // Update hash for each matched byte
            for (int k = 0; k < len; k++) {
                hashes[hh & maskH] = pos;
                hh = hashUpdate(hh, uint32(src[pos]), mult);
                pos++;
            }
        }

        // Emit EOC
        if (dstIdx >= dstCapacity)
            return false;

        dst[dstIdx++] = codes[0];
    }

    if (dstIdx > count - count / 100)
        return false;

    input._index += count;
    output._index += dstIdx;
    return true;
}


bool LXFCodec::inverse(SliceArray<byte>& input, SliceArray<byte>& output, int count)
{
    if (count == 0)
        return true;

    if (count < HEADER_SIZE + 33) // header + min chunk (32 bitmap + EOC)
        return false;

    if (!SliceArray<byte>::isValid(input))
        throw std::invalid_argument("LXF codec: Invalid input block");

    if (!SliceArray<byte>::isValid(output))
        throw std::invalid_argument("LXF codec: Invalid output block");

    if ((count > input._length - input._index) || (input._array == output._array))
        return false;

    const byte* src = &input._array[input._index];
    byte* dst = &output._array[output._index];
    const int dstCapacity = output._length - output._index;

    // Read header: [M, H, chunkLog]
    const int hashMult = int(src[0]);
    const int hashLog = int(src[1]);
    // chunkLog (src[2]) is encoder-only, not needed for decoding

    if ((hashMult < 2) || (hashLog < 8) || (hashLog > 24))
        return false;

    const int hashSize = 1 << hashLog;

    // Allocate or reallocate hash table if size differs
    if (_hashSize != hashSize) {
        delete[] _hashes;
        _hashes = new int32[hashSize];
        _hashSize = hashSize;
    }

    int32* const hashes = _hashes;
    memset(hashes, 0, sizeof(int32) * hashSize);

    const uint32 maskH = uint32(hashSize - 1);
    const uint32 mult = uint32(hashMult);
    int srcIdx = HEADER_SIZE;
    int dstIdx = 0;
    uint32 hh = 0;

    while (srcIdx < count) {
        // Read 32-byte literal bitmap
        if (count - srcIdx < 32)
            return false;

        bool seen[256] = { false };

        for (int b = 0; b < 32; b++) {
            const int byteVal = int(src[srcIdx++]);

            for (int j = 0; j < 8; j++) {
                if ((byteVal & (1 << j)) != 0)
                    seen[b * 8 + j] = true;
            }
        }

        // Build lengths array from absent bytes (ascending order)
        // lengths[b] = -1 for literals (present bytes)
        // lengths[b] = rank for absent bytes (0=EOC, 1..K-2=short, K-1=LONG)
        int lengths[256];
        int nbCodes = 0;

        for (int b = 0; b < 256; b++) {
            if (seen[b])
                lengths[b] = -1; // literal
            else
                lengths[b] = nbCodes++;
        }

        if (nbCodes < MIN_ABSENT_CODES)
            return false;

        const int maxShort = nbCodes - 1;
        bool endChunk = false;

        // Process tokens
        while (srcIdx < count) {
            const int token = int(src[srcIdx++]);
            const int rank = lengths[token];

            if (rank == -1) {
                // Literal
                if (dstIdx >= dstCapacity)
                    return false;

                dst[dstIdx] = byte(token);
                hashes[hh & maskH] = dstIdx;
                hh = hashUpdate(hh, uint32(token), mult);
                dstIdx++;
                continue;
            }

            if (rank == 0) {
                // EOC
                endChunk = true;
                break;
            }

            int len;

            if (rank == nbCodes - 1) {
                // LONG: read ULEB128 excess
                uint32 excess = 0;
                uint32 shift = 0;
                int b;

                do {
                    if ((srcIdx >= count) || (shift > 28))
                        return false;

                    b = int(src[srcIdx++]);
                    excess |= uint32(b & 127) << shift;
                    shift += 7;
                } while (b >= 128);

                len = maxShort + int(excess);
            }
            else {
                // Short match: rank 1..K-2, length = rank + 1 (MIN_MATCH=2)
                len = rank + 1;
            }

            // Look up match reference
            const int32 ref = hashes[hh & maskH];

            if (ref >= dstIdx)
                return false;

            if (len > dstCapacity - dstIdx)
                return false;

            // Copy match and update hash for each byte.
            // Read from ref + k (not dstIdx - dist + k) since dstIdx advances
            // each iteration. For overlapping matches (k >= dist), ref + k
            // reads bytes written by earlier iterations of this loop (LZ77
            // overlapping copy semantics).
            for (int k = 0; k < len; k++) {
                const byte c = dst[ref + k];
                dst[dstIdx] = c;
                hashes[hh & maskH] = dstIdx;
                hh = hashUpdate(hh, uint32(c), mult);
                dstIdx++;
            }
        }

        if ((endChunk == false) || (srcIdx > count))
            return false;
    }

    input._index += count;
    output._index += dstIdx;
    return true;
}
