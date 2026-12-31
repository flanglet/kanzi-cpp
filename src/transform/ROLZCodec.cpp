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

#include <fstream>
#include <iostream>
#include <sstream>
#include <streambuf>
#include "ROLZCodec.hpp"
#if defined(USE_INTRINSICS) && (defined(__ARM_NEON) || defined(__aarch64__))
    #include <arm_neon.h>
#endif
#include "../Global.hpp"
#include "../Memory.hpp"
#include "../bitstream/DefaultInputBitStream.hpp"
#include "../bitstream/DefaultOutputBitStream.hpp"
#include "../entropy/ANSRangeDecoder.hpp"
#include "../entropy/ANSRangeEncoder.hpp"
#include "../util/fixedbuf.hpp"

using namespace kanzi;
using namespace std;

const int ROLZCodec::HASH_SIZE = 65536;
const int ROLZCodec::CHUNK_SIZE = 16 * 1024 * 1024;
const int32 ROLZCodec::HASH = 200002979;
const int32 ROLZCodec::HASH_MASK = ~(ROLZCodec::CHUNK_SIZE - 1);
const int ROLZCodec::MAX_BLOCK_SIZE = 1024 * 1024 * 1024;
const int ROLZCodec::MIN_BLOCK_SIZE = 64;


// Pick the ANS order for literals from estimated costs (entropy + frequency tables).
// Order 1 wins on most data but loses when contexts carry little information, because
// it pays for up to 256 frequency tables.
static int selectLiteralOrder(const kanzi::byte block[], int length)
{
    // Too few literals: order 1 tables would cost more than they save
    if (length < (1 << 17))
        return 0;

    // Sample every other chunk, sparser beyond 4 MiB of literals (~2 MiB sampled
    // per estimate), so the cost per block is bounded.
    const int stride = max(2, (length >> 21) + 1);
    // Approximate cost of one non-zero frequency in encoded ANS tables (bits),
    // calibrated against ANSRangeEncoder output.
    const uint64 TABLE_ENTRY_BITS0 = 7;
    const uint64 TABLE_ENTRY_BITS1 = 10;
    // Order 0 uses 16 KiB ANS chunks: estimate per chunk to capture local adaptivity.
    const int CHUNK0 = 1 << 14;
    uint64 bits0 = 0;
    uint64 sampled = 0;

    for (int i = 0; i < length; i += stride * CHUNK0) {
        const int len = min(CHUNK0, length - i);
        uint histo0[256] = { 0 };
        Global::computeHistogram(&block[i], len, histo0, true);
        uint64 nz = 0;

        for (int j = 0; j < 256; j++)
            nz += (histo0[j] != 0) ? 1 : 0;

        // computeOrderXEntropy1024 returns 1/128 bit units per byte
        bits0 += (uint64(Global::computeOrder0Entropy1024(len, histo0)) * uint64(len) >> 7) + nz * TABLE_ENTRY_BITS0;
        sampled += uint64(len);
    }

    bits0 = bits0 * uint64(length) / sampled;

    // Order 1 uses (16 KiB << 8) ANS chunks. Undersampling lowers the order 1 estimate
    // (fewer contexts seen), which only biases the choice towards order 1, the
    // historical default.
    const int SEG1 = 1 << 16;
    const uint64 chunks1 = uint64(length + (1 << 22) - 1) >> 22;
    uint* histo1 = new uint[65536];
    memset(histo1, 0, sizeof(uint) * 65536);
    int sampled1 = 0;

    for (int i = 0; i < length; i += stride * SEG1) {
        const int len = min(SEG1, length - i);
        Global::computeHistogram(&block[i], len, histo1, false);
        sampled1 += len;
    }

    uint64 nz1 = 0;

    for (int i = 0; i < 65536; i++)
        nz1 += (histo1[i] != 0) ? 1 : 0;

    const uint64 bits1 = (uint64(Global::computeOrder1Entropy1024(sampled1, histo1)) * uint64(length) >> 7) +
                         chunks1 * nz1 * TABLE_ENTRY_BITS1;
    delete[] histo1;

    // The static estimates are only accurate to a couple of percent: keep order 1
    // (the historical default) unless order 0 is clearly cheaper.
    return (bits0 * 40 < bits1 * 39) ? 0 : 1;
}


ROLZCodec::ROLZCodec(uint logPosChecks)
{
    _delegate = new ROLZCodec1(logPosChecks);
}

ROLZCodec::ROLZCodec(Context& ctx)
{
    string transform = ctx.getString("transform", "NONE");
    _delegate = (transform.find("ROLZX") != string::npos) ? static_cast<Transform<kanzi::byte>*>(new ROLZCodec2(ctx)) :
       static_cast<Transform<kanzi::byte>*>(new ROLZCodec1(ctx));
}

bool ROLZCodec::forward(SliceArray<kanzi::byte>& input, SliceArray<kanzi::byte>& output, int count)
{
    if (count == 0)
        return true;

    if (count < MIN_BLOCK_SIZE)
        return false;

    if (!SliceArray<kanzi::byte>::isValid(input))
        throw invalid_argument("ROLZ codec: Invalid input block");

    if (!SliceArray<kanzi::byte>::isValid(output))
        throw invalid_argument("ROLZ codec: Invalid output block");

    if (input._array == output._array)
        return false;

    if ((count > input._length - input._index) || (count > MAX_BLOCK_SIZE))
        return false;

    return _delegate->forward(input, output, count);
}

bool ROLZCodec::inverse(SliceArray<kanzi::byte>& input, SliceArray<kanzi::byte>& output, int count)
{
    if (count == 0)
        return true;

    if (!SliceArray<kanzi::byte>::isValid(input))
        throw invalid_argument("ROLZ codec: Invalid input block");

    if (!SliceArray<kanzi::byte>::isValid(output))
        throw invalid_argument("ROLZ codec: Invalid output block");

    if (input._array == output._array)
        return false;

    if ((count < 5) || (count > input._length - input._index))
        return false;

    if (count > MAX_BLOCK_SIZE)
        return false;

    return _delegate->inverse(input, output, count);
}


const int ROLZCodec1::MIN_MATCH3 = 3;
const int ROLZCodec1::MIN_MATCH4 = 4;
const int ROLZCodec1::MIN_MATCH7 = 7;
const int ROLZCodec1::MAX_MATCH = MIN_MATCH3 + 65535;
const int ROLZCodec1::LOG_POS_CHECKS = 5;


ROLZCodec1::ROLZCodec1(uint logPosChecks) :
    _logPosChecks(logPosChecks)
{
    if ((logPosChecks < 2) || (logPosChecks > 8)) {
        stringstream ss;
        ss << "ROLZ codec: Invalid logPosChecks parameter: " << logPosChecks << " (must be in [2..8])";
        throw invalid_argument(ss.str());
    }

    _pCtx = nullptr;
    _posChecks = 1 << _logPosChecks;
    _maskChecks = uint8(_posChecks - 1);
    _minMatch = MIN_MATCH3;
    _mSize = 0;
    _matches = nullptr;
    memset(&_counters[0], 0, sizeof(_counters));
}

