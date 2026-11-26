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

#include <stdexcept>

#include "FSDCodec.hpp"
#include "../Global.hpp"
#include "../Magic.hpp"
#include "../Memory.hpp"

using namespace kanzi;
using namespace std;


const int FSDCodec::MIN_LENGTH = 1024;
const kanzi::byte FSDCodec::ESCAPE_TOKEN = kanzi::byte(255);
const kanzi::byte FSDCodec::DELTA_CODING = kanzi::byte(0);
const kanzi::byte FSDCodec::XOR_CODING = kanzi::byte(1);
// Built from 32-bit literals so C++98 -pedantic accepts them without 'ull'.
const uint64 FSDCodec::SWAR_MASK_01 = (uint64(0x01010101u) << 32) | uint64(0x01010101u);
const uint64 FSDCodec::SWAR_MASK_7F = (uint64(0x7F7F7F7Fu) << 32) | uint64(0x7F7F7F7Fu);
const uint64 FSDCodec::SWAR_MASK_80 = (uint64(0x80808080u) << 32) | uint64(0x80808080u);

const int8 FSDCodec::ZIGZAG2[256] = {
             0,    -1,     1,    -2,     2,     -3,    3,    -4,
             4,    -5,     5,    -6,     6,     -7,    7,    -8,
             8,    -9,     9,   -10,    10,    -11,   11,   -12,
            12,   -13,    13,   -14,    14,    -15,   15,   -16,
            16,   -17,    17,   -18,    18,    -19,   19,   -20,
            20,   -21,    21,   -22,    22,    -23,   23,   -24,
            24,   -25,    25,   -26,    26,    -27,   27,   -28,
            28,   -29,    29,   -30,    30,    -31,   31,   -32,
            32,   -33,    33,   -34,    34,    -35,   35,   -36,
            36,   -37,    37,   -38,    38,    -39,   39,   -40,
            40,   -41,    41,   -42,    42,    -43,   43,   -44,
            44,   -45,    45,   -46,    46,    -47,   47,   -48,
            48,   -49,    49,   -50,    50,    -51,   51,   -52,
            52,   -53,    53,   -54,    54,    -55,   55,   -56,
            56,   -57,    57,   -58,    58,    -59,   59,   -60,
            60,   -61,    61,   -62,    62,    -63,   63,   -64,
            64,   -65,    65,   -66,    66,    -67,   67,   -68,
            68,   -69,    69,   -70,    70,    -71,   71,   -72,
            72,   -73,    73,   -74,    74,    -75,   75,   -76,
            76,   -77,    77,   -78,    78,    -79,   79,   -80,
            80,   -81,    81,   -82,    82,    -83,   83,   -84,
            84,   -85,    85,   -86,    86,    -87,   87,   -88,
            88,   -89,    89,   -90,    90,    -91,   91,   -92,
            92,   -93,    93,   -94,    94,    -95,   95,   -96,
            96,   -97,    97,   -98,    98,    -99,   99,  -100,
           100,  -101,   101,  -102,   102,   -103,  103,  -104,
           104,  -105,   105,  -106,   106,   -107,  107,  -108,
           108,  -109,   109,  -110,   110,   -111,  111,  -112,
           112,  -113,   113,  -114,   114,   -115,  115,  -116,
           116,  -117,   117,  -118,   118,   -119,  119,  -120,
           120,  -121,   121,  -122,   122,   -123,  123,  -124,
           124,  -125,   125,  -126,   126,   -127,  127,  -128,
};

// Branchless unsigned ZigZag for one byte (avoids signed negative-shift UB).
KANZI_ALWAYS_INLINE uint8 FSDCodec::zigzagByte(kanzi::byte cur, kanzi::byte prev)
{
    const uint residual = uint(uint8(int(cur) - int(prev)));
    return uint8((residual << 1) ^ (0u - (residual >> 7)));
}

