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
#include "LZCodec.hpp"
#include "../Memory.hpp"
#include "TransformFactory.hpp"

using namespace kanzi;
using namespace std;

LZCodec::LZCodec()
{
    _delegate = new LZXCodec<false>();
}

LZCodec::LZCodec(Context& ctx)
{
    const int lzType = ctx.getInt("lz", TransformFactory<kanzi::byte>::LZ_TYPE);

    if (lzType == TransformFactory<kanzi::byte>::LZF_TYPE) {
        _delegate = new LZFCodec(ctx);
    }
    else if (lzType == TransformFactory<kanzi::byte>::LZPX_TYPE) {
        _delegate = new LZPXCodec(ctx);
    }
    else if (lzType == TransformFactory<kanzi::byte>::LZP_TYPE) {
        _delegate = new LZPCodec(ctx);
    }
    else if (lzType == TransformFactory<kanzi::byte>::LZX_TYPE) {
        _delegate = new LZXCodec<true>(ctx);
    }
    else {
        _delegate = new LZXCodec<false>(ctx);
    }
}

bool LZCodec::forward(SliceArray<kanzi::byte>& input, SliceArray<kanzi::byte>& output, int count)
{
    if (count == 0)
        return true;

    if (input._array == output._array)
        return false;

    return _delegate->forward(input, output, count);
}

bool LZCodec::inverse(SliceArray<kanzi::byte>& input, SliceArray<kanzi::byte>& output, int count)
{
    if (count == 0)
        return true;

    if (input._array == output._array)
        return false;

    return _delegate->inverse(input, output, count);
}


template<>
const uint LZXCodec<false>::HASH_LOG = 16;
template<>
const uint LZXCodec<false>::HASH_RSHIFT = 64 - HASH_LOG;
template<>
const uint LZXCodec<false>::HASH_LSHIFT = 24;
template<>
const int LZXCodec<false>::MAX_DISTANCE1 = (1 << 16) - 2;
template<>
const int LZXCodec<false>::MAX_DISTANCE2 = (1 << 24) - 2;
template<>
const int LZXCodec<false>::MIN_MATCH4 = 4;
template<>
const int LZXCodec<false>::MIN_MATCH6 = 6;
template<>
const int LZXCodec<false>::MIN_MATCH9 = 9;
template<>
const int LZXCodec<false>::MAX_MATCH = 65535 + 254 + MIN_MATCH4;
template<>
const int LZXCodec<false>::MIN_BLOCK_LENGTH = 24;
template<>
const int LZXCodec<false>::READ_LENGTH_GUARD = 4;
template<>
const uint LZXCodec<true>::HASH_LOG = 19;
template<>
const uint LZXCodec<true>::HASH_RSHIFT = 64 - HASH_LOG;
template<>
const uint LZXCodec<true>::HASH_LSHIFT = 24;
template<>
const int LZXCodec<true>::MAX_DISTANCE1 = (1 << 16) - 2;
template<>
const int LZXCodec<true>::MAX_DISTANCE2 = (1 << 24) - 2;
template<>
const int LZXCodec<true>::MIN_MATCH4 = 4;
template<>
const int LZXCodec<true>::MIN_MATCH6 = 6;
template<>
const int LZXCodec<true>::MIN_MATCH9 = 9;
template<>
const int LZXCodec<true>::MAX_MATCH = 65535 + 254 + MIN_MATCH4;
template<>
const int LZXCodec<true>::MIN_BLOCK_LENGTH = 24;
template<>
const int LZXCodec<true>::READ_LENGTH_GUARD = 4;


template <bool T>
bool LZXCodec<T>::forward(SliceArray<kanzi::byte>& input, SliceArray<kanzi::byte>& output, int count)
{
    // Forward LZ processing:
    // 1. Allocate/reset the hash table and staging buffers.
    // 2. Reserve the last 18 input bytes as a safe literal tail.
    // 3. At each position:
    //    - hash the current position;
    //    - test the two repeat distances at srcIdx + 1;
    //    - if no repeat match is found, test the latest hash candidate at srcIdx;
    //    - optionally test matches at srcIdx + 1 and srcIdx + 2;
    //    - extend the selected match backwards to reduce the literal run.
    // 4. Emit the literal length, repeat or explicit distance, match length,
    //    and literals.
    // 5. Insert all positions covered by the match into the hash table.
    // 6. Append the final literals and concatenate the staging buffers.
    if (count == 0)
        return true;

    if (!SliceArray<kanzi::byte>::isValid(input))
        throw invalid_argument("LZ codec: Invalid input block");

    if (count > input._length - input._index)
        return false;

    if (!SliceArray<kanzi::byte>::isValid(output))
        throw invalid_argument("LZ codec: Invalid output block");

    if (output._length - output._index < getMaxEncodedLength(count))
        return false;

    // If too small, skip
    if (count < MIN_BLOCK_LENGTH)
        return false;

    if (_hashSize == 0) {
        const int newSize = 1 << HASH_LOG;
        int32* hashes = new int32[newSize];
        delete[] _hashes;
        _hashes = hashes;
        _hashSize = newSize;
    }

    if (_bufferSize < max(count / 4, 256)) {
        const int newSize = max(count / 4, 256);
        kanzi::byte* mLenBuf = new kanzi::byte[newSize];
        kanzi::byte* mBuf = nullptr;
        kanzi::byte* tkBuf = nullptr;
        kanzi::byte* litLenBuf = nullptr;

        try {
            mBuf = new kanzi::byte[newSize];
            tkBuf = new kanzi::byte[newSize];
            litLenBuf = new kanzi::byte[newSize];
        }
        catch (...) {
            delete[] mLenBuf;
            delete[] mBuf;
            delete[] tkBuf;
            delete[] litLenBuf;
            throw;
        }

        delete[] _mLenBuf;
        delete[] _mBuf;
        delete[] _tkBuf;
        delete[] _litLenBuf;
        _mLenBuf = mLenBuf;
        _mBuf = mBuf;
        _tkBuf = tkBuf;
        _litLenBuf = litLenBuf;
        _bufferSize = newSize;
    }

    memset(_hashes, 0, sizeof(int32) * _hashSize);
    const int bsVersion = (_pCtx == nullptr) ? 8 : _pCtx->getInt("bsVersion", 8);
    const bool splitLitLen = (bsVersion >= 8);
    const int srcEnd = count - 16 - 2;
    const kanzi::byte* src = &input._array[input._index];
    kanzi::byte* dst = &output._array[output._index];
    const int maxDist = (srcEnd < 4 * MAX_DISTANCE1) ? MAX_DISTANCE1 : MAX_DISTANCE2;
    const int hdrIdx = splitLitLen ? 17 : 13;
    dst[hdrIdx - 1] = (maxDist == MAX_DISTANCE1) ? kanzi::byte(0) : kanzi::byte(1);
    int mm = MIN_MATCH4;

    if (_pCtx != nullptr) {
        Global::DataType dt = (Global::DataType)_pCtx->getInt("dataType", Global::UNDEFINED);

        if (dt == Global::DNA) {
            // Longer min match for DNA input
            mm = MIN_MATCH6;
        }
        else if (dt == Global::SMALL_ALPHABET) {
            return false;
        }
    }

    // dst[hdrIdx - 1] = 0000MMMD (4 bits + 3 bits minMatch + 1 bit max distance)
    dst[hdrIdx - 1] |= kanzi::byte(((mm - 2) & 0x07) << 1); // minMatch in [2..9]
    const int minMatch = mm;
    int srcIdx = 0;
    int dstIdx = hdrIdx;
    int anchor = 0;
    int mIdx = 0;
    int mLenIdx = 0;
    int litLenIdx = 0;
    int tkIdx = 0;
    int mBufSize = _bufferSize;
    int repd[] = { count, count };
    int repIdx = 0;
    int srcInc = 0;

    while (srcIdx < srcEnd) {
        int bestLen = 0;
        const uint64 word0 = uint64(LittleEndian::readLong64(&src[srcIdx]));
        const uint64 word1 = word0 >> 8;
        const uint64 word2 = word1 >> 8;
        const int32 h0 = hash(word0);
        const int ref0 = _hashes[h0];
        _hashes[h0] = srcIdx;
        const int srcIdx1 = srcIdx + 1;
        int ref = srcIdx1 - repd[repIdx];
        const int minRef = max(srcIdx - maxDist, 0);

        if ((ref > minRef) && KANZI_MEM_EQ4(&src[srcIdx1], &src[ref])) {
            // Check repd0
            bestLen = findMatch(src, srcIdx1, ref, min(srcEnd - srcIdx1, MAX_MATCH));
        }
        else {
            ref = srcIdx1 - repd[repIdx ^ 1];

            if ((ref > minRef) && KANZI_MEM_EQ4(&src[srcIdx1], &src[ref])) {
                // Check repd1
                bestLen = findMatch(src, srcIdx1, ref, min(srcEnd - srcIdx1, MAX_MATCH));
            }
        }

        if (bestLen < minMatch) {
            // Check match at position in hash table
            ref = ref0;

            if ((ref > minRef) && KANZI_MEM_EQ4(&src[srcIdx], &src[ref])) {
                bestLen = findMatch(src, srcIdx, ref, min(srcEnd - srcIdx, MAX_MATCH));
            }

            // No good match ?
            if (bestLen < minMatch) {
                srcIdx = srcIdx1 + (srcInc >> 6);
                srcInc++;
                repIdx = 0;
                continue;
            }

            if ((srcIdx - ref != repd[0]) && (srcIdx - ref != repd[1])) {
                // Check if better match at next position
                const int32 h1 = hash(word1);
                const int ref1 = _hashes[h1];
                _hashes[h1] = srcIdx1;

                if ((ref1 > minRef + 1) && KANZI_MEM_EQ4(&src[srcIdx1 + bestLen - 3], &src[ref1 + bestLen - 3])) {
                    const int bestLen1 = findMatch(src, srcIdx1, ref1, min(srcEnd - srcIdx1, MAX_MATCH));

                    // Select best match
                    if (bestLen1 >= bestLen) {
                        ref = ref1;
                        bestLen = bestLen1;
                        srcIdx = srcIdx1;
                    }
                }

                if (T == true) {
                    const int srcIdx2 = srcIdx1 + 1;
                    const int32 h2 = hash(word2);
                    const int ref2 = _hashes[h2];
                    _hashes[h2] = srcIdx2;

                    if ((ref2 > minRef + 2) && KANZI_MEM_EQ4(&src[srcIdx2 + bestLen - 3], &src[ref2 + bestLen - 3])) {
                        const int bestLen2 = findMatch(src, srcIdx2, ref2, min(srcEnd - srcIdx2, MAX_MATCH));

                        // Select best match
                        if (bestLen2 >= bestLen) {
                            ref = ref2;
                            bestLen = bestLen2;
                            srcIdx = srcIdx2;
                        }
                    }
                }
            }

            // Extend backwards: gate on 1 byte first since most matches cannot extend.
            if ((srcIdx > anchor) && (ref > 0) && (src[srcIdx - 1] == src[ref - 1])) {
                int maxBack = min(srcIdx - anchor, ref);
                int back = 1;

                while (back + 8 <= maxBack) {
                    const uint64 diff = uint64(BigEndian::readLong64(&src[srcIdx - back - 8])) ^
                                        uint64(BigEndian::readLong64(&src[ref - back - 8]));

                    if (diff != 0) {
                        back += Global::trailingZeros(diff) >> 3;
                        maxBack = back;
                        break;
                    }

                    back += 8;
                }

                while ((back < maxBack) && (src[srcIdx - back - 1] == src[ref - back - 1]))
                    back++;

                bestLen += back;
                ref -= back;
                srcIdx -= back;
            }

            if (bestLen > MAX_MATCH) {
                ref += (bestLen - MAX_MATCH);
                srcIdx += (bestLen - MAX_MATCH);
                bestLen = MAX_MATCH;
            }
        }
        else {
            if ((bestLen >= MAX_MATCH) || (src[srcIdx] != src[ref - 1])) {
                srcIdx++;
                const int32 h1 = hash(word1);
                _hashes[h1] = srcIdx;
            }
            else {
                bestLen++;
                ref--;
            }
        }

        // Emit match
        srcInc = 0;

        // Token: 3 bits litLen + 2 bits flag + 3 bits mLen (LLLFFMMM)
        //    or  3 bits litLen + 3 bits flag + 2 bits mLen (LLLFFFMM)
        // LLL : <= 7 --> LLL == literal length (if 7, remainder encoded outside of token)
        // MMM : <= 7 --> MMM == match length (if 7, remainder encoded outside of token)
        // MM  : <= 3 --> MM  == match length (if 3, remainder encoded outside of token)
        // FF = 01    --> 1 byte dist
        // FF = 10    --> 2 byte dist
        // FF = 11    --> 3 byte dist
        // FFF = 000  --> dist == repd0
        // FFF = 001  --> dist == repd1
        const int dist = srcIdx - ref;
        int token, mLenTh;

        if (dist == repd[0]) {
            token = 0x00;
            mLenTh = 3;
        }
        else if (dist == repd[1]) {
            token = 0x04;
            mLenTh = 3;
        }
        else {
            // Emit distance (since not repeat)
            //   1-byte distance: dist - 1
            //   2-byte distance: dist - 257
            //   3-byte distance: dist - 65793
            const int encodedDist = dist - 1;

            if (encodedDist < 256) {
                _mBuf[mIdx++] = kanzi::byte(encodedDist);
                token = 0x08;
            }
            else if (encodedDist < 65792) {
                const uint32 value = uint32(encodedDist - 256) << 16;
                BigEndian::writeInt32(&_mBuf[mIdx], int32(value));
                mIdx += 2;
                token = 0x10;
            }
            else {
                const uint32 value = uint32(encodedDist - 65792) << 8;
                BigEndian::writeInt32(&_mBuf[mIdx], int32(value));
                mIdx += 3;
                token = 0x18;
            }
            mLenTh = 7;
        }

        const int mLen = bestLen - minMatch;

        // Emit match length
        if (mLen >= mLenTh) {
            token += mLenTh;
            mLenIdx += emitLength(&_mLenBuf[mLenIdx], mLen - mLenTh);
        }
        else {
            token += mLen;
        }

        repd[1] = repd[0];
        repd[0] = dist;
        repIdx = 1;
        const int litLen = srcIdx - anchor;

        // Emit token
        // Literals to process ?
        if (litLen == 0) {
            _tkBuf[tkIdx++] = kanzi::byte(token);
        }
        else {
            // Emit literal length
            if (litLen >= 7) {
                if (litLen >= (1 << 24))
                    return false;

                _tkBuf[tkIdx++] = kanzi::byte((7 << 5) | token);

                if (splitLitLen)
                    litLenIdx += emitLength(&_litLenBuf[litLenIdx], litLen - 7);
                else
                    dstIdx += emitLength(&dst[dstIdx], litLen - 7);
            }
            else {
                _tkBuf[tkIdx++] = kanzi::byte((litLen << 5) | token);
            }

            // Emit literals
            emitLiterals(&src[anchor], &dst[dstIdx], litLen);
            dstIdx += litLen;
        }

        if (mIdx >= mBufSize - 8) {
            // Expand match buffer
            const int newSize = (mBufSize * 3) / 2;
            kanzi::byte* mBuf = new kanzi::byte[newSize];
            memcpy(&mBuf[0], &_mBuf[0], mBufSize);

            if (_mBuf != nullptr)
                delete[] _mBuf;

            _mBuf = mBuf;
            mBufSize = newSize;
        }

        // Fill _hashes and update positions. The current position was already
        // inserted above; sample four positions out of every eight (offsets
        // 1, 3, 5, and 7; two even and two odd) to reduce hash-table work
        // while retaining coverage.
        anchor = srcIdx + bestLen;
        int hashIdx = srcIdx + 1;

        while (hashIdx + 6 < anchor) {
            const int32 hh0 = hash(&src[hashIdx]);
            const int32 hh1 = hash(&src[hashIdx + 2]);
            const int32 hh2 = hash(&src[hashIdx + 4]);
            const int32 hh3 = hash(&src[hashIdx + 6]);
            _hashes[hh0] = hashIdx;
            _hashes[hh1] = hashIdx + 2;
            _hashes[hh2] = hashIdx + 4;
            _hashes[hh3] = hashIdx + 6;
            hashIdx += 8;
        }

        const int32 hh0 = hash(&src[anchor - 4]);
        _hashes[hh0] = anchor - 4;
        const int32 hh1 = hash(&src[anchor - 3]);
        _hashes[hh1] = anchor - 3;
        const int32 hh2 = hash(&src[anchor - 2]);
        _hashes[hh2] = anchor - 2;
        const int32 hh3 = hash(&src[anchor - 1]);
        _hashes[hh3] = anchor - 1;
        srcIdx = anchor;
    }

    // Emit last literals
    const int litLen = count - anchor;

    if (dstIdx + litLen + tkIdx + mIdx + mLenIdx + litLenIdx + ((litLen >= 7) ? 4 : 0) >= count)
        return false;

    if (litLen >= 7) {
        _tkBuf[tkIdx++] = kanzi::byte(7 << 5);

        if (splitLitLen)
            litLenIdx += emitLength(&_litLenBuf[litLenIdx], litLen - 7);
        else
            dstIdx += emitLength(&dst[dstIdx], litLen - 7);
    }
    else {
        _tkBuf[tkIdx++] = kanzi::byte(litLen << 5);
    }

    memcpy(&dst[dstIdx], &src[anchor], litLen);
    dstIdx += litLen;

    if (dstIdx + tkIdx + mIdx + mLenIdx + litLenIdx >= count)
        return false;

    // Emit buffers: literals + tokens + matches (+ mLen + litLen in bsVersion >= 8)
    LittleEndian::writeInt32(&dst[0], dstIdx);
    LittleEndian::writeInt32(&dst[4], tkIdx);
    LittleEndian::writeInt32(&dst[8], mIdx);

    if (splitLitLen)
        LittleEndian::writeInt32(&dst[12], mLenIdx);

    memcpy(&dst[dstIdx], &_tkBuf[0], tkIdx);
    dstIdx += tkIdx;
    memcpy(&dst[dstIdx], &_mBuf[0], mIdx);
    dstIdx += mIdx;
    memcpy(&dst[dstIdx], &_mLenBuf[0], mLenIdx);
    dstIdx += mLenIdx;

    if (splitLitLen) {
        memcpy(&dst[dstIdx], &_litLenBuf[0], litLenIdx);
        dstIdx += litLenIdx;
    }

    input._index += count;
    output._index += dstIdx;
    return dstIdx <= count - (count / 100);
}