ROLZCodec1::ROLZCodec1(Context& ctx) :
    _pCtx(&ctx)
{
    _logPosChecks = LOG_POS_CHECKS;
    _posChecks = 1 << _logPosChecks;
    _maskChecks = uint8(_posChecks - 1);
    _minMatch = MIN_MATCH3;
    _mSize = 0;
    _matches = nullptr;
    memset(&_counters[0], 0, sizeof(_counters));
}


#if defined(USE_INTRINSICS) && defined(__AVX2__)

static KANZI_ALWAYS_INLINE uint32 matchTagMask16(const uint32* matches, uint32 hashMask, uint32 hash32)
{
    const __m256i mask = _mm256_set1_epi32(int(hashMask));
    const __m256i target = _mm256_set1_epi32(int(hash32));
    const __m256i v0 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(matches));
    const __m256i v1 = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(matches + 8));
    const __m256i c0 = _mm256_cmpeq_epi32(_mm256_and_si256(v0, mask), target);
    const __m256i c1 = _mm256_cmpeq_epi32(_mm256_and_si256(v1, mask), target);
    return uint32(_mm256_movemask_ps(_mm256_castsi256_ps(c0)))
         | (uint32(_mm256_movemask_ps(_mm256_castsi256_ps(c1))) << 8);
}

#elif defined(USE_INTRINSICS) && defined(__aarch64__)

static KANZI_ALWAYS_INLINE uint32 matchTagMask16(const uint32* matches, uint32 hashMask, uint32 hash32)
{
    static const uint8 kBits[16] = { 1, 2, 4, 8, 16, 32, 64, 128, 1, 2, 4, 8, 16, 32, 64, 128 };
    const uint32x4_t vMask = vdupq_n_u32(hashMask);
    const uint32x4_t vTarget = vdupq_n_u32(hash32);
    const uint32x4_t eq0 = vceqq_u32(vandq_u32(vld1q_u32(matches),      vMask), vTarget);
    const uint32x4_t eq1 = vceqq_u32(vandq_u32(vld1q_u32(matches + 4),  vMask), vTarget);
    const uint32x4_t eq2 = vceqq_u32(vandq_u32(vld1q_u32(matches + 8),  vMask), vTarget);
    const uint32x4_t eq3 = vceqq_u32(vandq_u32(vld1q_u32(matches + 12), vMask), vTarget);
    const uint8x16_t hits = vuzp1q_u8(
        vreinterpretq_u8_u16(vuzp1q_u16(vreinterpretq_u16_u32(eq0), vreinterpretq_u16_u32(eq1))),
        vreinterpretq_u8_u16(vuzp1q_u16(vreinterpretq_u16_u32(eq2), vreinterpretq_u16_u32(eq3))));
    uint8x16_t sum = vandq_u8(hits, vld1q_u8(kBits));
    sum = vpaddq_u8(sum, sum);
    sum = vpaddq_u8(sum, sum);
    sum = vpaddq_u8(sum, sum);
    return uint32(vgetq_lane_u16(vreinterpretq_u16_u8(sum), 0));
}

#elif defined(USE_INTRINSICS) && defined(__ARM_NEON)

static KANZI_ALWAYS_INLINE uint32 matchTagMask16(const uint32* matches, uint32 hashMask, uint32 hash32)
{
    static const uint8 kBits[8] = { 1, 2, 4, 8, 16, 32, 64, 128 };
    const uint32x4_t vMask = vdupq_n_u32(hashMask);
    const uint32x4_t vTarget = vdupq_n_u32(hash32);
    const uint32x4_t eq0 = vceqq_u32(vandq_u32(vld1q_u32(matches),      vMask), vTarget);
    const uint32x4_t eq1 = vceqq_u32(vandq_u32(vld1q_u32(matches + 4),  vMask), vTarget);
    const uint32x4_t eq2 = vceqq_u32(vandq_u32(vld1q_u32(matches + 8),  vMask), vTarget);
    const uint32x4_t eq3 = vceqq_u32(vandq_u32(vld1q_u32(matches + 12), vMask), vTarget);
    const uint8x16_t hits = vcombine_u8(
        vmovn_u16(vcombine_u16(vmovn_u32(eq0), vmovn_u32(eq1))),
        vmovn_u16(vcombine_u16(vmovn_u32(eq2), vmovn_u32(eq3))));
    const uint8x8_t bitMask = vld1_u8(kBits);
    uint8x8_t sum = vpadd_u8(vand_u8(vget_low_u8(hits), bitMask),
                             vand_u8(vget_high_u8(hits), bitMask));
    sum = vpadd_u8(sum, sum);
    sum = vpadd_u8(sum, sum);
    return uint32(vget_lane_u16(vreinterpret_u16_u8(sum), 0));
}

#else

static KANZI_ALWAYS_INLINE uint32 matchTagMask16(const uint32* matches, uint32 hashMask, uint32 hash32)
{
    uint32 m = 0;

    for (int i = 0; i < 16; i++)
        m |= uint32((matches[i] & hashMask) == hash32) << i;

    return m;
}

#endif

static KANZI_ALWAYS_INLINE uint32 matchTagMask32(const uint32* matches, uint32 hashMask, uint32 hash32)
{
    return matchTagMask16(matches, hashMask, hash32)
         | (matchTagMask16(matches + 16, hashMask, hash32) << 16);
}