// Compute 8 independent byte differences (a - b) and ZigZag codes in one 64-bit word.
KANZI_ALWAYS_INLINE uint64 FSDCodec::zigzagSwar64(uint64 a, uint64 b)
{
    // Bit-7 guards stop borrows from crossing into neighboring byte lanes.
    const uint64 residual = ((a | SWAR_MASK_80) - (b & SWAR_MASK_7F)) ^ ((a ^ ~b) & SWAR_MASK_80);
    const uint64 msb = residual & SWAR_MASK_80;
    // Turn bit 7 into 0xFF/0x00 per lane without borrowing across lanes.
    const uint64 sign = msb | (msb - (msb >> 7));
    return ((residual & SWAR_MASK_7F) << 1) ^ sign;
}

// Reverse ZigZag encoding across 8 byte lanes in parallel.
KANZI_ALWAYS_INLINE uint64 FSDCodec::unzigzagSwar64(uint64 v)
{
    const uint64 lsb = v & SWAR_MASK_01;
    const uint64 m = lsb << 7;
    // Expand lane bit 0 into a 0xFF (odd) or 0x00 (even) mask per byte.
    const uint64 sign = m | (m - lsb);
    return ((v >> 1) & SWAR_MASK_7F) ^ sign;
}

// Add 8 byte lanes modulo 256 while discarding carries between lanes.
KANZI_ALWAYS_INLINE uint64 FSDCodec::addBytesSwar64(uint64 a, uint64 b)
{
    return ((a & SWAR_MASK_7F) + (b & SWAR_MASK_7F)) ^ ((a ^ b) & SWAR_MASK_80);
}

// Read 4 bytes at a time in little-endian order so lag 1..3 shifts stay endian-independent.
void FSDCodec::sampleHistograms(const kanzi::byte src[], int count10, int count5, uint histo[7][256])
{
    memset(&histo[0][0], 0, sizeof(uint) * 7 * 256);

    for (int s = 0; s < 3; s++) {
        const kanzi::byte* in = &src[s * (2 * count5)];
        int i = count10;
        uint32 p16 = uint32(LittleEndian::readInt32(&in[i - 16]));
        uint32 p12 = uint32(LittleEndian::readInt32(&in[i - 12]));
        uint32 p8  = uint32(LittleEndian::readInt32(&in[i - 8]));
        uint32 p4  = uint32(LittleEndian::readInt32(&in[i - 4]));

        for (; i + 4 <= count5; i += 4) {
            const uint32 cur = uint32(LittleEndian::readInt32(&in[i]));
            const uint32 x1  = cur ^ ((cur << 8) | (p4 >> 24));
            const uint32 x2  = cur ^ ((cur << 16) | (p4 >> 16));
            const uint32 x3  = cur ^ ((cur << 24) | (p4 >> 8));
            const uint32 x4  = cur ^ p4;
            const uint32 x8  = cur ^ p8;
            const uint32 x16 = cur ^ p16;

            histo[0][uint8(cur)]++;        histo[0][uint8(cur >> 8)]++;
            histo[0][uint8(cur >> 16)]++;  histo[0][uint8(cur >> 24)]++;
            histo[1][uint8(x1)]++;         histo[1][uint8(x1 >> 8)]++;
            histo[1][uint8(x1 >> 16)]++;   histo[1][uint8(x1 >> 24)]++;
            histo[2][uint8(x2)]++;         histo[2][uint8(x2 >> 8)]++;
            histo[2][uint8(x2 >> 16)]++;   histo[2][uint8(x2 >> 24)]++;
            histo[3][uint8(x3)]++;         histo[3][uint8(x3 >> 8)]++;
            histo[3][uint8(x3 >> 16)]++;   histo[3][uint8(x3 >> 24)]++;
            histo[4][uint8(x4)]++;         histo[4][uint8(x4 >> 8)]++;
            histo[4][uint8(x4 >> 16)]++;   histo[4][uint8(x4 >> 24)]++;
            histo[5][uint8(x8)]++;         histo[5][uint8(x8 >> 8)]++;
            histo[5][uint8(x8 >> 16)]++;   histo[5][uint8(x8 >> 24)]++;
            histo[6][uint8(x16)]++;        histo[6][uint8(x16 >> 8)]++;
            histo[6][uint8(x16 >> 16)]++;  histo[6][uint8(x16 >> 24)]++;

            p16 = p12;
            p12 = p8;
            p8  = p4;
            p4  = cur;
        }

        for (; i < count5; i++) {
            const kanzi::byte b = in[i];
            histo[0][int(b)]++;
            histo[1][int(b ^ in[i - 1])]++;
            histo[2][int(b ^ in[i - 2])]++;
            histo[3][int(b ^ in[i - 3])]++;
            histo[4][int(b ^ in[i - 4])]++;
            histo[5][int(b ^ in[i - 8])]++;
            histo[6][int(b ^ in[i - 16])]++;
        }
    }
}