template <bool T>
bool LZXCodec<T>::inverse(SliceArray<kanzi::byte>& input, SliceArray<kanzi::byte>& output, int count)
{
    if (count == 0)
        return true;

    if (count < 13)
        return false;

    if (!SliceArray<kanzi::byte>::isValid(input))
        throw invalid_argument("LZ codec: Invalid input block");

    if (!SliceArray<kanzi::byte>::isValid(output))
        throw invalid_argument("LZ codec: Invalid output block");

    // CompressedInputStream supplies trailing input padding. The versioned
    // decoders rely on READ_LENGTH_GUARD bytes for readLength() lookahead.
    int bsVersion = _pCtx == nullptr ? 8 : _pCtx->getInt("bsVersion", 8);

    if (bsVersion < 6)
       return inverseV5(input, output, count);

    if (bsVersion < 7)
        return inverseV6(input, output, count);

    if (bsVersion < 8)
        return inverseV7(input, output, count);

    return inverseV8(input, output, count);
}


template <bool T>
bool LZXCodec<T>::inverseV6(SliceArray<kanzi::byte>& input, SliceArray<kanzi::byte>& output, int count)
{
    const int inputSize = input._length - input._index;

    // readLength() reads four bytes for a three-byte length encoding.
    if ((inputSize < READ_LENGTH_GUARD) || (count > inputSize - READ_LENGTH_GUARD))
       return false;

    const int dstCapacity = output._length - output._index;

    // A 16-byte match copy may write up to 15 bytes past the logical match end.
    if (dstCapacity < 15)
        return false;

    const int dstEnd = dstCapacity - 15;
    kanzi::byte* dst = &output._array[output._index];
    const kanzi::byte* src = &input._array[input._index];

    int tkIdx = LittleEndian::readInt32(&src[0]);
    int mIdx = LittleEndian::readInt32(&src[4]);
    int mLenIdx = LittleEndian::readInt32(&src[8]);

    // Sanity checks
    if ((tkIdx < 0) || (mIdx < 0) || (mLenIdx < 0))
        return false;

    if ((tkIdx <= 13) || (tkIdx > count) || (mIdx > count - tkIdx) || (mLenIdx > count - tkIdx - mIdx))
        return false;

    mIdx += tkIdx;
    mLenIdx += mIdx;

    const int tokenEnd = mIdx;
    const int matchEnd = mLenIdx;
    const int srcEnd = tkIdx - 13;
    const int litEnd = tkIdx;
    const int maxDist = ((int(src[12]) & 1) == 0) ? MAX_DISTANCE1 : MAX_DISTANCE2;
    const int minMatch = ((int(src[12]) >> 1) & 0x07) + 2;
    bool res = true;
    int srcIdx = 13;
    int dstIdx = 0;
    int repd0 = count;
    int repd1 = count;

    while (true) {
        if (KANZI_UNLIKELY(tkIdx >= tokenEnd)) {
            res = false;
            goto exit;
        }

        const int token = int(src[tkIdx++]);

        // Get match length and distance
        int mLen, dist;

        if ((token & 0x18) == 0) {
            // Repetition distance, read mLen remainder (if any) outside of token
            mLen = token & 0x03;

            if (KANZI_UNLIKELY((mLenIdx >= count) && (mLen == 3))) {
                res = false;
                goto exit;
            }

            mLen += (mLen == 3 ? minMatch + int(readLength(src, mLenIdx)) : minMatch);
            dist = (token & 0x04) == 0 ? repd0 : repd1;
        }
        else {
            // Read mLen remainder (if any) outside of token
            mLen = token & 0x07;

            if (KANZI_UNLIKELY((mLenIdx >= count) && (mLen == 7))) {
                res = false;
                goto exit;
            }

            mLen += (mLen == 7 ? minMatch + int(readLength(src, mLenIdx)) : minMatch);

            if (KANZI_UNLIKELY(mIdx >= count)) {
                res = false;
                goto exit;
            }

            dist = int(src[mIdx++]);
            const int f1 = (token >> 4) & 1;
            const int f2 = (token >> 3) & f1;
            dist = (dist << (8 & -f1)) | (-f1 & int(src[mIdx]));
            mIdx += f1;
            dist = (dist << (8 & -f2)) | (-f2 & int(src[mIdx]));
            mIdx += f2;
        }

        if (token >= 32) {
            // Get literal length
            const uint litLen = (token >= 0xE0) ? uint(7) + readLength(src, srcIdx) : uint(token >> 5);

            if (KANZI_UNLIKELY((uint(srcIdx) + litLen > uint(litEnd)) || (litLen > uint(dstEnd - dstIdx)))) {
                res = false;
                goto exit;
            }

            // Emit literals
            const kanzi::byte* s = &src[srcIdx];
            kanzi::byte* d = &dst[dstIdx];
            srcIdx += int(litLen);
            dstIdx += int(litLen);

            if (srcIdx >= srcEnd) {
                memcpy(d, s, litLen);
                break;
            }

            emitLiterals(s, d, litLen);
        }

        repd1 = repd0;
        repd0 = dist;
        const int mEnd = dstIdx + mLen;
        int ref = dstIdx - dist;

        // Sanity check
        if ((dist == 0) || (ref < 0) || (dist > maxDist) || (mEnd > dstEnd)) {
            res = false;
            goto exit;
        }

        if ((dist >= 64) && (mLen >= 64))
            prefetchRead(&dst[dstIdx + 64]);

        // Copy match
        if (dist >= 16) {
            do {
                // The stream decoder supplies trailing padding for this
                // 16-byte copy, which may write up to 15 bytes past mEnd.
                KANZI_MEM_CP16(&dst[dstIdx], &dst[ref]);
                ref += 16;
                dstIdx += 16;
            } while (dstIdx < mEnd);
        }
        else if (dist != 1) {
            const kanzi::byte* s = &dst[ref];
            kanzi::byte* p = &dst[dstIdx];
            const kanzi::byte* pend = &p[mLen];

            while (p < pend)
               *p++ = *s++;
        }
        else {
            // dist = 1
            memset(&dst[dstIdx], int(dst[ref]), mLen);
        }

        dstIdx = mEnd;
    }

exit:
    output._index += dstIdx;
    input._index += count;
    return res && (srcIdx == srcEnd + 13) && (tkIdx == tokenEnd) &&
        (mIdx == matchEnd) && (mLenIdx == count);
}