// return position index (_logPosChecks bits) + length (16 bits) or -1
inline int ROLZCodec1::findMatch(const kanzi::byte buf[], int pos, int end, uint32 hash32, const uint32* matches, const uint8* counter, uint32 hashMask) const
{
    const int latestSlot = int(*counter);
    const kanzi::byte* curBuf = &buf[pos];
    int bestLen = _minMatch - 1;
    const int maxMatch = min(ROLZCodec1::MAX_MATCH, end - pos) - 8;

    if (KANZI_UNLIKELY(maxMatch <= 0))
        return -1;

    if (KANZI_LIKELY((_posChecks == 32) || (_posChecks == 16))) {
        uint32 rotatedHits;

        if (KANZI_LIKELY(_posChecks == 32)) {
            const uint32 hitMask = matchTagMask32(matches, hashMask, hash32);

            if (hitMask == 0)
                return -1;

            // Rotate the 32-bit hitMask right by r = (latestSlot + 1) & 31 so latestSlot (newest, d = 0)
            // lands at bit 31 and oldest at bit 0; MSB-first scan visits hits newest-to-oldest (d = 31 ^ b).
            const uint32 r = uint32(latestSlot + 1) & 31;
            rotatedHits = (hitMask >> r) | (hitMask << ((32 - r) & 31));
        }
        else {
            const uint32 hitMask = matchTagMask16(matches, hashMask, hash32);

            if (hitMask == 0)
                return -1;

            // Rotate the 16-bit hitMask right by r = (latestSlot + 1) & 15 and place it in the upper 16 bits.
            // latestSlot (newest, distance d = 0) lands at bit 31, latestSlot - 1 (d = 1) at bit 30, ..., and the oldest
            // slot at bit 16, so scanning MSB-first via Global::_log2(rotatedHits) visits hits newest-to-oldest (d = 31 ^ b).
            const uint32 r = uint32(latestSlot + 1) & 15;
            rotatedHits = (((hitMask >> r) | (hitMask << (16 - r))) & 0xFFFFu) << 16;
        }

        int bestD = -1;

        while (rotatedHits != 0) {
            // Pop the highest set bit b (newest remaining hit): convert to age d = 31 - b,
            // clear it from rotatedHits, and load the candidate position (stripping the hash tag).
            const int b = Global::_log2(rotatedHits);
            const int d = 31 ^ b;
            rotatedHits ^= (1u << b);
            const uint32 ref = matches[(latestSlot - d) & _maskChecks] & ~hashMask;

            if (buf[ref + bestLen] != curBuf[bestLen])
                continue;

            int n = 0;

            while (n < maxMatch) {
                const int64 diff = LittleEndian::readLong64(&buf[ref + n]) ^ LittleEndian::readLong64(&curBuf[n]);

                if (diff != 0) {
                    n += (Global::trailingZeros(uint64(diff)) >> 3);
                    break;
                }

                n += 8;
            }

            if (n > bestLen) {
                bestD = d;
                bestLen = n;
            }
        }

        return (bestD < 0) ? -1 : (bestD << 16) | (bestLen - _minMatch);
    }

    const int e = latestSlot - _posChecks;
    int bestIdx = -1;

    // Check all recorded positions
    for (int i = latestSlot; i > e; i--) {
        uint32 ref = matches[i & _maskChecks];

        // Hash check may save a memory access ...
        if ((ref & hashMask) != hash32)
            continue;

        ref &= ~hashMask;

        if (buf[ref + bestLen] != curBuf[bestLen])
            continue;

        int n = 0;

        while (n < maxMatch) {
            const int64 diff = LittleEndian::readLong64(&buf[ref + n]) ^ LittleEndian::readLong64(&curBuf[n]);

            if (diff != 0) {
                n += (Global::trailingZeros(uint64(diff)) >> 3);
                break;
            }

            n += 8;
        }

        if (n > bestLen) {
            bestIdx = i;
            bestLen = n;
        }
    }

    return (bestLen < _minMatch) ? -1 : ((latestSlot - bestIdx) << 16) | (bestLen - _minMatch);
}