void FSDCodec::forwardBucketed(const kanzi::byte src[], kanzi::byte dst[], int srcEnd, int dist, int& dstIdx)
{
    const int bucketLength = 1 << 15;
    const int tileLength = dist * bucketLength;

    for (int tileStart = 0; tileStart < srcEnd; tileStart += tileLength) {
        const int tileEnd = tileStart + min(tileLength, srcEnd - tileStart);
        const int firstStart = tileStart + ((tileStart == 0) ? dist : 0);
        kanzi::byte* outs[8];
        int cur = dstIdx;

        // Compute each lane's output offset upfront so we can read src linearly while writing lane buckets.
        for (int lane = 0; lane < dist; lane++) {
            outs[lane] = &dst[cur];
            const int fp = firstStart + lane;
            cur += (fp < tileEnd) ? ((tileEnd - 1 - fp) / dist + 1) : 0;
        }

        dstIdx = cur;
        int pos = firstStart;
        int outIdx = 0;

        // Read src sequentially in 64-bit chunks so delta+zigzag vectorizes cleanly before scattering.
        if (dist == 2) {
            for (; pos + 8 <= tileEnd; pos += 8, outIdx += 4) {
                const uint64 a = uint64(LittleEndian::readLong64(&src[pos]));
                const uint64 b = uint64(LittleEndian::readLong64(&src[pos - 2]));
                const uint64 z = zigzagSwar64(a, b);
                const uint32 e0 = uint32(uint8(z)) | (uint32(uint8(z >> 16)) << 8) |
                                  (uint32(uint8(z >> 32)) << 16) | (uint32(uint8(z >> 48)) << 24);
                const uint32 e1 = uint32(uint8(z >> 8)) | (uint32(uint8(z >> 24)) << 8) |
                                  (uint32(uint8(z >> 40)) << 16) | (uint32(uint8(z >> 56)) << 24);
                LittleEndian::writeInt32(&outs[0][outIdx], int32(e0));
                LittleEndian::writeInt32(&outs[1][outIdx], int32(e1));
            }
        }
        else if (dist == 4) {
            for (; pos + 16 <= tileEnd; pos += 16, outIdx += 4) {
                const uint64 a0 = uint64(LittleEndian::readLong64(&src[pos + 0]));
                const uint64 b0 = uint64(LittleEndian::readLong64(&src[pos - 4]));
                const uint64 a1 = uint64(LittleEndian::readLong64(&src[pos + 8]));
                const uint64 b1 = uint64(LittleEndian::readLong64(&src[pos + 4]));
                const uint64 z0 = zigzagSwar64(a0, b0);
                const uint64 z1 = zigzagSwar64(a1, b1);
                const uint32 e0 = uint32(uint8(z0))       | (uint32(uint8(z0 >> 32)) << 8) |
                                  (uint32(uint8(z1)) << 16)       | (uint32(uint8(z1 >> 32)) << 24);
                const uint32 e1 = uint32(uint8(z0 >> 8))  | (uint32(uint8(z0 >> 40)) << 8) |
                                  (uint32(uint8(z1 >> 8)) << 16)  | (uint32(uint8(z1 >> 40)) << 24);
                const uint32 e2 = uint32(uint8(z0 >> 16)) | (uint32(uint8(z0 >> 48)) << 8) |
                                  (uint32(uint8(z1 >> 16)) << 16) | (uint32(uint8(z1 >> 48)) << 24);
                const uint32 e3 = uint32(uint8(z0 >> 24)) | (uint32(uint8(z0 >> 56)) << 8) |
                                  (uint32(uint8(z1 >> 24)) << 16) | (uint32(uint8(z1 >> 56)) << 24);
                LittleEndian::writeInt32(&outs[0][outIdx], int32(e0));
                LittleEndian::writeInt32(&outs[1][outIdx], int32(e1));
                LittleEndian::writeInt32(&outs[2][outIdx], int32(e2));
                LittleEndian::writeInt32(&outs[3][outIdx], int32(e3));
            }
        }
        else { // dist == 8
            for (; pos + 8 <= tileEnd; pos += 8, outIdx++) {
                const uint64 a = uint64(LittleEndian::readLong64(&src[pos]));
                const uint64 b = uint64(LittleEndian::readLong64(&src[pos - 8]));
                const uint64 z = zigzagSwar64(a, b);
                outs[0][outIdx] = kanzi::byte(uint8(z));
                outs[1][outIdx] = kanzi::byte(uint8(z >> 8));
                outs[2][outIdx] = kanzi::byte(uint8(z >> 16));
                outs[3][outIdx] = kanzi::byte(uint8(z >> 24));
                outs[4][outIdx] = kanzi::byte(uint8(z >> 32));
                outs[5][outIdx] = kanzi::byte(uint8(z >> 40));
                outs[6][outIdx] = kanzi::byte(uint8(z >> 48));
                outs[7][outIdx] = kanzi::byte(uint8(z >> 56));
            }
        }

        // dist is a power of two (2, 4, or 8), so masking gives the lane for leftover bytes.
        int idxs[8] = { outIdx, outIdx, outIdx, outIdx, outIdx, outIdx, outIdx, outIdx };
        const int mask = dist - 1;

        for (; pos < tileEnd; pos++) {
            const int lane = (pos - firstStart) & mask;
            outs[lane][idxs[lane]++] = kanzi::byte(zigzagByte(src[pos], src[pos - dist]));
        }
    }
}