template <bool T>
bool LZXCodec<T>::inverseV7(SliceArray<kanzi::byte>& input, SliceArray<kanzi::byte>& output, int count)
{
    return inverseStream<false>(input, output, count);
}


template <bool T>
bool LZXCodec<T>::inverseV8(SliceArray<kanzi::byte>& input, SliceArray<kanzi::byte>& output, int count)
{
    return inverseStream<true>(input, output, count);
}


template <bool T>
template <bool V8>
bool LZXCodec<T>::inverseStream(SliceArray<kanzi::byte>& input, SliceArray<kanzi::byte>& output, int count)
{
    const int hdrSize = V8 ? 17 : 13;

    if (count < hdrSize)
        return false;

    const int inputSize = input._length - input._index;

    // readLength() reads four bytes for a three-byte length encoding.
    if ((inputSize < READ_LENGTH_GUARD) || (count > inputSize - READ_LENGTH_GUARD))
       return false;

    const int dstCapacity = output._length - output._index;

    // A 16-byte match copy may write up to 15 bytes past the logical match end.
    if (dstCapacity < 15)
        return false;

    const int dstEnd = dstCapacity - 15;
    kanzi::byte* dst = &output._array[output._index];
    const kanzi::byte* src = &input._array[input._index];

    int tkIdx = LittleEndian::readInt32(&src[0]);
    const int tkLen = LittleEndian::readInt32(&src[4]);
    const int mLenB = LittleEndian::readInt32(&src[8]);

    // Sanity checks
    if ((tkIdx < hdrSize) || (tkIdx > count) || (tkLen < 0) || (tkLen > count - tkIdx) || (mLenB < 0) || (mLenB > count - tkIdx - tkLen))
        return false;

    const int rem = count - tkIdx - tkLen - mLenB;
    const int mLenLen = V8 ? LittleEndian::readInt32(&src[12]) : rem;

    if ((mLenLen < 0) || (mLenLen > rem))
        return false;

    int mIdx = tkIdx + tkLen;
    int mLenIdx = mIdx + mLenB;
    int litLenIdx = V8 ? (mLenIdx + mLenLen) : count;

    const int tokenEnd = mIdx;
    const int matchEnd = mLenIdx;
    const int mLenEnd = V8 ? litLenIdx : count;
    const int srcEnd = tkIdx - 13;
    const int litEnd = tkIdx;
    const int maxDist = ((int(src[hdrSize - 1]) & 1) == 0) ? MAX_DISTANCE1 : MAX_DISTANCE2;
    const int minMatch = ((int(src[hdrSize - 1]) >> 1) & 0x07) + 2;
    bool res = true;
    int srcIdx = hdrSize;
    int dstIdx = 0;
    int repd0 = count;
    int repd1 = count;

    while (true) {
        if (KANZI_UNLIKELY(tkIdx >= tokenEnd)) {
            res = false;
            goto exit;
        }

        const int token = int(src[tkIdx++]);

        // Get match length and distance
        int mLen, dist;

        if ((token & 0x18) == 0) {
            // Repetition distance, read mLen remainder (if any) outside of token
            mLen = token & 0x03;

            if (KANZI_UNLIKELY((mLen == 3) && (mLenIdx >= mLenEnd))) {
                res = false;
                goto exit;
            }

            mLen += (mLen == 3 ? minMatch + int(readLength(src, mLenIdx)) : minMatch);
            dist = (token & 0x04) == 0 ? repd0 : repd1;
        }
        else {
            // Read mLen remainder (if any) outside of token
            mLen = token & 0x07;

            if (KANZI_UNLIKELY((mLen == 7) && (mLenIdx >= mLenEnd))) {
                res = false;
                goto exit;
            }

            mLen += (mLen == 7 ? minMatch + int(readLength(src, mLenIdx)) : minMatch);

            if (KANZI_UNLIKELY(mIdx >= matchEnd)) {
                res = false;
                goto exit;
            }

            static const uint32 DIST_BIAS[4] = { 0, 1, 257, 65793 };
            const int width = (token >> 3) & 3;

            const uint32 value = uint32(BigEndian::readInt32(&src[mIdx]));
            dist = int((value >> (32 - (token & 0x18))) + DIST_BIAS[width]);
            mIdx += width;
        }

        if (token >= 32) {
            // Get literal length
            uint litLen;

            if (V8) {
                if (KANZI_UNLIKELY((token >= 0xE0) && (litLenIdx >= count))) {
                    res = false;
                    goto exit;
                }

                litLen = (token >= 0xE0) ? uint(7) + readLength(src, litLenIdx) : uint(token >> 5);
            }
            else {
                litLen = (token >= 0xE0) ? uint(7) + readLength(src, srcIdx) : uint(token >> 5);
            }

            if (KANZI_UNLIKELY((uint(srcIdx) + litLen > uint(litEnd)) || (litLen > uint(dstEnd - dstIdx)))) {
                res = false;
                goto exit;
            }

            // Emit literals
            const kanzi::byte* s = &src[srcIdx];
            kanzi::byte* d = &dst[dstIdx];
            srcIdx += int(litLen);
            dstIdx += int(litLen);

            if (KANZI_UNLIKELY(srcIdx >= srcEnd)) {
                memcpy(d, s, litLen);
                break;
            }

            emitLiterals(s, d, litLen);
        }

        repd1 = repd0;
        repd0 = dist;
        const int mEnd = dstIdx + mLen;
        int ref = dstIdx - dist;

        // Sanity check
        if (KANZI_UNLIKELY((ref < 0) || (dist > maxDist) || (mEnd > dstEnd))) {
            res = false;
            goto exit;
        }

        // Copy match
        if (dist >= 16) {
            if (mLen <= 16) {
                KANZI_MEM_CP16(&dst[dstIdx], &dst[ref]);
            }
            else {
                do {
                    // The stream decoder supplies trailing padding for this
                    // 16-byte copy, which may write up to 15 bytes past mEnd.
                    KANZI_MEM_CP16(&dst[dstIdx], &dst[ref]);
                    ref += 16;
                    dstIdx += 16;
                } while (dstIdx < mEnd);
            }
        }
        else if (dist != 1) {
            const kanzi::byte* s = &dst[ref];
            kanzi::byte* p = &dst[dstIdx];
            const kanzi::byte* pend = &p[mLen];

            while (p < pend)
               *p++ = *s++;
        }
        else {
            // dist = 1
            memset(&dst[dstIdx], int(dst[ref]), mLen);
        }

        dstIdx = mEnd;
    }

exit:
    output._index += dstIdx;
    input._index += count;
    return res && (srcIdx == litEnd) && (tkIdx == tokenEnd) &&
        (mIdx == matchEnd) && (mLenIdx == mLenEnd) && (litLenIdx == count);
}


template <bool T>
bool LZXCodec<T>::inverseV5(SliceArray<kanzi::byte>& input, SliceArray<kanzi::byte>& output, int count)
{
    const int inputSize = input._length - input._index;

    // readLength() reads four bytes for a three-byte length encoding.
    if ((inputSize < READ_LENGTH_GUARD) || (count > inputSize - READ_LENGTH_GUARD))
        return false;

    const int dstEnd = output._length - output._index;
    kanzi::byte* dst = &output._array[output._index];
    const kanzi::byte* src = &input._array[input._index];

    int tkIdx = LittleEndian::readInt32(&src[0]);
    int mIdx = LittleEndian::readInt32(&src[4]);
    int mLenIdx = LittleEndian::readInt32(&src[8]);

    // Sanity checks
    if ((tkIdx < 0) || (mIdx < 0) || (mLenIdx < 0))
        return false;

    if ((tkIdx <= 13) || (tkIdx > count) || (mIdx > count - tkIdx) || (mLenIdx > count - tkIdx - mIdx))
        return false;

    mIdx += tkIdx;
    mLenIdx += mIdx;

    const int tokenEnd = mIdx;
    const int matchEnd = mLenIdx;
    const int srcEnd = tkIdx - 13;
    const int litEnd = tkIdx;
    const int mFlag = int(src[12]) & 1;
    const int maxDist = (mFlag == 0) ? MAX_DISTANCE1 : MAX_DISTANCE2;
    const int mmIdx = (int(src[12]) >> 1) & 0x03;
    const int MIN_MATCHES[4] = { MIN_MATCH4, MIN_MATCH9, MIN_MATCH6, MIN_MATCH6 };
    const int minMatch = MIN_MATCHES[mmIdx];
    bool res = true;
    int srcIdx = 13;
    int dstIdx = 0;
    int repd0 = 0;
    int repd1 = 0;

    while (true) {
        if (KANZI_UNLIKELY(tkIdx >= tokenEnd)) {
            res = false;
            goto exit;
        }

        const int token = int(src[tkIdx++]);

        if (token >= 32) {
            // Get literal length
            const uint litLen = (token >= 0xE0) ? uint(7) + readLength(src, srcIdx) : uint(token >> 5);

            if (KANZI_UNLIKELY((uint(srcIdx) + litLen > uint(litEnd)) || (litLen > uint(dstEnd - dstIdx)))) {
                res = false;
                goto exit;
            }

            // Emit literals
            const kanzi::byte* s = &src[srcIdx];
            kanzi::byte* d = &dst[dstIdx];
            srcIdx += int(litLen);
            dstIdx += int(litLen);

            if (srcIdx >= srcEnd) {
                memcpy(d, s, litLen);
                break;
            }

            emitLiterals(s, d, litLen);
        }

        // Get match length and distance
        int mLen = token & 0x0F;
        int dist;

        if (mLen == 15) {
            // Repetition distance, read mLen fully outside of token

            if (KANZI_UNLIKELY(mLenIdx >= count)) {
                res = false;
                goto exit;
            }

            mLen = minMatch + int(readLength(src, mLenIdx));
            dist = ((token & 0x10) == 0) ? repd0 : repd1;
        }
        else {
            // Read mLen remainder (if any) outside of token

            if (KANZI_UNLIKELY((mLen == 14) && (mLenIdx >= count))) {
                res = false;
                goto exit;
            }

            mLen = (mLen == 14) ? 14 + minMatch + int(readLength(src, mLenIdx)) : mLen + minMatch;

            if (KANZI_UNLIKELY(mIdx >= count)) {
                res = false;
                goto exit;
            }

            dist = int(src[mIdx++]);

            if (mFlag != 0)
                dist = (dist << 8) | int(src[mIdx++]);

            const int t = (token >> 4) & 1;
            dist = (dist << (8 * t)) | (-t & int(src[mIdx]));
            mIdx += t;
        }

        prefetchRead(&src[mLenIdx]);
        repd1 = repd0;
        repd0 = dist;
        const int mEnd = dstIdx + mLen;
        int ref = dstIdx - dist;

        // Sanity check
        if ((dist == 0) || (ref < 0) || (dist > maxDist) || (mEnd > dstEnd)) {
            res = false;
            goto exit;
        }

        prefetchWrite(&dst[dstIdx]);

        // Copy match
        if (dist >= 16) {
            do {
                // The stream decoder supplies trailing padding for this
                // 16-byte copy, which may write up to 15 bytes past mEnd.
                KANZI_MEM_CP16(&dst[dstIdx], &dst[ref]);
                ref += 16;
                dstIdx += 16;
            } while (dstIdx < mEnd);
        }
        else if (dist != 1) {
            const kanzi::byte* s = &dst[ref];
            kanzi::byte* p = &dst[dstIdx];
            const kanzi::byte* pend = &p[mLen];

            while (p < pend)
               *p++ = *s++;
        }
        else {
            // dist = 1
            memset(&dst[dstIdx], int(dst[ref]), mLen);
        }

        dstIdx = mEnd;
    }

exit:
    output._index += dstIdx;
    input._index += count;
    return res && (srcIdx == srcEnd + 13) && (tkIdx == tokenEnd) &&
        (mIdx == matchEnd) && (mLenIdx == count);
}