bool ROLZCodec1::forward(SliceArray<kanzi::byte>& input, SliceArray<kanzi::byte>& output, int count)
{
    const int outputIndex = output._index;
    const int outputCapacity = output._length - outputIndex;

    if (outputCapacity < getMaxEncodedLength(count))
        return false;

    const int srcEnd = count - 4;
    const kanzi::byte* src = &input._array[input._index];
    kanzi::byte* dst = &output._array[outputIndex];
    BigEndian::writeInt32(&dst[0], count);
    int dstIdx = 5;
    int sizeChunk = min(count, ROLZCodec::CHUNK_SIZE);
    int startChunk = 0;
    const int litBufSize = getMaxEncodedLength(sizeChunk);
    const int lenBufSize = sizeChunk / 5;
    // With _minMatch >= 3, a chunk can hold up to sizeChunk/3 matches plus 1 trailing token.
    const int mIdxBufSize = sizeChunk / 3;
    const int tkBufSize = sizeChunk / 3 + 1;
    kanzi::byte* arena = new kanzi::byte[size_t(litBufSize) + lenBufSize + mIdxBufSize + tkBufSize];
    SliceArray<kanzi::byte> litBuf(&arena[0], litBufSize);
    SliceArray<kanzi::byte> lenBuf(&arena[litBufSize], lenBufSize);
    SliceArray<kanzi::byte> mIdxBuf(&arena[litBufSize + lenBufSize], mIdxBufSize);
    SliceArray<kanzi::byte> tkBuf(&arena[litBufSize + lenBufSize + mIdxBufSize], tkBufSize);
    memset(&_counters[0], 0, sizeof(_counters));
    bool success = true;
    int litOrder = 0;
    int flags = 0;
    _minMatch = MIN_MATCH3;
    int delta = 2;

    if (_pCtx != nullptr) {
        Global::DataType dt = (Global::DataType) _pCtx->getInt("dataType", Global::UNDEFINED);

        if (dt == Global::UNDEFINED) {
            uint freqs0[256] = { 0 };
            Global::computeHistogram(&src[0], count, freqs0);
            dt = Global::detectSimpleType(count, freqs0);

            if (dt != Global::UNDEFINED)
                _pCtx->putInt("dataType", dt);
        }

        if (dt == Global::EXE) {
            delta = 3;
            flags |= 8;
        } else if ((dt == Global::DNA) || (dt == Global::PLANAR)) {
            delta = 8;
            _minMatch = MIN_MATCH7;
            flags |= 4;
        } else if (dt == Global::MULTIMEDIA) {
            delta = 8;
            _minMatch = MIN_MATCH4;
            flags |= 2;
        }
    }

    if (_mSize == 0) {
       const size_t newSize = size_t(ROLZCodec::HASH_SIZE << _logPosChecks);
       uint32* matches = allocMatches(newSize);
       freeMatches(_matches);
       _matches = matches;
       _mSize = newSize;
    }

    flags |= (_logPosChecks << 4);
    dst[4] = kanzi::byte(flags);
    const bool cond = _minMatch == MIN_MATCH3;
	
    // Main loop
    while (startChunk < srcEnd) {
        litBuf._index = 0;
        lenBuf._index = 0;
        mIdxBuf._index = 0;
        tkBuf._index = 0;
        memset(&_matches[0], 0, sizeof(uint32) * size_t(ROLZCodec::HASH_SIZE << _logPosChecks));
        const int endChunk = min(startChunk + sizeChunk, srcEnd);
        sizeChunk = endChunk - startChunk;
        const uint32 hashMask = (sizeChunk <= (1 << 20)) ? 0xFFF00000u : ((sizeChunk <= (1 << 22)) ? 0xFFC00000u : ((sizeChunk <= (1 << 23)) ? 0xFF800000u : uint32(ROLZCodec::HASH_MASK)));
        const kanzi::byte* buf = &src[startChunk];
        const kanzi::byte* ref = &src[startChunk - delta];
        int srcIdx = 0;
        const int n = min(srcEnd - startChunk, 8);

        for (int j = 0; j < n; j++)
            litBuf._array[litBuf._index++] = buf[srcIdx++];

        int firstLitIdx = srcIdx;
        int srcInc = 0;

        while (srcIdx < sizeChunk) {
            const uint32 key = (cond == true) ? ROLZCodec::getKey1(&ref[srcIdx]): ROLZCodec::getKey2(&ref[srcIdx]);
            uint8* counter = &_counters[key];
            uint32* matches = &_matches[key << _logPosChecks];
            uint32 hash32 = ROLZCodec::hash(&buf[srcIdx], hashMask);
            int match = findMatch(buf, srcIdx, sizeChunk, hash32, matches, counter, hashMask);

            // Register current position
            *counter = (*counter + 1) & _maskChecks;
            matches[*counter] = hash32 | int32(srcIdx);

            if (match < 0) {
                srcIdx++;
                srcIdx += (srcInc >> 6);
                srcInc++;
                continue;
            }

            // Check if better match at next position
            const int srcIdx1 = srcIdx + 1;
            const uint32 key2 = (cond == true) ? ROLZCodec::getKey1(&ref[srcIdx1]) : ROLZCodec::getKey2(&ref[srcIdx1]);
            counter = &_counters[key2];
            matches = &_matches[key2 << _logPosChecks];
            hash32 = ROLZCodec::hash(&buf[srcIdx1], hashMask);
            const int match2 = findMatch(buf, srcIdx1, sizeChunk, hash32, matches, counter, hashMask);

            if ((match2 >= 0) && ((match2 & 0xFFFF) > (match & 0xFFFF))) {
                // New match is better
                match = match2;
                srcIdx = srcIdx1;

                // Register current position
                *counter = (*counter + 1) & _maskChecks;
                matches[*counter] = hash32 | int32(srcIdx);
            }

            // token LLLLLMMM -> L lit length, M match length
            const int litLen = srcIdx - firstLitIdx;
            const int token = (litLen < 31) ? litLen << 3 : 0xF8;
            const int mLen = match & 0xFFFF;

            if (mLen >= 7) {
                tkBuf._array[tkBuf._index++] = kanzi::byte(token | 0x07);
                lenBuf._index += emitLength(&lenBuf._array[lenBuf._index], mLen - 7);
            }
            else {
                tkBuf._array[tkBuf._index++] = kanzi::byte(token | mLen);
            }

            // Emit literals
            if (litLen > 0) {
                lenBuf._index += (litLen >= 31 ? emitLength(&lenBuf._array[lenBuf._index], litLen - 31) : 0);
                memcpy(&litBuf._array[litBuf._index], &buf[firstLitIdx], size_t(litLen));
                litBuf._index += litLen;
            }

            // Emit match index
            mIdxBuf._array[mIdxBuf._index++] = kanzi::byte(match >> 16);
            srcIdx += (mLen + _minMatch);
            firstLitIdx = srcIdx;
            srcInc = 0;
        }

        // Emit last chunk literals
        const int litLen = sizeChunk - firstLitIdx;

        if (tkBuf._index != 0) {
           // At least one match to emit
           const int token = (litLen < 31) ? litLen << 3 : 0xF8;
           tkBuf._array[tkBuf._index++] = kanzi::byte(token);
        }

        lenBuf._index += (litLen >= 31 ? emitLength(&lenBuf._array[lenBuf._index], litLen - 31) : 0);
        memcpy(&litBuf._array[litBuf._index], &buf[firstLitIdx], size_t(litLen));
        litBuf._index += litLen;

        // Choose from the first chunk's literals and keep the header order
        // consistent across all chunks.
        if (startChunk == 0) {
            litOrder = selectLiteralOrder(litBuf._array, litBuf._index);
            dst[4] = kanzi::byte(flags | litOrder);
        }

        try {
            // Encode literal, match length and match index buffers
            const int remaining = outputCapacity - dstIdx;

            if (remaining <= 0) {
                input._index += startChunk;
                success = false;
                goto End;
            }

            ofixedbuf buffer(reinterpret_cast<char*>(&dst[dstIdx]), size_t(remaining));
            ostream os(&buffer);

            try {
                // The bitstream must be scoped so that its destructor flushes
                // the final partial word before buffer.written() is queried.
                DefaultOutputBitStream obs(os, 65536);
                obs.writeBits(litBuf._index, 32);
                obs.writeBits(tkBuf._index, 32);
                obs.writeBits(lenBuf._index, 32);
                obs.writeBits(mIdxBuf._index, 32);
                ANSRangeEncoder litEnc(obs, litOrder);
                litEnc.encode(litBuf._array, 0, litBuf._index);
                litEnc.dispose();
                ANSRangeEncoder mEnc(obs, 0, 32768);
                mEnc.encode(tkBuf._array, 0, tkBuf._index);
                mEnc.encode(lenBuf._array, 0, lenBuf._index);
                mEnc.encode(mIdxBuf._array, 0, mIdxBuf._index);
                mEnc.dispose();
            }
            catch (const BitStreamException&) {
                // A bounded output stream reports a full destination as an
                // I/O failure. Preserve the transform's usual false result
                // for that case, while propagating other bitstream errors.
                if (os.fail() == true) {
                    input._index += startChunk;
                    success = false;
                    goto End;
                }

                throw;
            }

            if (os.fail() == true) {
                input._index += startChunk;
                success = false;
                goto End;
            }

            dstIdx += int(buffer.written());
        }
        catch (...) {
            delete[] arena;
            throw;
        }

        startChunk = endChunk;
    }

End:
    if (success == true) {
        if (dstIdx + 4 > outputCapacity) {
            input._index += srcEnd;
            success = false;
        }
        else {
            // Emit last literals
            memcpy(&dst[dstIdx], &src[srcEnd], 4);
            dstIdx += 4;
            input._index += srcEnd + 4;
        }
    }

    output._index += dstIdx;
    delete[] arena;
    return (success == true) && (dstIdx < count);
}