bool FSDCodec::forward(SliceArray<kanzi::byte>& input, SliceArray<kanzi::byte>& output, int count)
{
    if (count == 0)
        return true;

    if (!SliceArray<kanzi::byte>::isValid(input))
        throw invalid_argument("FSD codec: Invalid input block");

    if (!SliceArray<kanzi::byte>::isValid(output))
        throw invalid_argument("FSD codec: Invalid output block");

    if (input._array == output._array)
        return false;

    // If too small or larger than available input, skip
    if ((count < MIN_LENGTH) || (count > input._length - input._index))
        return false;

    if (output._length - output._index < getMaxEncodedLength(count))
        return false;

    if (_pCtx != nullptr) {
        Global::DataType dt = (Global::DataType) _pCtx->getInt("dataType", Global::UNDEFINED);

        if ((dt != Global::UNDEFINED) && (dt != Global::MULTIMEDIA) && (dt != Global::BIN))
            return false;
    }

    const kanzi::byte* src = &input._array[input._index];
    kanzi::byte* dst = &output._array[output._index];
    uint magic = Magic::getType(src);

    // Skip detection except for a few candidate types
    switch (magic) {
        case Magic::BMP_MAGIC:
        case Magic::RIFF_MAGIC:
        case Magic::PBM_MAGIC:
        case Magic::PGM_MAGIC:
        case Magic::PPM_MAGIC:
        case Magic::NO_MAGIC:
           break;
        default:
           return false;
    }

    const int srcEnd = count;
    const int count10 = count / 10;
    const int count5 = 2 * count10; // count5=count/5 does not guarantee count5=2*count10 !
    uint histo[7][256];
    sampleHistograms(src, count10, count5, histo);

    // Find if entropy is lower post transform
    int minIdx = 0;
    int ent[7];

    for (int i = 0; i < 7; i++) {
        ent[i] = Global::computeOrder0Entropy1024(3 * count10, histo[i]);

        if (ent[i] < ent[minIdx])
            minIdx = i;
    }

    // If not better, quick exit
    if (ent[minIdx] >= ent[0]) {
        if (_pCtx != nullptr)
            _pCtx->putInt("dataType", Global::detectSimpleType(3 * count10, histo[0]));

        return false;
    }

    const int distances[7] = { 0, 1, 2, 3, 4, 8, 16 };
    const int dist = distances[minIdx];
    const kanzi::byte coding = DELTA_CODING;

    // Keep triplet-correlated data interleaved since phase bucketing can
    // disrupt downstream matches for this layout.
    const bool bucketed = (dist > 1) && (dist != 3) && (dist != 16);
    const kanzi::byte mode = kanzi::byte(int(coding) | (bucketed == true ? 2 : 0));
    dst[0] = mode;
    dst[1] = kanzi::byte(dist);
    memcpy(&dst[2], &src[0], size_t(dist));
    int srcIdx = dist;
    int dstIdx = dist + 2;

    // Emit modified bytes. The bucketed layout keeps each phase together.
    if (bucketed == true) {
        forwardBucketed(src, dst, srcEnd, dist, dstIdx);
        srcIdx = srcEnd;
    }
    else {
        while (srcIdx + 8 <= srcEnd) {
            uint64 a;
            uint64 b;
            memcpy(&a, &src[srcIdx], 8);
            memcpy(&b, &src[srcIdx - dist], 8);
            const uint64 z = zigzagSwar64(a, b);
            memcpy(&dst[dstIdx], &z, 8);
            srcIdx += 8;
            dstIdx += 8;
        }

        while (srcIdx < srcEnd) {
            dst[dstIdx++] = kanzi::byte(zigzagByte(src[srcIdx], src[srcIdx - dist]));
            srcIdx++;
        }
    }

    // Count into two separate rows (histo[1] and histo[2]) so repeated identical bytes
    // do not update the same counter back-to-back, and leave histo[0] intact if we reject.
    memset(&histo[1][0], 0, sizeof(uint) * 2 * 256);
    const kanzi::byte* out1 = &dst[count5 * 1];
    const kanzi::byte* out2 = &dst[count5 * 3];
    int oi = 0;

    for (; oi + 4 <= count10; oi += 4) {
        const uint32 v1 = uint32(LittleEndian::readInt32(&out1[oi]));
        const uint32 v2 = uint32(LittleEndian::readInt32(&out2[oi]));
        histo[1][uint8(v1)]++;        histo[2][uint8(v1 >> 8)]++;
        histo[1][uint8(v1 >> 16)]++;  histo[2][uint8(v1 >> 24)]++;
        histo[1][uint8(v2)]++;        histo[2][uint8(v2 >> 8)]++;
        histo[1][uint8(v2 >> 16)]++;  histo[2][uint8(v2 >> 24)]++;
    }

    for (; oi < count10; oi++) {
        histo[1][int(out1[oi])]++;
        histo[2][int(out2[oi])]++;
    }

    for (int b = 0; b < 256; b++)
        histo[1][b] += histo[2][b];

    const int entropy = Global::computeOrder0Entropy1024(count5, histo[1]);

    if (entropy * 100 >= ent[0] * 99) {
        if (_pCtx != nullptr)
            _pCtx->putInt("dataType", Global::detectSimpleType(3 * count10, histo[0]));

        return false;
    }

    // Only mark as MULTIMEDIA once accepted so a rejected block does not mislead downstream codecs.
    if (_pCtx != nullptr)
        _pCtx->putInt("dataType", Global::MULTIMEDIA);

    input._index += srcIdx;
    output._index += dstIdx;
    return true; // Allowed to expand
}