const uint LZPCodec::HASH_LOG = 16;
const uint LZPCodec::HASH_SHIFT = 32 - HASH_LOG;
const int LZPCodec::MIN_MATCH = 64;
const int LZPCodec::MIN_BLOCK_LENGTH = 128;
const int LZPCodec::MATCH_FLAG = 0xFC;


bool LZPCodec::forward(SliceArray<kanzi::byte>& input, SliceArray<kanzi::byte>& output, int count)
{
    if (count == 0)
        return true;

    if (count < 4)
        return false;

    if (!SliceArray<kanzi::byte>::isValid(input))
        throw invalid_argument("LZP codec: Invalid input block");

    if (!SliceArray<kanzi::byte>::isValid(output))
        throw invalid_argument("LZP codec: Invalid output block");

    if (count > input._length - input._index)
        return false;

    if (output._length - output._index < getMaxEncodedLength(count))
        return false;

    // If too small, skip
    if (count < MIN_BLOCK_LENGTH)
        return false;

    const kanzi::byte* src = &input._array[input._index];
    kanzi::byte* dst = &output._array[output._index];
    const int srcEnd = count;
    const int dstEnd = count - (count >> 6);
    const int minMatch = MIN_MATCH;

    if (_hashSize == 0) {
        const int newSize = 1 << HASH_LOG;
        int32* hashes = new int32[newSize];
        delete[] _hashes;
        _hashes = hashes;
        _hashSize = newSize;
    }

    memset(_hashes, 0, sizeof(int32) * _hashSize);
    int dstIdx = 0;
    dst[dstIdx++] = kanzi::byte((minMatch - 2) & 0x7F); // emit minMatch
    dst[dstIdx++] = src[0];
    dst[dstIdx++] = src[1];
    dst[dstIdx++] = src[2];
    dst[dstIdx++] = src[3];
    uint ctx = LittleEndian::readInt32(&src[0]);
    int srcIdx = 4;

    while ((srcIdx < srcEnd - minMatch) && (dstIdx < dstEnd)) {
        const uint32 h = hash(ctx);
        const int32 ref = _hashes[h];
        _hashes[h] = srcIdx;
        int bestLen = 0;

        // Check the last word first, then validate the rest of the minimum
        // match before extending beyond it.
        if ((ref != 0) &&
            KANZI_MEM_EQ8(&src[ref + minMatch - 8], &src[srcIdx + minMatch - 8]) &&
            KANZI_MEM_EQ16(&src[ref], &src[srcIdx]) &&
            KANZI_MEM_EQ16(&src[ref + 16], &src[srcIdx + 16]) &&
            KANZI_MEM_EQ16(&src[ref + 32], &src[srcIdx + 32]) &&
            KANZI_MEM_EQ8(&src[ref + 48], &src[srcIdx + 48])) {
            bestLen = minMatch + findMatch(src, srcIdx + minMatch,
                                           ref + minMatch,
                                           srcEnd - srcIdx - minMatch);
        }

        // No good match ?
        if (bestLen < minMatch) {
            const uint val = uint(src[srcIdx]);
            ctx = (ctx << 8) | val;
            dst[dstIdx++] = src[srcIdx++];

            if ((ref != 0) && (val == MATCH_FLAG)) {
                if (dstIdx >= dstEnd)
                    return false;

                dst[dstIdx++] = kanzi::byte(0xFF);
            }

            continue;
        }

        srcIdx += bestLen;
        prefetchRead(&src[srcIdx]);
        ctx = LittleEndian::readInt32(&src[srcIdx - 4]);
        dst[dstIdx++] = kanzi::byte(MATCH_FLAG);
        const int extra = bestLen - minMatch;

        // Emit match length
        if (extra < 254) {
            if (dstIdx >= dstEnd)
                return false;

            dst[dstIdx++] = kanzi::byte(extra);
        }
        else {
            const int extensions = extra / 254;
            const int remainder = extra % 254;

            // The remainder byte is required after all extension bytes.
            if (extensions >= dstEnd - dstIdx)
                return false;

            memset(&dst[dstIdx], 0xFE, size_t(extensions));
            dstIdx += extensions;
            dst[dstIdx++] = kanzi::byte(remainder);
        }
    }

    while ((srcIdx < srcEnd) && (dstIdx < dstEnd)) {
        const uint32 h = hash(ctx);
        const int ref = _hashes[h];
        _hashes[h] = srcIdx;
        const uint val = uint(src[srcIdx]);
        ctx = (ctx << 8) | val;
        dst[dstIdx++] = src[srcIdx++];

        if ((ref != 0) && (val == MATCH_FLAG)) {
            if (dstIdx >= dstEnd)
                return false;

            dst[dstIdx++] = kanzi::byte(0xFF);
        }
    }

    input._index += srcIdx;
    output._index += dstIdx;
    return (srcIdx == count) && (dstIdx < dstEnd);
}

bool LZPCodec::inverse(SliceArray<kanzi::byte>& input, SliceArray<kanzi::byte>& output, int count)
{
    if (count == 0)
        return true;

    if (!SliceArray<kanzi::byte>::isValid(input))
        throw invalid_argument("LZP codec: Invalid input block");

    if (!SliceArray<kanzi::byte>::isValid(output))
        throw invalid_argument("LZP codec: Invalid output block");

    if (count > input._length - input._index)
        return false;

    const bool hasMinMatchHeader = _bsVersion >= 8;
    const int headerSize = hasMinMatchHeader ? 1 : 0;

    if (count < 4 + hasMinMatchHeader)
        return false;

    const int dstCapacity = output._length - output._index;

    // The 16-byte match copy may write up to 15 bytes past the match end.
    if (dstCapacity < 15)
        return false;

    const int srcEnd = count;
    const int dstEnd = dstCapacity - 15;
    const kanzi::byte* src = &input._array[input._index];
    kanzi::byte* dst = &output._array[output._index];
    const int minMatch = hasMinMatchHeader ? ((int(src[0]) & 0x7F) + 2) : 64;

    if (dstEnd < count)
        return false;

    if (_hashSize == 0) {
        const int newSize = 1 << HASH_LOG;
        int32* hashes = new int32[newSize];
        delete[] _hashes;
        _hashes = hashes;
        _hashSize = newSize;
    }

    memset(_hashes, 0, sizeof(int32) * _hashSize);
    dst[0] = src[headerSize];
    dst[1] = src[headerSize + 1];
    dst[2] = src[headerSize + 2];
    dst[3] = src[headerSize + 3];
    uint32 ctx = LittleEndian::readInt32(&dst[0]);
    int srcIdx = headerSize + 4;
    int dstIdx = 4;

#if (__cplusplus >= 201103L) || (defined(_MSVC_LANG) && _MSVC_LANG >= 201103L)
    const uint64 ones = 0x0101010101010101ULL;
#else
    const uint64 ones = (uint64(0x01010101U) << 32) | uint64(0x01010101U);
#endif
    const uint64 highBits = ones << 7;
    const uint64 matchMask = ones * MATCH_FLAG;

    while (srcIdx < srcEnd) {
        // Fast path: process 8 ordinary literals at a time when no byte is MATCH_FLAG.
        // Keep the left-shift context recurrence and hash stores in source order.
        while ((srcIdx + 8 <= srcEnd) && (dstIdx + 8 <= dstEnd)) {
            const uint64 w = uint64(LittleEndian::readLong64(&src[srcIdx]));
            const uint64 x = w ^ matchMask;

            if (((x - ones) & ~x & highBits) != 0)
                break;

            memcpy(&dst[dstIdx], &src[srcIdx], 8);
            _hashes[hash(ctx)] = dstIdx;
            ctx = (ctx << 8) | uint32(w & 0xFF);
            _hashes[hash(ctx)] = dstIdx + 1;
            ctx = (ctx << 8) | uint32((w >> 8) & 0xFF);
            _hashes[hash(ctx)] = dstIdx + 2;
            ctx = (ctx << 8) | uint32((w >> 16) & 0xFF);
            _hashes[hash(ctx)] = dstIdx + 3;
            ctx = (ctx << 8) | uint32((w >> 24) & 0xFF);
            _hashes[hash(ctx)] = dstIdx + 4;
            ctx = (ctx << 8) | uint32((w >> 32) & 0xFF);
            _hashes[hash(ctx)] = dstIdx + 5;
            ctx = (ctx << 8) | uint32((w >> 40) & 0xFF);
            _hashes[hash(ctx)] = dstIdx + 6;
            ctx = (ctx << 8) | uint32((w >> 48) & 0xFF);
            _hashes[hash(ctx)] = dstIdx + 7;
            ctx = (ctx << 8) | uint32(w >> 56);
            srcIdx += 8;
            dstIdx += 8;
        }

        if (srcIdx >= srcEnd)
            break;

        const int32 h = hash(ctx);
        int ref = _hashes[h];
        _hashes[h] = dstIdx;

        if ((src[srcIdx] != kanzi::byte(MATCH_FLAG)) || (ref == 0)) {
            if (dstIdx >= dstEnd)
                return false;

            ctx = (ctx << 8) | uint32(src[srcIdx]);
            dst[dstIdx++] = src[srcIdx++];
            continue;
        }

        srcIdx++;

        if (srcIdx >= srcEnd)
            return false;

        if (src[srcIdx] == kanzi::byte(0xFF)) {
            if (dstIdx >= dstEnd)
                return false;

            ctx = (ctx << 8) | uint32(MATCH_FLAG);
            dst[dstIdx++] = kanzi::byte(MATCH_FLAG);
            srcIdx++;
            continue;
        }

        uint64 mLen = uint64(minMatch);

        if (src[srcIdx] == kanzi::byte(0xFE)) {
            const uint64 feWord = uint64(0xFEFEFEFEFEFEFEFE);

            // Consume complete runs of 0xFE eight bytes at a time. The
            // little-endian load makes the first non-0xFE byte the first
            // nonzero byte in diff, so trailingZeros(diff) identifies the
            // number of preceding extension bytes.
            while (srcEnd - srcIdx >= 8) {
                const uint64 diff = uint64(LittleEndian::readLong64(&src[srcIdx])) ^ feWord;

                if (diff != 0) {
                    const int run = Global::trailingZeros(diff) >> 3;
                    srcIdx += run;
                    mLen += uint64(run * 254);
                    break;
                }

                srcIdx += 8;
                mLen += uint64(8 * 254);
            }

            while ((srcIdx < srcEnd) && (src[srcIdx] == kanzi::byte(0xFE))) {
                srcIdx++;
                mLen += 254;
            }

            if (KANZI_UNLIKELY(srcIdx >= srcEnd))
                return false;
        }

        mLen += uint64(src[srcIdx++]);

        if (KANZI_UNLIKELY(mLen > uint64(dstEnd - dstIdx)))
            return false;

        const int matchLen = int(mLen);
        const int mEnd = dstIdx + matchLen;
        const int dist = dstIdx - ref;

        if (dist >= 16) {
            do {
                KANZI_MEM_CP16(&dst[dstIdx], &dst[ref]);
                ref += 16;
                dstIdx += 16;
            } while (dstIdx < mEnd);
        }
        else {
            switch (dist) {
            case 1:
                memset(&dst[dstIdx], int(dst[ref]), size_t(matchLen));
                break;
            case 2:
            case 4:
            case 8: {
                // These distances divide an 8-byte word. Build one complete
                // period from the valid source bytes, then copy whole words.
                kanzi::byte pattern[8];

                for (int i = 0; i < 8; i++)
                    pattern[i] = dst[ref + (i % dist)];

                int copied = 0;

                while (matchLen - copied >= 8) {
                    KANZI_MEM_CP8(&dst[dstIdx + copied], &pattern[0]);
                    copied += 8;
                }

                if (copied < matchLen)
                    memcpy(&dst[dstIdx + copied], &pattern[0], size_t(matchLen - copied));

                break;
            }
            default: {
                // For the other short distances, use a local repeated pattern.
                // The phase changes at every wide copy, so copying from the
                // already expanded output would be an overlapping copy.
                kanzi::byte pattern[32];

                for (int i = 0; i < 32; i++)
                    pattern[i] = dst[ref + (i % dist)];

                int copied = 0;
                int phase = 0;

                while (matchLen - copied >= 16) {
                    KANZI_MEM_CP16(&dst[dstIdx + copied], &pattern[phase]);
                    copied += 16;
                    phase = (phase + 16) % dist;
                }

                if (matchLen - copied >= 8) {
                    KANZI_MEM_CP8(&dst[dstIdx + copied], &pattern[phase]);
                    copied += 8;
                    phase = (phase + 8) % dist;
                }

                if (copied < matchLen)
                    memcpy(&dst[dstIdx + copied], &pattern[phase], size_t(matchLen - copied));

                break;
            }
            }
        }

        dstIdx = mEnd;
        ctx = LittleEndian::readInt32(&dst[dstIdx - 4]);
    }

    input._index += srcIdx;
    output._index += dstIdx;
    return srcIdx == srcEnd;
}