bool ROLZCodec1::inverse(SliceArray<kanzi::byte>& input, SliceArray<kanzi::byte>& output, int count)
{
    kanzi::byte* src = &input._array[input._index];
    const int end = BigEndian::readInt32(&src[0]);

    const int outputCapacity = output._length - output._index;

    if ((end <= 4) || (end - 4 > outputCapacity))
        return false;

    const int dstEnd = end - 4;
    int srcIdx = 5;
    int sizeChunk = min(dstEnd, ROLZCodec::CHUNK_SIZE);
    int startChunk = 0;
    const int flags = int(src[4]);
    const int litOrder = flags & 1;
    _minMatch = MIN_MATCH3;
    int delta = 2;
	
    switch (flags & 0x0E) {
        case 2: // MULTIMEDIA
           _minMatch = MIN_MATCH4;
           delta = 8;
           break;
        case 4: // DNA
           _minMatch = MIN_MATCH7;
           delta = 8;
           break;
        case 8: // EXE
           delta = 3;
           break;
        default:
           break;
    }

    _logPosChecks = flags >> 4;

    if ((_logPosChecks < 2) || (_logPosChecks > 8))
       return false;

    if (_mSize < size_t(ROLZCodec::HASH_SIZE << _logPosChecks)) {
       const size_t newSize = size_t(ROLZCodec::HASH_SIZE << _logPosChecks);
       uint32* matches = allocMatches(newSize);
       freeMatches(_matches);
       _matches = matches;
       _mSize = newSize;
    }

    _posChecks = 1 << _logPosChecks;
    _maskChecks = uint8(_posChecks - 1);

    const int litBufSize = sizeChunk;
    // With _minMatch >= 3, a chunk can hold up to sizeChunk/3 matches plus 1 trailing token.
    const int mIdxBufSize = sizeChunk / 3;
    const int tkBufSize = sizeChunk / 3 + 1;
    const int lenBufSize = sizeChunk / 5;
    // Pad the length buffer so readLength() can safely read up to 4 bytes
    // after the logical end once the first byte has been validated.
    kanzi::byte* arena = new kanzi::byte[litBufSize + mIdxBufSize + tkBufSize + lenBufSize + 4];
    SliceArray<kanzi::byte> litBuf(&arena[0], litBufSize);
    SliceArray<kanzi::byte> mIdxBuf(&arena[litBufSize], mIdxBufSize);
    SliceArray<kanzi::byte> tkBuf(&arena[litBufSize + mIdxBufSize], tkBufSize);
    SliceArray<kanzi::byte> lenBuf(&arena[litBufSize + mIdxBufSize + tkBufSize], lenBufSize);
    memset(&lenBuf._array[lenBufSize], 0, 4);
    memset(&_counters[0], 0, sizeof(_counters));
    bool success = true;

    // Main loop
    while (startChunk < dstEnd) {
        litBuf._index = 0;
        lenBuf._index = 0;
        mIdxBuf._index = 0;
        tkBuf._index = 0;
        const int endChunk = min(startChunk + sizeChunk, dstEnd);
        sizeChunk = endChunk - startChunk;
        const int firstLitLen = min(sizeChunk, 8);
        bool onlyLiterals = false;
        int litLenDecoded = 0;
        int tkLen = 0;
        int mLenLen = 0;
        int mIdxLen = 0;

        try
        {
            // Decode literal, length and match index buffers
            if (srcIdx >= count) {
                success = false;
                goto End;
            }

            ifixedbuf buffer(reinterpret_cast<char*>(&src[srcIdx]), size_t(count - srcIdx));
            istream is(&buffer);
            DefaultInputBitStream ibs(is, 65536);
            const int litLen = int(ibs.readBits(32));
            tkLen = int(ibs.readBits(32));
            mLenLen = int(ibs.readBits(32));
            mIdxLen = int(ibs.readBits(32));

            if ((litLen < 0) || (tkLen < 0) || (mLenLen < 0) || (mIdxLen < 0)) {
                input._index += srcIdx;
                output._index += startChunk;
                success = false;
                goto End;
            }

            if ((litLen > litBuf._length) || (tkLen > tkBuf._length) || (mLenLen > lenBuf._length) ||
                (mIdxLen > mIdxBuf._length) || (litLen < firstLitLen) || (litLen > sizeChunk) ||
		((tkLen == 0) && (mIdxLen != 0)) || ((tkLen > 0) && (mIdxLen + 1 != tkLen))) {
                input._index += srcIdx;
                output._index += startChunk;
                success = false;
                goto End;
            }

            litLenDecoded = litLen;

            ANSRangeDecoder litDec(ibs, litOrder);
            litDec.decode(litBuf._array, 0, litLen);
            litDec.dispose();
            ANSRangeDecoder mDec(ibs, 0, 32768);
            mDec.decode(tkBuf._array, 0, tkLen);
            mDec.decode(lenBuf._array, 0, mLenLen);
            mDec.decode(mIdxBuf._array, 0, mIdxLen);
            mDec.dispose();

            onlyLiterals = tkLen == 0;
            srcIdx += int((ibs.read() + 7) >> 3);
        }
        catch (...) {
            delete[] arena;
            throw;
        }

        if (onlyLiterals == true) {
            // Shortcut when no match
            if (litLenDecoded != sizeChunk) {
                success = false;
                goto End;
            }

            memcpy(&output._array[output._index], &litBuf._array[0], size_t(sizeChunk));
            startChunk = endChunk;
            output._index += sizeChunk;
            continue;
        }

        memset(&_matches[0], 0, sizeof(uint32) * size_t(ROLZCodec::HASH_SIZE << _logPosChecks));
        const bool cond = _minMatch == MIN_MATCH3;
        const bool fastKey2 = (cond == true) && (delta == 2);
        const int safeCopyEnd = outputCapacity - 7 - startChunk;
        kanzi::byte* buf = &output._array[output._index];
        const kanzi::byte* refBuf = &output._array[output._index - delta];
        int dstIdx = 0;
        for (int j = 0; j < firstLitLen; j++)
            buf[dstIdx++] = litBuf._array[litBuf._index++];

        uint32 nextKey = (dstIdx < sizeChunk)
            ? ((cond == true) ? ROLZCodec::getKey1(&refBuf[dstIdx]) : ROLZCodec::getKey2(&refBuf[dstIdx]))
            : 0;

        // Next chunk
        while (dstIdx < sizeChunk) {
            // token LLLLLMMM -> L lit length, M match length
            const int token = int(tkBuf._array[tkBuf._index++]);
            int mLen = token & 0x07;

            if (mLen == 7) {
                if (KANZI_UNLIKELY(lenBuf._index >= mLenLen)) {
                    success = false;
                    goto End;
                }

                mLen += _minMatch + readLength(lenBuf._array, lenBuf._index);
            }
            else {
                mLen += _minMatch;
            }

            // Emit literals
            int litLen = token >> 3;

            if (token >= 0xF8) {
                if (KANZI_UNLIKELY(lenBuf._index >= mLenLen)) {
                    success = false;
                    goto End;
                }

                litLen = readLength(lenBuf._array, lenBuf._index) + 31;
            }

            if (litLen > 0) {
                if (KANZI_UNLIKELY(litLen > sizeChunk - dstIdx)) {
                    success = false;
                    goto End;
                }

                const kanzi::byte* const litP = &litBuf._array[litBuf._index];

                if (fastKey2 == true) {
                    // Register k == 0 using nextKey and read subsequent keys from litP
                    // to avoid store-to-load forwarding stalls against buf.
                    uint8* counter0 = &_counters[nextKey];
                    uint32* matches0 = &_matches[nextKey << _logPosChecks];
                    *counter0 = (*counter0 + 1) & _maskChecks;
                    matches0[*counter0] = dstIdx;

                    if (litLen == 1) {
                        buf[dstIdx] = litP[0];
                        nextKey = (nextKey >> 8) | (uint32(uint8(litP[0])) << 8);
                    }
                    else {
                        if ((litLen <= 8) && (dstIdx <= safeCopyEnd))
                            KANZI_MEM_CP8(&buf[dstIdx], litP);
                        else
                            memcpy(&buf[dstIdx], litP, size_t(litLen));

                        const uint32 key1 = (nextKey >> 8) | (uint32(uint8(litP[0])) << 8);
                        uint8* counter1 = &_counters[key1];
                        uint32* matches1 = &_matches[key1 << _logPosChecks];
                        *counter1 = (*counter1 + 1) & _maskChecks;
                        matches1[*counter1] = dstIdx + 1;

                        const int limit = min(litLen, 64);

                        for (int k = 2; k < limit; k++) {
                            const uint32 key = ROLZCodec::getKey1(&litP[k - 2]);
                            uint8* counter = &_counters[key];
                            uint32* matches = &_matches[key << _logPosChecks];
                            *counter = (*counter + 1) & _maskChecks;
                            matches[*counter] = dstIdx + k;
                        }

                        for (int k = 64, srcInc = 64; k < litLen; k++) {
                            const uint32 key = ROLZCodec::getKey1(&litP[k - 2]);
                            uint8* counter = &_counters[key];
                            uint32* matches = &_matches[key << _logPosChecks];
                            *counter = (*counter + 1) & _maskChecks;
                            matches[*counter] = dstIdx + k;
                            k += (srcInc >> 6);
                            srcInc++;
                        }

                        nextKey = ROLZCodec::getKey1(&litP[litLen - 2]);
                    }
                }
                else {
                    memcpy(&buf[dstIdx], litP, size_t(litLen));
                    int srcInc = 0;

                    if (cond == true) {
                        for (int k = 0; k < litLen; k++) {
                            const uint32 key = ROLZCodec::getKey1(&refBuf[dstIdx + k]);
                            uint8* counter = &_counters[key];
                            uint32* matches = &_matches[key << _logPosChecks];
                            *counter = (*counter + 1) & _maskChecks;
                            matches[*counter] = dstIdx + k;
                            k += (srcInc >> 6);
                            srcInc++;
                        }
                    } else {
                        for (int k = 0; k < litLen; k++) {
                            const uint32 key = ROLZCodec::getKey2(&refBuf[dstIdx + k]);
                            uint8* counter = &_counters[key];
                            uint32* matches = &_matches[key << _logPosChecks];
                            *counter = (*counter + 1) & _maskChecks;
                            matches[*counter] = dstIdx + k;
                            k += (srcInc >> 6);
                            srcInc++;
                        }
                    }
                }

                litBuf._index += litLen;
                dstIdx += litLen;

                if (KANZI_UNLIKELY(dstIdx >= sizeChunk)) {
                    // Last chunk literals not followed by match
                    if (dstIdx == sizeChunk)
                        break;

                    output._index += dstIdx;
                    success = false;
                    goto End;
                }

                if (fastKey2 == false)
                    nextKey = (cond == true) ? ROLZCodec::getKey1(&refBuf[dstIdx]) : ROLZCodec::getKey2(&refBuf[dstIdx]);
            }

            // Sanity check
            if (KANZI_UNLIKELY(mLen > sizeChunk - dstIdx)) {
                success = false;
                goto End;
            }

            const uint8 mIdx = uint8(mIdxBuf._array[mIdxBuf._index++]);
            const uint32 key = nextKey;
            uint32* matches = &_matches[key << _logPosChecks];
            const int32 ref = matches[(_counters[key] - mIdx) & _maskChecks];
            _counters[key] = (_counters[key] + 1) & _maskChecks;
            matches[_counters[key]] = dstIdx;

            // Compute nextKey before emitCopy to avoid STLF stalls and overlap
            // _counters/_matches prefetch with the match copy.
            const int dist = dstIdx - ref;

            if (KANZI_LIKELY((dist >= mLen) && (mLen >= delta))) {
                nextKey = (cond == true) ? ROLZCodec::getKey1(&buf[ref + mLen - delta]) : ROLZCodec::getKey2(&buf[ref + mLen - delta]);
            }
            else if ((fastKey2 == true) && (dist == 1)) {
                const uint32 b = uint32(uint8(buf[ref]));
                nextKey = b | (b << 8);
            }
            else {
                nextKey = 0xFFFFFFFFu;
            }

            if (KANZI_LIKELY(nextKey != 0xFFFFFFFFu)) {
                prefetchRead(&_counters[nextKey]);
                prefetchRead(&_matches[nextKey << _logPosChecks]);
            }

            if (KANZI_LIKELY(dstIdx + mLen <= safeCopyEnd)) {
                dstIdx = ROLZCodec::emitCopy(buf, dstIdx, ref, mLen);
            }
            else {
                for (int i = 0; i < mLen; i++)
                    buf[dstIdx + i] = buf[ref + i];

                dstIdx += mLen;
            }

            if (KANZI_UNLIKELY((nextKey == 0xFFFFFFFFu) && (dstIdx < sizeChunk)))
                nextKey = (cond == true) ? ROLZCodec::getKey1(&refBuf[dstIdx]) : ROLZCodec::getKey2(&refBuf[dstIdx]);
        }

        // Extra validation that all buffer elements have been consumsed
        if ((tkBuf._index != tkLen) || (mIdxBuf._index != mIdxLen) ||
            (litBuf._index != litLenDecoded) || (lenBuf._index != mLenLen)) {
            success = false;
            goto End;
        }

        startChunk = endChunk;
        output._index += dstIdx;
    }

End:
    if (success == true) {
        // A valid ROLZ block must leave exactly 4 raw tail bytes.
        if ((output._length - output._index < 4) || (count - srcIdx != 4)) {
           success = false;
        }
        else {
           memcpy(&output._array[output._index], &src[srcIdx], 4);
           output._index += 4;
           srcIdx += 4;
        }
    }

    input._index += srcIdx;
    delete[] arena;
    return (success == true) && (srcIdx == count);
}