// Keep pre-v7 escape-token decoding in a separate helper out of the hot v7+ loop.
bool FSDCodec::inverseLegacy(const kanzi::byte src[], kanzi::byte dst[], int srcEnd, int dstEnd,
                             int dist, kanzi::byte mode, int& srcIdx, int& dstIdx)
{
    if (mode == DELTA_CODING) {
        while ((srcIdx < srcEnd) && (dstIdx < dstEnd)) {
            if (src[srcIdx] != ESCAPE_TOKEN) {
                const int value = int(src[srcIdx]);
                const int delta = (value >> 1) ^ -(value & 1);
                dst[dstIdx] = kanzi::byte(int(dst[dstIdx - dist]) + delta);
                srcIdx++;
                dstIdx++;
                continue;
            }

            srcIdx++;

            if (srcIdx == srcEnd)
                return false;

            dst[dstIdx] = src[srcIdx] ^ dst[dstIdx - dist];
            srcIdx++;
            dstIdx++;
        }

        return true;
    }

    if (mode == XOR_CODING) {
        if (dist == 16) {
            while ((srcIdx + 16 <= srcEnd) && (dstIdx + 16 <= dstEnd)) {
                KANZI_MEM_XOR16(&dst[dstIdx], &src[srcIdx], &dst[dstIdx - 16]);
                srcIdx += 16;
                dstIdx += 16;
            }
        }
        else if (dist == 8) {
            while ((srcIdx + 8 <= srcEnd) && (dstIdx + 8 <= dstEnd)) {
                KANZI_MEM_XOR8(&dst[dstIdx], &src[srcIdx], &dst[dstIdx - 8]);
                srcIdx += 8;
                dstIdx += 8;
            }
        }

        while ((srcIdx < srcEnd) && (dstIdx < dstEnd)) {
            dst[dstIdx] = src[srcIdx] ^ dst[dstIdx - dist];
            srcIdx++;
            dstIdx++;
        }

        return true;
    }

    return false;
}