const uint LZFCodec::HASH_LOG = 18;
const uint LZFCodec::SHORT_HASH_LOG = 15;
const int LZFCodec::MIN_MATCH = 4;
const int LZFCodec::MIN_DISTANCE = 8;
const int LZFCodec::MAX_DISTANCE = (1 << 26) - 2;
const int LZFCodec::MAX_MATCH = 65793;
const int LZFCodec::TAIL = 18;
const int LZFCodec::MIN_BLOCK_LENGTH = 6 + LZFCodec::TAIL;
// With 8 tag bits in 32-bit _hashes[], storing (pos + 1) fits up to 2^24 - 1.
// Since anchor <= count - TAIL (count - 18), blocks up to 16 MiB never overflow.
const int LZFCodec::MAX_TAGGED_BLOCK = 1 << 24;
const uint32 LZFCodec::POS_MASK = 0x00FFFFFFU;
const uint32 LZFCodec::TAG_MASK = 0xFF000000U;


template <bool USE_TAG, bool SHORT>
inline void LZFCodec::storeHash(int32* hashes, uint64 value, uint hashShift, uint tagShift, int pos)
{
    const uint64 prod = SHORT ? hash4Product(value) : hashProduct(value);

    if (USE_TAG) {
        const uint32 tag = uint32(prod >> tagShift) & TAG_MASK;
        hashes[uint32(prod >> hashShift)] = int32(tag | uint32(pos + 1));
    }
    else {
        hashes[uint32(prod >> hashShift)] = pos;
    }
}


// Look up the previous position stored for the 4-byte (SHORT) or 6-byte prefix in 'value'.
// Also returns the bucket index ('idx'), the value to write back ('storeVal'), and whether
// the stored 8-bit hash tag matches ('tagOk') so misses skip reading 'src'.
template <bool USE_TAG, bool SHORT>
inline int LZFCodec::probeHash(const int32* hashes, uint64 value, uint hashShift, uint tagShift,
                               int pos, uint32& idx, int32& storeVal, bool& tagOk)
{
    const uint64 prod = SHORT ? hash4Product(value) : hashProduct(value);
    idx = uint32(prod >> hashShift);

    if (USE_TAG) {
        const uint32 tag = uint32(prod >> tagShift) & TAG_MASK;
        const uint32 entry = uint32(hashes[idx]);
        tagOk = ((entry & TAG_MASK) == tag);
        // Empty slot is 0, so (0 & POS_MASK) - 1 yields -1 without a branch.
        storeVal = int32(tag | uint32(pos + 1));
        return int(entry & POS_MASK) - 1;
    }

    tagOk = true;
    storeVal = pos;
    return hashes[idx];
}