const uint64 ROLZEncoder::TOP = 0x00FFFFFFFFFFFFFF;
const uint64 ROLZEncoder::MASK_0_32 = 0x00000000FFFFFFFF;
const int ROLZEncoder::MATCH_FLAG = 0;
const int ROLZEncoder::LITERAL_FLAG = 1;
const int ROLZEncoder::PSCALE = 0xFFFF;


ROLZEncoder::ROLZEncoder(uint litLogSize, uint mLogSize, kanzi::byte buf[], int& idx)
    : _idx(idx)
    , _low(0)
    , _high(TOP)
    , _c1(1)
    , _ctx(0)
    , _pIdx(LITERAL_FLAG)
{
    _buf = buf;
    _logSizes[MATCH_FLAG] = mLogSize;
    _logSizes[LITERAL_FLAG] = litLogSize;
    _probs[MATCH_FLAG] = new uint16[256 << mLogSize];
    _probs[LITERAL_FLAG] = new uint16[256 << litLogSize];
    reset();
}

void ROLZEncoder::reset()
{
    const int mLogSize = _logSizes[MATCH_FLAG];

    for (int i = 0; i < (256 << mLogSize); i++)
        _probs[MATCH_FLAG][i] = PSCALE >> 1;

    const int litLogSize = _logSizes[LITERAL_FLAG];

    for (int i = 0; i < (256 << litLogSize); i++)
        _probs[LITERAL_FLAG][i] = PSCALE >> 1;
}

void ROLZEncoder::encodeBits(int val, int n)
{
    _c1 = 1;

    do {
        n--;
        encodeBit(val & (1 << n));
    } while (n != 0);
}

void ROLZEncoder::encode9Bits(int val)
{
    _c1 = 1;
    encodeBit(val & 0x100);
    encodeBit(val & 0x80);
    encodeBit(val & 0x40);
    encodeBit(val & 0x20);
    encodeBit(val & 0x10);
    encodeBit(val & 0x08);
    encodeBit(val & 0x04);
    encodeBit(val & 0x02);
    encodeBit(val & 0x01);
}

void ROLZEncoder::dispose()
{
    for (int i = 0; i < 8; i++) {
        _buf[_idx + i] = kanzi::byte(_low >> 56);
        _low <<= 8;
    }

    _idx += 8;
}