bool FSDCodec::inverse(SliceArray<kanzi::byte>& input, SliceArray<kanzi::byte>& output, int count)
{
    const int bsVersion = (_pCtx == nullptr) ? 7 : _pCtx->getInt("bsVersion", 7);

    if (count == 0)
        return true;

    if (!SliceArray<kanzi::byte>::isValid(input))
        throw invalid_argument("FSD codec: Invalid input block");

    if (!SliceArray<kanzi::byte>::isValid(output))
        throw invalid_argument("FSD codec: Invalid output block");

    if (input._array == output._array)
        return false;

    if (count < 4)
        return false;

    if (count > input._length - input._index)
        return false;

    const int srcEnd = count;
    const int dstEnd = output._length - output._index;
    const kanzi::byte* src = &input._array[input._index];
    kanzi::byte* dst = &output._array[output._index];

    // Retrieve mode & step value
    const kanzi::byte mode = src[0];
    const int modeValue = int(mode);
    const kanzi::byte coding = kanzi::byte(modeValue & 1);
    const bool bucketed = ((modeValue & 2) != 0);
    const int dist = int(src[1]);

    // Sanity check
    if ((dist < 1) || ((dist > 4) && (dist != 8) && (dist != 16)))
        return false;

    if ((bsVersion >= 7) ? ((modeValue & ~3) != 0) : (modeValue > 1))
        return false;

    const int dataLength = count - 2;

    // v7+ decodes one byte per coded byte (no escapes), so we can check dst size before writing.
    if ((count < dist + 2) || (dist > dstEnd) ||
        ((bsVersion >= 7) && (dataLength > dstEnd)))
        return false;

    // Emit first bytes
    memcpy(&dst[0], &src[2], size_t(dist));
    int srcIdx = dist + 2;
    int dstIdx = dist;

    // Recover original bytes
    if (KANZI_UNLIKELY(bsVersion < 7)) {
        if (inverseLegacy(src, dst, srcEnd, dstEnd, dist, mode, srcIdx, dstIdx) == false)
            return false;
    }
    else if (bucketed) {
        // Every coded byte maps to a distinct position in dst[dist..dataLength-1], so bounds are already guaranteed.
        const int bucketLength = 1 << 15;
        const int tileLength = dist * bucketLength;

        if (coding == DELTA_CODING) {
            for (int tileStart = 0; tileStart < dataLength; tileStart += tileLength) {
                const int tileEnd = tileStart + min(tileLength, dataLength - tileStart);

                for (int lane = 0; lane < dist; lane++) {
                    const int firstPos = tileStart + lane + ((tileStart == 0) ? dist : 0);

                    if (firstPos >= tileEnd)
                        continue;

                    // Keep the lane running sum in a local variable instead of re-reading dst[pos - dist].
                    uint8 acc = uint8(dst[firstPos - dist]);
                    int pos = firstPos;

                    for (; pos + 3 * dist < tileEnd; pos += 4 * dist) {
                        const int8 d0 = ZIGZAG2[uint8(src[srcIdx + 0])];
                        const int8 d1 = ZIGZAG2[uint8(src[srcIdx + 1])];
                        const int8 d2 = ZIGZAG2[uint8(src[srcIdx + 2])];
                        const int8 d3 = ZIGZAG2[uint8(src[srcIdx + 3])];
                        srcIdx += 4;
                        acc = uint8(acc + d0);
                        dst[pos] = kanzi::byte(acc);
                        acc = uint8(acc + d1);
                        dst[pos + dist] = kanzi::byte(acc);
                        acc = uint8(acc + d2);
                        dst[pos + 2 * dist] = kanzi::byte(acc);
                        acc = uint8(acc + d3);
                        dst[pos + 3 * dist] = kanzi::byte(acc);
                    }

                    for (; pos < tileEnd; pos += dist) {
                        acc = uint8(acc + ZIGZAG2[uint8(src[srcIdx++])]);
                        dst[pos] = kanzi::byte(acc);
                    }
                }
            }
        }
        else {
            for (int tileStart = 0; tileStart < dataLength; tileStart += tileLength) {
                const int tileEnd = tileStart + min(tileLength, dataLength - tileStart);

                for (int lane = 0; lane < dist; lane++) {
                    const int firstPos = tileStart + lane + ((tileStart == 0) ? dist : 0);

                    for (int pos = firstPos; pos < tileEnd; pos += dist)
                        dst[pos] = src[srcIdx++] ^ dst[pos - dist];
                }
            }
        }

        dstIdx = dataLength;
    }
    else if (coding == DELTA_CODING) {
        // For dist >= 8, each group of 8 bytes depends only on bytes dist earlier, so 8-byte SWAR works without reloading dst.
        if (dist == 16) {
            uint64 prev0 = uint64(LittleEndian::readLong64(&dst[0]));
            uint64 prev1 = uint64(LittleEndian::readLong64(&dst[8]));

            while (srcIdx + 16 <= srcEnd) {
                const uint64 v0 = uint64(LittleEndian::readLong64(&src[srcIdx]));
                const uint64 v1 = uint64(LittleEndian::readLong64(&src[srcIdx + 8]));
                prev0 = addBytesSwar64(prev0, unzigzagSwar64(v0));
                prev1 = addBytesSwar64(prev1, unzigzagSwar64(v1));
                LittleEndian::writeLong64(&dst[dstIdx], int64(prev0));
                LittleEndian::writeLong64(&dst[dstIdx + 8], int64(prev1));
                srcIdx += 16;
                dstIdx += 16;
            }
        }
        else if (dist == 8) {
            uint64 prev = uint64(LittleEndian::readLong64(&dst[0]));

            while (srcIdx + 8 <= srcEnd) {
                const uint64 v = uint64(LittleEndian::readLong64(&src[srcIdx]));
                prev = addBytesSwar64(prev, unzigzagSwar64(v));
                LittleEndian::writeLong64(&dst[dstIdx], int64(prev));
                srcIdx += 8;
                dstIdx += 8;
            }
        }
        else if (dist == 3) {
            // Keep the 3 lane running sums in local variables instead of re-reading dst on every byte.
            uint8 a0 = uint8(dst[0]);
            uint8 a1 = uint8(dst[1]);
            uint8 a2 = uint8(dst[2]);

            while (srcIdx + 6 <= srcEnd) {
                const int8 d0 = ZIGZAG2[uint8(src[srcIdx + 0])];
                const int8 d1 = ZIGZAG2[uint8(src[srcIdx + 1])];
                const int8 d2 = ZIGZAG2[uint8(src[srcIdx + 2])];
                const int8 d3 = ZIGZAG2[uint8(src[srcIdx + 3])];
                const int8 d4 = ZIGZAG2[uint8(src[srcIdx + 4])];
                const int8 d5 = ZIGZAG2[uint8(src[srcIdx + 5])];
                a0 = uint8(a0 + d0); dst[dstIdx + 0] = kanzi::byte(a0);
                a1 = uint8(a1 + d1); dst[dstIdx + 1] = kanzi::byte(a1);
                a2 = uint8(a2 + d2); dst[dstIdx + 2] = kanzi::byte(a2);
                a0 = uint8(a0 + d3); dst[dstIdx + 3] = kanzi::byte(a0);
                a1 = uint8(a1 + d4); dst[dstIdx + 4] = kanzi::byte(a1);
                a2 = uint8(a2 + d5); dst[dstIdx + 5] = kanzi::byte(a2);
                srcIdx += 6;
                dstIdx += 6;
            }
        }
        else if (dist == 1) {
            uint8 acc = uint8(dst[0]);

            while (srcIdx + 4 <= srcEnd) {
                const int8 d0 = ZIGZAG2[uint8(src[srcIdx + 0])];
                const int8 d1 = ZIGZAG2[uint8(src[srcIdx + 1])];
                const int8 d2 = ZIGZAG2[uint8(src[srcIdx + 2])];
                const int8 d3 = ZIGZAG2[uint8(src[srcIdx + 3])];
                acc = uint8(acc + d0); dst[dstIdx + 0] = kanzi::byte(acc);
                acc = uint8(acc + d1); dst[dstIdx + 1] = kanzi::byte(acc);
                acc = uint8(acc + d2); dst[dstIdx + 2] = kanzi::byte(acc);
                acc = uint8(acc + d3); dst[dstIdx + 3] = kanzi::byte(acc);
                srcIdx += 4;
                dstIdx += 4;
            }
        }

        while (srcIdx < srcEnd) {
            dst[dstIdx] = kanzi::byte(int(dst[dstIdx - dist]) + int(ZIGZAG2[uint8(src[srcIdx++])]));
            dstIdx++;
        }
    }
    else if (coding == XOR_CODING) {
        if (dist == 16) {
            while ((srcIdx + 16 <= srcEnd) && (dstIdx + 16 <= dstEnd)) {
                KANZI_MEM_XOR16(&dst[dstIdx], &src[srcIdx], &dst[dstIdx - 16]);
                srcIdx += 16;
                dstIdx += 16;
            }
        }
        else if (dist == 8) {
            while ((srcIdx + 8 <= srcEnd) && (dstIdx + 8 <= dstEnd)) {
                KANZI_MEM_XOR8(&dst[dstIdx], &src[srcIdx], &dst[dstIdx - 8]);
                srcIdx += 8;
                dstIdx += 8;
            }
        }

        while ((srcIdx < srcEnd) && (dstIdx < dstEnd)) {
            dst[dstIdx] = src[srcIdx] ^ dst[dstIdx - dist];
            srcIdx++;
            dstIdx++;
        }
    }
    else {
        // Invalid mode
        return false;
    }

    if (srcIdx != srcEnd)
        return false;

    input._index += srcIdx;
    output._index += dstIdx;
    return true;
}