// FIXED_LOG != 0 specializes the common hashLog == HASH_LOG path so x86-64 uses
// immediate shifts instead of reloading %cl for variable shifts.
template <bool USE_TAG, uint FIXED_LOG>
int LZFCodec::forwardLoop(int32* hashes, int32* shortHashes, const byte* src, byte* dst,
                          int count, uint hashLog, uint shortLog)
{
    const uint hl = (FIXED_LOG != 0) ? FIXED_LOG : hashLog;
    const uint sl = (FIXED_LOG != 0) ? SHORT_HASH_LOG : shortLog;
    const int srcEnd = count - TAIL;
    const int hashSize = 1 << hl;
    const int shortSize = 1 << sl;
    const int maxDistance = (srcEnd < 4 * 262144) ? 262151 : MAX_DISTANCE;
    const uint hashShift = 64 - hl;
    const uint tagShift = 32 - hl;
    const uint shortShift = 64 - sl;
    const uint shortTagShift = 32 - sl;

    memset(hashes, USE_TAG ? 0x00 : 0xFF, size_t(hashSize) * sizeof(int32));
    memset(shortHashes, USE_TAG ? 0x00 : 0xFF, size_t(shortSize) * sizeof(int32));
    int pos = 0;
    int anchor = 0;
    int encoded = 5;
    int repeat = 0;
    int repStreak = 0;
    int misses = 0;

    while (pos < srcEnd - 6) {
        int ref = -1;
        int length = 0;
        const int startPos = pos;
        const uint64 currentWord = uint64(LittleEndian::readLong64(&src[pos]));
        uint32 h;
        bool tagOk0 = true;
        int32 store0;
        const int candidate = probeHash<USE_TAG, false>(hashes, currentWord, hashShift, tagShift, pos, h, store0, tagOk0);

        const int pos1 = startPos + 1;
        const uint64 nextWord = currentWord >> 8;
        bool isRepeat = false;
        bool matchAtPos1 = false;
        // Use the pos+1 bound for both searches to avoid recomputing it.
        const int remaining = srcEnd - startPos;
        const int maxMatch = (std::min)(remaining - 1, int(MAX_MATCH));

        // Try the repeat distance at the current and next positions before hash lookups.
        if ((repeat >= MIN_DISTANCE) && (repeat <= startPos) && KANZI_MEM_EQ4(&src[startPos], &src[startPos - repeat])) {
            if (pos - candidate >= MIN_DISTANCE)
                hashes[h] = store0;

            ref = startPos - repeat;
            isRepeat = true;
        }
        else if ((repeat >= MIN_DISTANCE) && (repeat <= pos1) && KANZI_MEM_EQ4(&src[pos1], &src[pos1 - repeat])) {
            if (pos - candidate >= MIN_DISTANCE)
                hashes[h] = store0;

            pos = pos1;
            ref = pos1 - repeat;
            isRepeat = true;
            matchAtPos1 = true;
        }
        else {
            const int candidateDistance = pos - candidate;
            const bool prefixMatch = (tagOk0 == true) && (candidate >= 0) && (candidateDistance <= maxDistance) &&
                equals6(currentWord, &src[candidate]);

            if (prefixMatch == false) {
                // Keep a matching candidate while it is too close to encode; later
                // positions may use it once its distance reaches MIN_DISTANCE.
                hashes[h] = store0;
            }
            else if (candidateDistance >= MIN_DISTANCE) {
                hashes[h] = store0;
                ref = candidate;
                length = 6 + findMatchForward<true>(src, pos + 6, ref + 6, maxMatch - 6);
            }

            // Fall back to the smaller 4-byte hash table when the 6-byte table misses.
            if (ref < 0) {
                uint32 hs;
                bool tagOkS = true;
                int32 storeS;
                const int candS = probeHash<USE_TAG, true>(shortHashes, currentWord, shortShift, shortTagShift, pos, hs, storeS, tagOkS);
                const int distS = pos - candS;
                const bool hitS = (tagOkS == true) && (candS >= 0) && (distS <= maxDistance) &&
                    KANZI_MEM_EQ4(&src[pos], &src[candS]);

                if (hitS == false) {
                    shortHashes[hs] = storeS;
                }
                else if (distS >= MIN_DISTANCE) {
                    shortHashes[hs] = storeS;

                    // A 3-byte distance token takes 4 bytes, so require at least 5 matching bytes.
                    if ((distS < 262152) || (src[pos + 4] == src[candS + 4]))
                        ref = candS;
                }
            }

            if (ref < 0) {
                // No good candidate
                pos = pos + 1 + (misses >> 5);
                misses++;
                continue;
            }
        }

        if (length == 0)
            length = findMatch(src, pos, ref, maxMatch);

        // If startPos also has a valid hash candidate, prefer it when it yields a longer match.
        if (matchAtPos1 == true) {
            const int candidateDistance = startPos - candidate;

            if ((tagOk0 == true) && (candidate >= 0) && (candidateDistance >= MIN_DISTANCE) && (candidateDistance <= maxDistance) &&
                KANZI_MEM_EQ4(&src[startPos + length - 3], &src[candidate + length - 3]) &&
                equals6(currentWord, &src[candidate])) {
                const int length0 = 6 + findMatchForward<true>(src, startPos + 6, candidate + 6, maxMatch - 6);

                if (length0 > length + 1) {
                    pos = startPos;
                    ref = candidate;
                    length = length0;
                    isRepeat = false;
                    matchAtPos1 = false;
                }
            }
        }

        // Probe the next position (6-byte table first, then 4-byte table) and prefer
        // a competing match that justifies any extra distance or literal-header bytes.
        if (length < remaining) {
            uint32 h1;
            bool tagOk1 = true;
            int32 store1;
            const int candidate1 = probeHash<USE_TAG, false>(hashes, nextWord, hashShift, tagShift, pos1, h1, store1, tagOk1);
            const int candidateDistance1 = pos1 - candidate1;

            // Hash entries always refer to previously scanned positions.
            const bool prefixMatch1 = (tagOk1 == true) && (candidate1 >= 0) && (candidateDistance1 <= maxDistance) &&
                equals6(nextWord, &src[candidate1]);
            int bestC1 = -1;

            if (candidateDistance1 >= MIN_DISTANCE) {
                hashes[h1] = store1;

                // Test the last four bytes before extending a competing match.
                if ((prefixMatch1 == true) &&
                    KANZI_MEM_EQ4(&src[pos1 + length - 3], &src[candidate1 + length - 3]))
                    bestC1 = candidate1;
            }
            else if (prefixMatch1 == false) {
                // Keep a matching candidate while it is too close to encode;
                // later positions may use it once its distance reaches MIN_DISTANCE.
                hashes[h1] = store1;
            }

            if (bestC1 < 0) {
                uint32 hs1;
                bool tagOkS1 = true;
                int32 storeS1;
                const int candS1 = probeHash<USE_TAG, true>(shortHashes, nextWord, shortShift, shortTagShift, pos1, hs1, storeS1, tagOkS1);
                const int distS1 = pos1 - candS1;
                const bool hitS1 = (tagOkS1 == true) && (candS1 >= 0) && (distS1 <= maxDistance) &&
                    KANZI_MEM_EQ4(&src[pos1], &src[candS1]);

                if (distS1 >= MIN_DISTANCE) {
                    shortHashes[hs1] = storeS1;

                    if ((hitS1 == true) &&
                        KANZI_MEM_EQ4(&src[pos1 + length - 3], &src[candS1 + length - 3]))
                        bestC1 = candS1;
                }
                else if (hitS1 == false) {
                    shortHashes[hs1] = storeS1;
                }
            }

            if (bestC1 >= 0) {
                const int length1 = findMatch(src, pos1, bestC1, maxMatch);
                bool take1 = (length1 > length + 3);

                if (take1 == false) {
                    const uint32 v0 = uint32((pos - ref) - MIN_DISTANCE);
                    const int w0 = (isRepeat == true) ? 0 : ((v0 < 1024) ? 1 : ((v0 < 262144) ? 2 : 3));
                    const int d1 = pos1 - bestC1;
                    const uint32 v1 = uint32(d1 - MIN_DISTANCE);
                    const int w1 = (d1 == repeat) ? 0 : ((v1 < 1024) ? 1 : ((v1 < 262144) ? 2 : 3));
                    const int penalty = (w1 > w0 ? w1 - w0 : 0) + int((pos == anchor) && !matchAtPos1);
                    take1 = (length1 > length + penalty);
                }

                if (take1 == true) {
                    pos = pos1;
                    ref = bestC1;
                    length = length1;
                }
            }
        }

        while ((pos > anchor) && (ref > 0) && (src[pos - 1] == src[ref - 1]) && (length < MAX_MATCH)) {
            pos--;
            ref--;
            length++;
        }

        const int literals = pos - anchor;

        // Token bits    Meaning
        // 000LLLLL      For tokens 0x00..0x1E, literal count = LLLLL + 1 (1..31 bytes).
        //               Token 0x1F is followed by an encoded length N for 32 + N literals.
        // 0010MMMM      Repeat-distance match.
        // 0011MMMM      1 literal byte followed immediately by a repeat-distance match.
        // FFDDMMMM      Explicit-distance match (FF=01,10,11); FF selects
        //               1-3 distance bytes and DD holds the low two bits of (distance - 8).
        // For either match type, MMMM=0..14 means length 4..18; MMMM=15
        // adds an extension for (length - 19).
        const int lenExtra = length - MIN_MATCH;
        const int lenNibble = (lenExtra < 15) ? lenExtra : 15;
        const int distance = pos - ref;

        if ((literals == 1) && (distance == repeat)) {
            // Fused 1-literal + repeat match token 0011MMMM.
            dst[encoded++] = byte(0x30 | lenNibble);
            dst[encoded++] = src[anchor];
            repStreak++;
        }
        else {
            if (literals > 0) {
                if (literals <= 16) {
                    dst[encoded] = byte(literals - 1);
                    KANZI_MEM_CP16(&dst[encoded + 1], &src[anchor]);
                    encoded += literals + 1;
                }
                else {
                    if (literals < 32) {
                        dst[encoded++] = byte(literals - 1);
                    }
                    else {
                        if (KANZI_UNLIKELY(literals >= (1 << 24)))
                            return 0;

                        dst[encoded++] = byte(0x1F);
                        encoded += writeLength(&dst[encoded], literals - 32);
                    }

                    for (int i = 0; i < literals; i += 16)
                        KANZI_MEM_CP16(&dst[encoded + i], &src[anchor + i]);

                    encoded += literals;
                }
            }

            if (distance == repeat) {
                // Repeat match token 0010MMMM: reuse the last match distance.
                // The fixed prefix is a type marker, not encoded distance bits.
                dst[encoded++] = byte(0x20 | lenNibble);
                repStreak++;
            }
            else {
                // Pack (distance - 8): low two bits in DD, remaining bits in
                // 1/2/3 little-endian bytes. One byte covers distances 8..1031;
                // two cover 1032..262151; larger distances use three bytes.
                const uint32 value = uint32(distance - MIN_DISTANCE);
                const int width = (value < 1024) ? 1 : ((value < 262144) ? 2 : 3);
                const uint32 packed = ((value >> 2) << 8) | uint32((width << 6) | ((value & 3) << 4) | lenNibble);
                LittleEndian::writeInt32(&dst[encoded], int32(packed));
                encoded += width + 1;
                repeat = distance;
                repStreak = 0;
            }
        }

        encoded += (lenNibble == 15) ? writeLength(&dst[encoded], lenExtra - 15) : 0;
        anchor = pos + length;

        if (repStreak <= 2) {
            const uint64 startWord = uint64(LittleEndian::readLong64(&src[pos + 2]));
            storeHash<USE_TAG, false>(hashes, startWord, hashShift, tagShift, pos + 2);
            storeHash<USE_TAG, true>(shortHashes, startWord, shortShift, shortTagShift, pos + 2);

            if (length >= 6) {
                storeHash<USE_TAG, false>(hashes, startWord >> 8, hashShift, tagShift, pos + 3);
                storeHash<USE_TAG, false>(hashes, startWord >> 16, hashShift, tagShift, pos + 4);
            }

            if (length > 24) {
                const int step = 6 + (length >> 4);

                for (int p = pos + 6; p < anchor - 4; p += step) {
                    const uint64 w = uint64(LittleEndian::readLong64(&src[p]));
                    storeHash<USE_TAG, false>(hashes, w, hashShift, tagShift, p);
                    storeHash<USE_TAG, true>(shortHashes, w, shortShift, shortTagShift, p);
                }
            }

            const uint64 tailWord = uint64(LittleEndian::readLong64(&src[anchor - 4]));
            storeHash<USE_TAG, false>(hashes, tailWord, hashShift, tagShift, anchor - 4);
            storeHash<USE_TAG, false>(hashes, tailWord >> 8, hashShift, tagShift, anchor - 3);
            storeHash<USE_TAG, false>(hashes, tailWord >> 16, hashShift, tagShift, anchor - 2);
            const uint64 w1 = uint64(LittleEndian::readLong64(&src[anchor - 1]));
            storeHash<USE_TAG, false>(hashes, w1, hashShift, tagShift, anchor - 1);
            storeHash<USE_TAG, true>(shortHashes, tailWord >> 16, shortShift, shortTagShift, anchor - 2);
            storeHash<USE_TAG, true>(shortHashes, w1, shortShift, shortTagShift, anchor - 1);
        }
        else if (length > 24) {
            const int step = 6 + (length >> 4);

            for (int p = pos + 2; p < anchor; p += step)
                storeHash<USE_TAG, false>(hashes, uint64(LittleEndian::readLong64(&src[p])), hashShift, tagShift, p);
        }

        pos = anchor;
        misses = 0;
    }

    const int literals = count - anchor;

    if (literals < 32) {
        dst[encoded++] = byte(literals - 1);
    }
    else {
        if (KANZI_UNLIKELY(literals >= (1 << 24)))
            return 0;

        dst[encoded++] = byte(0x1F);
        encoded += writeLength(&dst[encoded], literals - 32);
    }

    memcpy(&dst[encoded], &src[anchor], size_t(literals));
    encoded += literals;

    if (encoded > count - count / 100)
        return 0;

    LittleEndian::writeInt32(dst, count);
    dst[4] = byte(0x20 | ((MIN_MATCH - 2) << 1) | (maxDistance == MAX_DISTANCE ? 1 : 0));
    return encoded;
}


bool LZFCodec::forward(SliceArray<byte>& input, SliceArray<byte>& output, int count)
{
    if (count == 0)
        return true;

    if (!SliceArray<byte>::isValid(input))
        throw invalid_argument("LZF codec: Invalid input block");

    if (!SliceArray<byte>::isValid(output))
        throw invalid_argument("LZF codec: Invalid output block");

    // If too small, skip
    if (count < MIN_BLOCK_LENGTH)
        return false;

    if (count > input._length - input._index)
        return false;

    if (output._length - output._index < getMaxEncodedLength(count))
        return false;

    const byte* src = &input._array[input._index];
    byte* dst = &output._array[output._index];
    uint hashLog = HASH_LOG;
    uint shortLog = SHORT_HASH_LOG;

    if (count <= 2048) {
        hashLog = 12;
        shortLog = 11;
    }
    else if (count <= 16384) {
        hashLog = 15;
        shortLog = 13;
    }
    else if (count <= 131072) {
        hashLog = 17;
        shortLog = 14;
    }

    const int hashSize = 1 << hashLog;

    if (_hashSize < hashSize) {
        int32* hashes = new int32[hashSize];
        delete[] _hashes;
        _hashes = hashes;
        _hashSize = hashSize;
    }

    const int shortSize = 1 << shortLog;

    if (_shortHashSize < shortSize) {
        int32* shortHashes = new int32[shortSize];
        delete[] _shortHashes;
        _shortHashes = shortHashes;
        _shortHashSize = shortSize;
    }

    // count > MAX_TAGGED_BLOCK (> 16 MiB) always uses hashLog == HASH_LOG.
    const int encoded = (count <= MAX_TAGGED_BLOCK)
        ? ((hashLog == HASH_LOG)
            ? forwardLoop<true, HASH_LOG>(_hashes, _shortHashes, src, dst, count, hashLog, shortLog)
            : forwardLoop<true, 0>(_hashes, _shortHashes, src, dst, count, hashLog, shortLog))
        : forwardLoop<false, HASH_LOG>(_hashes, _shortHashes, src, dst, count, hashLog, shortLog);

    if (encoded == 0)
        return false;

    input._index += count;
    output._index += encoded;
    return true;
}