const uint64 ROLZDecoder::TOP = 0x00FFFFFFFFFFFFFF;
const uint64 ROLZDecoder::MASK_0_56 = 0x00FFFFFFFFFFFFFF;
const uint64 ROLZDecoder::MASK_0_32 = 0x00000000FFFFFFFF;
const int ROLZDecoder::MATCH_FLAG = 0;
const int ROLZDecoder::LITERAL_FLAG = 1;
const int ROLZDecoder::PSCALE = 0xFFFF;


ROLZDecoder::ROLZDecoder(uint litLogSize, uint mLogSize, kanzi::byte buf[], int& idx, int end)
    : _idx(idx)
    , _low(0)
    , _high(TOP)
    , _current(0)
    , _buf(buf)
    , _end(end)
    , _error(false)
    , _c1(1)
    , _ctx(0)
    , _pIdx(LITERAL_FLAG)
{
    if ((_idx < 0) || (_idx > _end) || (_end - _idx < 8)) {
        _error = true;
    }
    else {
        for (int i = 0; i < 8; i++)
            _current = (_current << 8) | (uint64(_buf[_idx + i]) & 0xFF);

        _idx += 8;
    }
    _logSizes[MATCH_FLAG] = mLogSize;
    _logSizes[LITERAL_FLAG] = litLogSize;
    _probs[MATCH_FLAG] = new uint16[256 << mLogSize];
    _probs[LITERAL_FLAG] = new uint16[256 << litLogSize];
    reset();
}

void ROLZDecoder::reset()
{
    const int mLogSize = _logSizes[MATCH_FLAG];

    for (int i = 0; i < (256 << mLogSize); i++)
        _probs[MATCH_FLAG][i] = PSCALE >> 1;

    const int litLogSize = _logSizes[LITERAL_FLAG];

    for (int i = 0; i < (256 << litLogSize); i++)
        _probs[LITERAL_FLAG][i] = PSCALE >> 1;
}

int ROLZDecoder::decodeBits(int n)
{
    _c1 = 1;
    const int mask = (1 << n) - 1;

    do {
        decodeBit();
        n--;
    } while (n != 0);

    return _c1 & mask;
}

int ROLZDecoder::decode9Bits()
{
    _c1 = 1;
    decodeBit();
    decodeBit();
    decodeBit();
    decodeBit();
    decodeBit();
    decodeBit();
    decodeBit();
    decodeBit();
    decodeBit();
    return _c1 & 0x1FF;
}


const int ROLZCodec2::MATCH_FLAG = 0;
const int ROLZCodec2::LITERAL_FLAG = 1;
const int ROLZCodec2::MATCH_CTX = 0;
const int ROLZCodec2::LITERAL_CTX = 1;
const int ROLZCodec2::MIN_MATCH3 = 3;
const int ROLZCodec2::MIN_MATCH7 = 7;
const int ROLZCodec2::MAX_MATCH = MIN_MATCH3 + 255;
const int ROLZCodec2::LOG_POS_CHECKS = 5;


ROLZCodec2::ROLZCodec2(uint logPosChecks) :
    _logPosChecks(logPosChecks)
{
    if ((logPosChecks < 2) || (logPosChecks > 8)) {
        stringstream ss;
        ss << "ROLZX codec: Invalid logPosChecks parameter: " << logPosChecks << " (must be in [2..8])";
        throw invalid_argument(ss.str());
    }

    _pCtx = nullptr;
    _posChecks = 1 << _logPosChecks;
    _maskChecks = uint8(_posChecks - 1);
    _minMatch = MIN_MATCH3;
    _matches = new uint32[ROLZCodec::HASH_SIZE << _logPosChecks];
    memset(&_counters[0], 0, sizeof(_counters));
}

ROLZCodec2::ROLZCodec2(Context& ctx) :
    _pCtx(&ctx)
{
    _logPosChecks = LOG_POS_CHECKS;
    _posChecks = 1 << _logPosChecks;
    _maskChecks = uint8(_posChecks - 1);
    _minMatch = MIN_MATCH3;
    _matches = new uint32[ROLZCodec::HASH_SIZE << _logPosChecks];
    memset(&_counters[0], 0, sizeof(_counters));
}

// return position index (_logPosChecks bits) + length (16 bits) or -1
int ROLZCodec2::findMatch(const kanzi::byte buf[], int pos, int end, uint32 key)
{
    const int counter = _counters[key];
    uint32* matches = &_matches[key << _logPosChecks];
    prefetchRead(matches);
    const kanzi::byte* curBuf = &buf[pos];
    const uint32 hash32 = ROLZCodec::hash(curBuf);
    int bestLen = 0;
    int bestIdx = -1;
    const int maxMatch = min(ROLZCodec2::MAX_MATCH, end - pos) - 8;

    // Check all recorded positions
    for (int i = counter; i > counter - _posChecks; i--) {
        uint32 ref = matches[i & _maskChecks];

        // Hash check may save a memory access ...
        if ((ref & ROLZCodec::HASH_MASK) != hash32)
            continue;

        ref &= ~ROLZCodec::HASH_MASK;

        if (buf[ref + bestLen] != curBuf[bestLen])
            continue;

        int n = 0;

        while (n < maxMatch) {
            const int64 diff = LittleEndian::readLong64(&buf[ref + n]) ^ LittleEndian::readLong64(&curBuf[n]);

            if (diff != 0) {
                n += (Global::trailingZeros(uint64(diff)) >> 3);
                break;
            }

            n += 8;
        }

        if (n > bestLen) {
            bestIdx = counter - i;
            bestLen = n;

            if (bestLen == maxMatch)
                break;
        }
    }

    // Register current position
    _counters[key] = (_counters[key] + 1) & _maskChecks;
    matches[_counters[key]] = hash32 | int32(pos);
    return (bestLen < _minMatch) ? -1 : (bestIdx << 16) | (bestLen - _minMatch);
}