template <bool FUSED_REP1>
bool LZFCodec::inverseLoop(const byte* src, int count, byte* dst, int size,
                           int minMatch, int maxDistance)
{
    const int matchBase = FUSED_REP1 ? 0x20 : 0x30;
    const int extLitTok = FUSED_REP1 ? 0x1F : 0x2F;
    const int extLitBase = FUSED_REP1 ? 32 : 48;
    const byte* ip = &src[5];
    const byte* const iend = &src[count];
    byte* op = dst;
    byte* const oend = &dst[size];
    byte* const oLimit = &oend[-TAIL];
    byte* const oSafe64 = (size >= 64) ? &oend[-64] : dst;
    int repeat = 0;

    while (ip < iend) {
        int token = int(*ip++);

        if (token >= matchBase) {
        do_match:
            // Match token
            int distance = repeat;
            const int width = token >> 6;

            if (width != 0) {
                if (KANZI_UNLIKELY(width > iend - ip))
                    return false;

                const uint32 value = uint32(LittleEndian::readInt32(ip)) & (0xFFFFFFFFU >> ((4 - width) << 3));
                const uint32 lowDistance = uint32((token >> 4) & 3);
                distance = int((value << 2) | lowDistance) + MIN_DISTANCE;
                ip = &ip[width];
            }
            else if (FUSED_REP1) {
                // 0x20..0x2F: repeat only; 0x30..0x3F: 1 literal byte + repeat.
                const int lit1 = (token >> 4) & 1;

                if (KANZI_UNLIKELY((lit1 > iend - ip) || (lit1 > oLimit - op)))
                    return false;

                *op = *ip;
                op = &op[lit1];
                ip = &ip[lit1];
            }

            int length = token & 15;

            if (KANZI_UNLIKELY((distance < MIN_DISTANCE) || (distance > maxDistance) || (distance > op - dst)))
                return false;

            if (length == 15) {
                // MMMM=15 extends from length 15 + minMatch.
                int extra;
                int idx = 0;

                if (!readLength(ip, idx, int(iend - ip), extra))
                    return false;

                ip = &ip[idx];
                length += extra;
            }

            length += minMatch;

            if (KANZI_UNLIKELY(length > oLimit - op))
                return false;

            const byte* ref = &op[-distance];
            repeat = distance;

            // For matches up to 20 bytes, a fixed 20-byte copy is safe
            // when the mandatory literal tail still fits.
            if (length <= 20) {
                if (distance >= 16) {
                    KANZI_MEM_CP16(op, ref);
                    memcpy(&op[16], &ref[16], 4);
                }
                else {
                    KANZI_MEM_CP8(op, ref);
                    KANZI_MEM_CP8(&op[8], &ref[8]);
                    memcpy(&op[16], &ref[16], 4);
                }

                op = &op[length];
                continue;
            }

            byte* const end = &op[length];

            if (distance >= 16) {
                if (end <= oSafe64) {
                    do {
                        KANZI_MEM_CP16(op, ref);
                        KANZI_MEM_CP16(&op[16], &ref[16]);
                        KANZI_MEM_CP16(&op[32], &ref[32]);
                        KANZI_MEM_CP16(&op[48], &ref[48]);
                        op = &op[64];
                        ref = &ref[64];
                    } while (op < end);
                }
                else {
                    do {
                        KANZI_MEM_CP16(op, ref);
                        op = &op[16];
                        ref = &ref[16];
                    } while (op < end);
                }
            }
            else {
                do {
                    KANZI_MEM_CP8(op, ref);
                    op = &op[8];
                    ref = &ref[8];
                } while (op < end);
            }

            op = end;
        }
        else {
            // Standalone literal tokens encode lengths 1..(extLitBase - 1);
            // extLitTok extends from extLitBase.
            int literals = token + 1;

            if ((token < 16) && (oend - op >= 16 + TAIL) && (iend - ip >= 16 + TAIL)) {
                KANZI_MEM_CP16(op, ip);
                op = &op[literals];
                ip = &ip[literals];
                // A literal run is normally followed immediately by a match token; skip loop re-dispatch.
                token = int(*ip++);

                if (KANZI_LIKELY(token >= matchBase))
                    goto do_match;

                literals = token + 1;
                goto lit_cont;
            }

        lit_cont:
            if (token == extLitTok) {
                int extra;
                int idx = 0;

                if (!readLength(ip, idx, int(iend - ip), extra))
                    return false;

                ip = &ip[idx];
                literals = extLitBase + extra;
            }

            if (literals == iend - ip) {
                if (KANZI_UNLIKELY((literals < TAIL) || (literals != oend - op)))
                    return false;

                memcpy(op, ip, size_t(literals));
                return true;
            }

            if (KANZI_UNLIKELY((oend - op - literals < TAIL) || (iend - ip - literals < TAIL)))
                return false;

            // Emit literals (64-byte unrolled loop when both buffers have safe headroom).
            const int64 inRem = iend - ip;

            if ((literals <= oSafe64 - op) && (inRem >= 64) && (literals <= inRem - 64)) {
                int i = 0;

                do {
                    KANZI_MEM_CP16(&op[i], &ip[i]);
                    KANZI_MEM_CP16(&op[i + 16], &ip[i + 16]);
                    KANZI_MEM_CP16(&op[i + 32], &ip[i + 32]);
                    KANZI_MEM_CP16(&op[i + 48], &ip[i + 48]);
                    i += 64;
                } while (i < literals);
            }
            else {
                int i = 0;

                do {
                    KANZI_MEM_CP16(&op[i], &ip[i]);
                    i += 16;
                } while (i < literals);
            }

            op = &op[literals];
            ip = &ip[literals];

            if (ip < iend) {
                token = int(*ip++);

                if (KANZI_LIKELY(token >= matchBase))
                    goto do_match;

                literals = token + 1;
                goto lit_cont;
            }
        }
    }

    return false;
}

bool LZFCodec::inverse(SliceArray<byte>& input, SliceArray<byte>& output, int count)
{
    if (count == 0)
        return true;

    if (!SliceArray<byte>::isValid(input) || !SliceArray<byte>::isValid(output) ||
        (count < 6) || (input._array == output._array) ||
        (count > input._length - input._index - 4) || (output._length - output._index < 15))
        return false;

    const byte* src = &input._array[input._index];
    byte* dst = &output._array[output._index];
    const int size = LittleEndian::readInt32(src);

    if ((size < 24) || (size > output._length - output._index - 15))
        return false;

    const int flags = int(src[4]);

    if ((flags & 0xC0) != 0)
        return false;

    const int minMatch = ((flags >> 1) & 15) + 2;
    const int maxDistance = (flags & 1) ? MAX_DISTANCE : 262151;
    const bool ok = ((flags & 0x20) != 0)
        ? inverseLoop<true>(src, count, dst, size, minMatch, maxDistance)
        : inverseLoop<false>(src, count, dst, size, minMatch, maxDistance);

    if (ok == false)
        return false;

    input._index += count;
    output._index += size;
    return true;
}


const uint LZPXCodec::HASH_LOG = 18;
const uint LZPXCodec::HASH_SHIFT = 14;
const int LZPXCodec::CHUNK_SIZE = 4194304;
const int LZPXCodec::MIN_CHUNK_SIZE = 33;
const int LZPXCodec::MIN_MATCH = 2;
const int LZPXCodec::MIN_ABSENT_CODES = 16;

// Keep the two newest bytes and the high nibbles of the two older bytes.
// This lets predictions resume sooner after changes in numeric fields.
static const uint32 LZPX_NUMERIC_MASK = 0xFFFFF0F0u;

// Sample adjacent lines to decide whether to mask the hash context.
// Prefer masking when digits account for most changes and exact repeats are rare.
static bool maskNumericLog(const kanzi::byte* data, int size)
{
    // Center one window in each sixteenth of the block (64 KiB total at most).
    const int width = min(4096, size / 16);

    if (width < 256)
        return false;

    int changes = 0, numeric = 0;
    int pairs = 0, duplicates = 0, digits = 0, printable = 0;

    for (int i = 0; i < 16; i++) {
        const int start = int(((2 * i + 1) * int64(size) / 16 - width) / 2);
        int prev = -1, line = -1;

        for (int j = start; j < start + width; j++) {
            const uint c = uint(data[j]);
            digits += (c - '0' < 10u);
            printable += (c - 32 < 95u) || (c == '\t') || (c == '\n') || (c == '\r');

            if (c != '\n')
                continue;

            // Compare only complete, adjacent nonempty lines within this window.
            if ((prev >= 0) && (line > prev + 1) && (j > line)) {
                pairs++;

                if (line - prev - 1 == j - line) {
                    const int before = changes;

                    for (int k = 0; k < j - line; k++) {
                        const uint a = uint(data[prev + k]);
                        const uint b = uint(data[line + k]);

                        if (a == b)
                            continue;

                        changes++;
                        numeric += (a - '0' < 10u) && (b - '0' < 10u);
                    }

                    duplicates += (changes == before);
                }
            }

            prev = line;
            line = j + 1;
        }
    }

    // Favor the full context for repeated records. Mask only digit-rich text
    // where fewer than 10% of pairs repeat and at least 80% of changes are digit substitutions.
    const int total = width * 16;
    return (printable * 100 >= total * 95) && (digits * 5 >= total) &&
           (pairs >= 32) && (duplicates * 10 < pairs) &&
           (changes >= 128) && (numeric * 5 >= changes * 4);
}