bool ROLZCodec2::forward(SliceArray<kanzi::byte>& input, SliceArray<kanzi::byte>& output, int count)
{
    const int outputIndex = output._index;
    const int outputCapacity = output._length - outputIndex;

    if (outputCapacity < getMaxEncodedLength(count))
        return false;

    const int srcEnd = count - 4;
    const kanzi::byte* src = &input._array[input._index];
    kanzi::byte* dst = &output._array[outputIndex];
    BigEndian::writeInt32(&dst[0], count);
    _minMatch = MIN_MATCH3;
    int flags = 0;
    int delta = 2;

    if (_pCtx != nullptr) {
        Global::DataType dt = (Global::DataType) _pCtx->getInt("dataType", Global::UNDEFINED);

        if (dt == Global::UNDEFINED) {
            uint freqs0[256] = { 0 };
            Global::computeHistogram(&src[0], count, freqs0);
            dt = Global::detectSimpleType(count, freqs0);

            if (dt != Global::UNDEFINED)
                _pCtx->putInt("dataType", dt);
        }

        if (dt == Global::EXE) {
            delta = 3;
            flags |= 8;
        } else if ((dt == Global::DNA) || (dt == Global::PLANAR)) {
            delta = 8;
            _minMatch = MIN_MATCH7;
            flags |= 4;
        }
    }
	
    const int dt = delta;
    const bool cond = _minMatch == MIN_MATCH3;
    dst[4] = kanzi::byte(flags);
    int srcIdx = 0;
    int dstIdx = 5;
    int sizeChunk = min(count, ROLZCodec::CHUNK_SIZE);
    int startChunk = 0;
    ROLZEncoder re(9, _logPosChecks, &dst[0], dstIdx);
    memset(&_counters[0], 0, sizeof(_counters));

    while (startChunk < srcEnd) {
        memset(&_matches[0], 0, sizeof(uint32) * size_t(ROLZCodec::HASH_SIZE << _logPosChecks));
        const int endChunk = min(startChunk + sizeChunk, srcEnd);
        sizeChunk = endChunk - startChunk;
        re.reset();
        src = &input._array[input._index + startChunk];
        srcIdx = 0;

        // First literals
        const int n = min(srcEnd - startChunk, 8);
        re.setContext(LITERAL_CTX, kanzi::byte(0));

        for (int j = 0; j < n; j++) {
            re.encode9Bits((LITERAL_FLAG << 8) | int(src[srcIdx]));
            srcIdx++;
        }

        while (srcIdx < sizeChunk) {
            re.setContext(LITERAL_CTX, src[srcIdx - 1]);
            uint32 key = (cond == true) ? ROLZCodec::getKey1(&src[srcIdx - dt]) : ROLZCodec::getKey2(&src[srcIdx - dt]);
            const int match = findMatch(src, srcIdx, sizeChunk, key);

            if (match < 0) {
                // Emit one literal
                re.encode9Bits((LITERAL_FLAG << 8) | int(src[srcIdx]));
                srcIdx++;
                continue;
            }

            // Emit one match length and index
            const int matchLen = match & 0xFFFF;
            re.encode9Bits((MATCH_FLAG << 8) | matchLen);
            const int matchIdx = match >> 16;
            re.setContext(MATCH_CTX, src[srcIdx - 1]);
            re.encodeBits(matchIdx, _logPosChecks);
            srcIdx += (matchLen + _minMatch);
        }

        startChunk = endChunk;
    }

    // Emit last literals
    for (int i = 0; i < 4; i++, srcIdx++) {
        re.setContext(LITERAL_CTX, src[srcIdx - 1]);
        re.encode9Bits((LITERAL_FLAG << 8) | int(src[srcIdx]));
    }

    re.dispose();
    const int processed = startChunk - sizeChunk + srcIdx;
    input._index += processed;
    output._index += dstIdx;
    return (processed == count) && (dstIdx < count);
}

bool ROLZCodec2::inverse(SliceArray<kanzi::byte>& input, SliceArray<kanzi::byte>& output, int count)
{
    if (count == 0)
        return true;

    if (input._array == output._array)
        return false;

    if ((count < 5) || (input._index < 0) || (input._length < 0) ||
        (input._index > input._length - count))
        return false;

    kanzi::byte* src = &input._array[input._index];
    const int dstEnd = BigEndian::readInt32(&src[0]);

    const int outputCapacity = output._length - output._index;

    if ((dstEnd <= 0) || (dstEnd > outputCapacity))
        return false;

    int srcIdx = 5;
    int sizeChunk = min(dstEnd, ROLZCodec::CHUNK_SIZE);
    int startChunk = 0;
    _minMatch = MIN_MATCH3;
    const int flags = int(src[4]);
    int delta = 2;

    if ((flags & 0x0E) == 8) {
        delta = 3;
    } else if ((flags & 0x0E) == 4) {
        delta = 8;
        _minMatch = MIN_MATCH7;
    }

    const bool cond = _minMatch == MIN_MATCH3;
    ROLZDecoder rd(9, _logPosChecks, &src[0], srcIdx, count);
    memset(&_counters[0], 0, sizeof(_counters));

    while (startChunk < dstEnd) {
        memset(&_matches[0], 0, sizeof(uint32) * (ROLZCodec::HASH_SIZE << _logPosChecks));
        const int endChunk = min(startChunk + sizeChunk, dstEnd);
        sizeChunk = endChunk - startChunk;
        if (startChunk > 0)
            rd.reset();
        kanzi::byte* dst = &output._array[output._index];
        kanzi::byte* refBuf = &output._array[output._index - delta];
        int dstIdx = 0;

        // First literals
        rd.setContext(LITERAL_CTX, kanzi::byte(0));
        const int n = min(sizeChunk, 8);

        for (int j = 0; j < n; j++) {
            int val = rd.decode9Bits();

            if (rd.isValid() == false) {
                output._index += dstIdx;
                return false;
            }

            // Sanity check
            if ((val >> 8) == MATCH_FLAG) {
                output._index += dstIdx;
                return false;
            }

            dst[dstIdx++] = kanzi::byte(val);
        }

        // Next chunk
        while (dstIdx < sizeChunk) {
            const int savedIdx = dstIdx;
            const uint32 key = (cond == true) ? ROLZCodec::getKey1(&refBuf[dstIdx]) : ROLZCodec::getKey2(&refBuf[dstIdx]);
            uint32* matches = &_matches[key << _logPosChecks];
            rd.setContext(LITERAL_CTX, dst[dstIdx - 1]);
            int val = rd.decode9Bits();

            if (rd.isValid() == false) {
                output._index += dstIdx;
                return false;
            }

            if ((val >> 8) == LITERAL_FLAG) {
                dst[dstIdx++] = kanzi::byte(val);
            }
            else {
                // Read one match length and index
                const int matchLen = val & 0xFF;
                prefetchRead(&_counters[key]);

                const int copyLen = matchLen + _minMatch;

                // Sanity check against the remaining space in the current
                // chunk. The match length is stored without the minimum
                // match size, which is data type dependent.
                if (copyLen > sizeChunk - dstIdx) {
                    output._index += dstIdx;
                    return false;
                }

                rd.setContext(MATCH_CTX, dst[dstIdx - 1]);
                const int32 matchIdx = int32(rd.decodeBits(_logPosChecks));

                if (rd.isValid() == false) {
                    output._index += dstIdx;
                    return false;
                }

                const int32 ref = matches[(_counters[key] - matchIdx) & _maskChecks];

                // emitCopy() uses 8-byte stores when the match distance is
                // large and may write up to seven bytes past the logical end.
                // Check that allowance against the absolute output position;
                // dstIdx alone is relative to the current chunk.
                if ((dstIdx - ref >= 8) &&
                    (startChunk + dstIdx + copyLen > outputCapacity - 7)) {
                    output._index += dstIdx;
                    return false;
                }

                dstIdx = ROLZCodec::emitCopy(dst, dstIdx, ref, copyLen);
            }

            // Update map
            _counters[key]++;
            matches[_counters[key] & _maskChecks] = savedIdx;
        }

        startChunk = endChunk;
        output._index += dstIdx;
    }

    rd.dispose();
    input._index += srcIdx;
    return srcIdx == count;
}