// Header bits 0-3 store minMatch-2 (lengths 2-17). Bits 4-5 are reserved.
// Bit 6 selects the numeric mask and bit 7 selects stride 8.
// Each chunk starts with a 256-bit literal bitmap (least significant bit first).
// Absent bytes are split into:
// - codes[0]: end-of-chunk marker
// - codes[1..nbCodes-3]: 1-byte short matches [minMatch .. maxShort]
// - codes[nbCodes-2]: matches [maxShort+1 .. maxShort+256] followed by 1 byte offset (0..255)
// - codes[nbCodes-1]: matches >= maxShort+257 followed by unsigned LEB128 (7 bits/byte, 0x80=more)
// The predictor table spans all chunks.
bool LZPXCodec::forward(SliceArray<kanzi::byte>& input, SliceArray<kanzi::byte>& output, int count)
{
    if (count == 0)
        return true;

    if (!SliceArray<kanzi::byte>::isValid(input))
        throw invalid_argument("LZPX codec: Invalid input block");

    if (!SliceArray<kanzi::byte>::isValid(output))
        throw invalid_argument("LZPX codec: Invalid output block");

    if ((count < 4) || (count > input._length - input._index) ||
        (count > output._length - output._index) || (input._array == output._array))
        return false;

    if (_hashes64 == nullptr)
        _hashes64 = new uint64[1 << HASH_LOG];

    memset(_hashes64, 0, sizeof(uint64) * (1 << HASH_LOG));
    const kanzi::byte* src = &input._array[input._index];
    kanzi::byte* dst = &output._array[output._index];
    int srcIdx = 0;
    int dstIdx = 0;

    const bool masked = maskNumericLog(src, count);
    const uint32 mask = masked ? LZPX_NUMERIC_MASK : 0xFFFFFFFFu;
    dst[dstIdx++] = kanzi::byte((masked ? 0x40 : 0) | ((MIN_MATCH - 2) & 0x0F) | ((_hashStride == 8) ? 0x80 : 0));

    uint64* const hashes = _hashes64;
    const int stride = _hashStride;

    // Chunks need their own token alphabet: absent byte values encode the
    // end marker, short match lengths, and the extended-length prefix.
    // Limit chunks to CHUNK_SIZE and adapt the alphabet cap for long chunks.
    while (srcIdx < count) {
        if (count - dstIdx < MIN_CHUNK_SIZE)
            return false;

        int size = min(count - srcIdx, CHUNK_SIZE);
        uint64 seen[4] = { 0, 0, 0, 0 };
        int alphabet = 0;

        for (int i = 0; i < size; i++) {
            const uint val = uint(src[srcIdx + i]);
            const uint64 bit = uint64(1) << (val & 63);
            uint64& word = seen[val >> 6];

            if ((word & bit) != 0)
                continue;

            const int maxAlphabet = (i < 4096) ? (256 - MIN_ABSENT_CODES) : 216;

            if (alphabet >= maxAlphabet) {
                size = i;
                break;
            }

            word |= bit;
            alphabet++;
        }

        kanzi::byte codes[256];
        int nbCodes = 0;

        // Mark present bytes as literals; absent bytes become end and match codes.
        for (int k = 0; k < 4; k++) {
            LittleEndian::writeLong64(&dst[dstIdx + (k << 3)], int64(seen[k]));
            uint64 absent = ~seen[k];

            while (absent != 0) {
                codes[nbCodes++] = kanzi::byte((k << 6) | Global::trailingZeros(absent));
                absent &= absent - 1;
            }
        }

        dstIdx += 32;
        const int end = srcIdx + size;

        // Reserve 3 control codes (EOB, 1-byte long offset, LEB128 long offset),
        // leaving nbCodes - 3 absent bytes for 1-byte short lengths [MIN_MATCH .. maxShort].
        const int maxShort = MIN_MATCH + nbCodes - 4;

        if (srcIdx == 0) {
            // The first four bytes have no preceding context, so emit them as literals.
            if (count - dstIdx < 4)
                return false;

            memcpy(&dst[dstIdx], &src[srcIdx], 4);
            dstIdx += 4;
            srcIdx += 4;
        }

        // Main loop
        while (srcIdx < end) {
            int length = 0;
            const uint32 h = hash(uint32(LittleEndian::readInt32(&src[srcIdx - 4])) & mask, HASH_SHIFT);
            const uint64 entry = hashes[h];
            const int ref = int(entry >> 16);
            const uint16 tag = (srcIdx + 2 <= count) ? uint16(LittleEndian::readInt16(&src[srcIdx])) : 0;

            if ((ref != 0) && (end - srcIdx >= MIN_MATCH) && (uint16(entry) == tag)) {
                const int limit = end - srcIdx;
                length = findMatch(src, srcIdx, ref, limit);

                if ((stride == 8) && (length >= MIN_MATCH) && (srcIdx + length + 1 < end)) {
                    const uint32 h2 = hash(uint32(LittleEndian::readInt32(&src[srcIdx - 3])) & mask, HASH_SHIFT);
                    const uint64 entry2 = hashes[h2];
                    const int ref2 = int(entry2 >> 16);

                    if ((ref2 != 0) && (uint16(entry2) == uint16(LittleEndian::readInt16(&src[srcIdx + 1])))) {
                        const int limit2 = end - srcIdx - 1;
                        const int length2 = findMatch(src, srcIdx + 1, ref2, limit2);

                        if (length2 > length)
                            length = 0;
                    }
                }
            }

            if (dstIdx >= count)
                return false;

            hashes[h] = (uint64(srcIdx) << 16) | tag;

            if (length < MIN_MATCH) {
                dst[dstIdx++] = src[srcIdx];
                srcIdx++;
            }
            else {
                if (length <= maxShort) {
                    dst[dstIdx++] = codes[length - MIN_MATCH + 1];
                }
                else {
                    int rem = length - (maxShort + 1);

                    if (rem < 256) {
                        // Medium match [maxShort+1 .. maxShort+256]: prefix code + 1 byte (0..255).
                        dst[dstIdx++] = codes[nbCodes - 2];

                        if (dstIdx >= count)
                            return false;

                        dst[dstIdx++] = kanzi::byte(rem);
                    }
                    else {
                        // Long match >= maxShort+257: prefix code + LEB128 of (length - maxShort - 257).
                        // Write 7 bits per byte (LSB first); set bit 7 (0x80) on all but the last byte.
                        dst[dstIdx++] = codes[nbCodes - 1];
                        rem -= 256;

                        while (rem >= 128) {
                            if (dstIdx >= count)
                                return false;

                            dst[dstIdx++] = kanzi::byte((rem & 0x7F) | 0x80);
                            rem >>= 7;
                        }

                        if (dstIdx >= count)
                            return false;

                        dst[dstIdx++] = kanzi::byte(rem);
                    }
                }

                const int next = srcIdx + length;

                // Sample hash positions at a fixed stride within this match.
                for (int hashPos = srcIdx + stride; hashPos < next; hashPos += stride) {
                    const uint16 t = (hashPos + 2 <= count) ? uint16(LittleEndian::readInt16(&src[hashPos])) : 0;
                    hashes[hash(uint32(LittleEndian::readInt32(&src[hashPos - 4])) & mask, HASH_SHIFT)] = (uint64(hashPos) << 16) | t;
                }

                srcIdx = next;
            }
        }

        if (dstIdx >= count)
            return false;

        dst[dstIdx++] = codes[0];
    }

    if (dstIdx > count - count / 100)
        return false;

    input._index += count;
    output._index += dstIdx;
    return true;
}


bool LZPXCodec::inverse(SliceArray<kanzi::byte>& input, SliceArray<kanzi::byte>& output, int count)
{
    if (count == 0)
        return true;

    if (!SliceArray<kanzi::byte>::isValid(input))
        throw invalid_argument("LZPX codec: Invalid input block");

    if (!SliceArray<kanzi::byte>::isValid(output))
        throw invalid_argument("LZPX codec: Invalid output block");

    if ((count < MIN_CHUNK_SIZE + 1) || (count > input._length - input._index) || (input._array == output._array))
        return false;

    if (_hashes == nullptr)
        _hashes = new int32[1 << HASH_LOG];

    memset(_hashes, 0, sizeof(int32) * (1 << HASH_LOG));
    const kanzi::byte* src = &input._array[input._index];
    kanzi::byte* dst = &output._array[output._index];
    const int dstEnd = output._length - output._index;
    int srcIdx = 0;
    int dstIdx = 0;

    // Older streams have bit 6 clear and use the full four-byte context.
    const uint header = uint(src[srcIdx++]);
    const uint32 mask = (header & 0x40) ? LZPX_NUMERIC_MASK : 0xFFFFFFFFu;
    const int stride = ((header & 0x80) != 0) ? 8 : 1;
    _hashStride = stride;
    const int minMatch = int(header & 0x0F) + 2;
    int32* const hashes = _hashes;

    // The first four output bytes seed the hash context. Validate them
    // against the first chunk alphabet before entering the chunk loop.
    const int firstChunk = srcIdx;

    if (count - firstChunk < 32 + 4)
        return false;

    const int firstTokens = firstChunk + 32;

    for (int i = 0; i < 4; i++) {
        const uint val = uint(src[firstTokens + i]);

        if ((uint(src[firstChunk + (val >> 3)]) & (1 << (val & 7))) == 0)
            return false;
    }

    // Maintain the 4-byte hash context in a register (little-endian order)
    // to avoid store-to-load forwarding stalls on dst[dstIdx - 4].
    uint32 ctx = 0;

    while (srcIdx < count) {
        if (count - srcIdx < MIN_CHUNK_SIZE)
            return false;

        int lengths[256];

        for (int i = 0; i < 256; i++)
            lengths[i] = -1;

        int nbCodes = 0;
        int firstCode = 0;

        // Extract absent bytes (0 bits in the 256-bit bitmap) in ascending order.
        // Assign consecutive match lengths starting at (minMatch - 1) so that:
        // - 0th code (overwritten to 0 below) = EOB
        // - next codes = short matches [minMatch .. maxShort]
        // - second-to-last code = maxShort + 1 (base for 1-byte offset 0..255)
        // - last code = maxShort + 2 (marker for base maxShort + 257 + LEB128)
        for (int k = 0; k < 4; k++) {
            uint64 absent = ~uint64(LittleEndian::readLong64(&src[srcIdx + (k << 3)]));

            while (absent != 0) {
                const int code = (k << 6) | Global::trailingZeros(absent);
                lengths[code] = minMatch + nbCodes - 1;

                if (nbCodes == 0)
                    firstCode = code;

                nbCodes++;
                absent &= absent - 1;
            }
        }

        // Need EOB, at least 1 short length, and both extended-length codes.
        if (nbCodes < 4)
            return false;

        lengths[firstCode] = 0;
        const int maxShort = minMatch + nbCodes - 4;
        srcIdx += 32;
        const int blockStart = dstIdx;
        bool endBlock = false;

        // Main loop
        while (srcIdx < count) {
            const kanzi::byte val = src[srcIdx++];
            int length = lengths[uint(val)];

            if (length == 0) {
                endBlock = true;
                break;
            }

            if (length < 0) {
                if ((dstIdx >= dstEnd) || (dstIdx - blockStart >= CHUNK_SIZE))
                    return false;

                if (dstIdx >= 4)
                    hashes[hash(ctx & mask, HASH_SHIFT)] = dstIdx;

                dst[dstIdx++] = val;
                ctx = (ctx >> 8) | (uint32(val) << 24);
                continue;
            }

            // Decode lengths longer than maxShort:
            // - length == maxShort + 1: read 1 unsigned byte offset (adds 0..255).
            // - length == maxShort + 2: base is maxShort + 257, plus 7-bit LEB128 varint
            //   (at most 4 varint bytes, since CHUNK_SIZE < 2^28).
            if (length > maxShort) {
                if (length == maxShort + 1) {
                    if (srcIdx >= count)
                        return false;

                    length += int(src[srcIdx++]);

                    if (length > CHUNK_SIZE)
                        return false;
                }
                else {
                    length = maxShort + 1 + 256;
                    uint32 shift = 0;
                    int b;

                    do {
                        if ((srcIdx >= count) || (shift > 21))
                            return false;

                        b = int(src[srcIdx++]);
                        length += int(uint32(b & 0x7F) << shift);

                        if (length > CHUNK_SIZE)
                            return false;

                        shift += 7;
                    } while (b >= 128);
                }
            }

            const uint32 h = hash(ctx & mask, HASH_SHIFT);
            const int ref = hashes[h];

            if ((ref == 0) || (ref >= dstIdx))
                return false;

            if ((length > dstEnd - dstIdx) || (length > CHUNK_SIZE - (dstIdx - blockStart)))
                return false;

            hashes[h] = dstIdx;
            const int dist = dstIdx - ref;
            const int next = dstIdx + length;

            // Fast 8-byte sloppy copy for non-overlapping matches with tail slack;
            // byte loop otherwise (avoid vectorizing short-match/overlap copies).
            if ((dist >= 8) && (next + 7 <= dstEnd)) {
                int n = 0;

                do {
                    memcpy(&dst[dstIdx + n], &dst[ref + n], 8);
                    n += 8;
                } while (n < length);
            }
            else {
#if defined(__clang__)
                #pragma clang loop vectorize(disable) unroll(disable)
#endif
                for (int n = 0; n < length; n++)
                    dst[dstIdx + n] = dst[ref + n];
            }

            // Update sampled hash entries and advance rolling ctx. When dist >= length,
            // read from the source ref rather than dst to avoid store-to-load stalls.
            if (stride > 1) {
                for (int p = dstIdx + stride; p < next; p += stride)
                    hashes[hash(uint32(LittleEndian::readInt32(&dst[p - 4])) & mask, HASH_SHIFT)] = p;

                if (dist >= length) {
                    if (length >= 4)
                        ctx = uint32(LittleEndian::readInt32(&dst[ref + length - 4]));
                    else if (length == 2)
                        ctx = (ctx >> 16) | (uint32(uint16(LittleEndian::readInt16(&dst[ref]))) << 16);
                    else if (length == 3)
                        ctx = (ctx >> 24) | (uint32(LittleEndian::readInt32(&dst[ref])) << 8);
                    else
                        ctx = uint32(LittleEndian::readInt32(&dst[next - 4]));
                }
                else {
                    ctx = uint32(LittleEndian::readInt32(&dst[next - 4]));
                }
            }
            else {
                // hashes[h] for dstIdx was already updated above; advance n from 0 to
                // feed ctx before overwriting dstIdx + n for n >= 1.
                if (dist >= length) {
                    for (int n = 0; n < length; n++) {
                        hashes[hash(ctx & mask, HASH_SHIFT)] = dstIdx + n;
                        ctx = (ctx >> 8) | (uint32(dst[ref + n]) << 24);
                    }
                }
                else {
                    for (int p = dstIdx + 1; p < next; p++)
                        hashes[hash(uint32(LittleEndian::readInt32(&dst[p - 4])) & mask, HASH_SHIFT)] = p;

                    ctx = uint32(LittleEndian::readInt32(&dst[next - 4]));
                }
            }

            dstIdx = next;
        }

        if ((endBlock == false) || (dstIdx == blockStart))
            return false;
    }

    input._index += count;
    output._index += dstIdx;
    return true;
}
