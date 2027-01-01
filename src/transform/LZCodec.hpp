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

#pragma once
#ifndef knz_LZCodec
#define knz_LZCodec

#include <climits>
#include "../Context.hpp"
#include "../Global.hpp"
#include "../Transform.hpp"
#include "../Memory.hpp"

namespace kanzi {

    // Fast Lempel Ziv 77 implementation
    class LZCodec FINAL : public Transform<byte> {

    public:
        LZCodec();

        LZCodec(Context& ctx);

        ~LZCodec() { delete _delegate; }

        bool forward(SliceArray<byte>& src, SliceArray<byte>& dst, int length);
        bool inverse(SliceArray<byte>& src, SliceArray<byte>& dst, int length);

        // Required encoding output buffer size
        int getMaxEncodedLength(int srcLen) const
        {
            return _delegate->getMaxEncodedLength(srcLen);
        }

    private:
        Transform<byte>* _delegate;
    };

    // Simple byte oriented LZ77 implementation.
    // Meant to be used before entropy stage
    template <bool T>
    class LZXCodec FINAL : public Transform<byte> {
    public:
        LZXCodec()
        {
            _hashes = nullptr;
            _hashSize = 0;
            _tkBuf = nullptr;
            _mLenBuf = nullptr;
            _mBuf = nullptr;
            _litLenBuf = nullptr;
            _bufferSize = 0;
            _pCtx = nullptr;
        }

        LZXCodec(Context& ctx) :
            _pCtx(&ctx)
        {
            _hashes = nullptr;
            _hashSize = 0;
            _tkBuf = nullptr;
            _mLenBuf = nullptr;
            _mBuf = nullptr;
            _litLenBuf = nullptr;
            _bufferSize = 0;
        }

        ~LZXCodec()
        {
            _bufferSize = 0;
            _hashSize = 0;
            if (_hashes != nullptr) delete[] _hashes;
            if (_mLenBuf != nullptr) delete[] _mLenBuf;
            if (_mBuf != nullptr) delete[] _mBuf;
            if (_tkBuf != nullptr) delete[] _tkBuf;
            if (_litLenBuf != nullptr) delete[] _litLenBuf;
        }

        bool forward(SliceArray<byte>& src, SliceArray<byte>& dst, int length);
        bool inverse(SliceArray<byte>& src, SliceArray<byte>& dst, int length);

        // Required encoding output buffer size
        int getMaxEncodedLength(int srcLen) const
        {
            // readLength() may read two bytes past the encoded block
            return ((srcLen <= 1024) ? srcLen + 16 : srcLen + (srcLen / 64)) + 4;
        }

    private:
        static const uint HASH_LOG;
        static const uint HASH_LSHIFT;
        static const uint HASH_RSHIFT;
        static const int MAX_DISTANCE1;
        static const int MAX_DISTANCE2;
        static const int MIN_MATCH4;
        static const int MIN_MATCH6;
        static const int MIN_MATCH9;
        static const int MAX_MATCH;
        static const int MIN_BLOCK_LENGTH;
        static const int READ_LENGTH_GUARD;

        int32* _hashes;
        int _hashSize;
        byte* _mLenBuf;
        byte* _mBuf;
        byte* _tkBuf;
        byte* _litLenBuf;
        int _bufferSize;
        Context* _pCtx;

        template <bool V8>
        bool inverseStream(SliceArray<byte>& src, SliceArray<byte>& dst, int length);
        bool inverseV8(SliceArray<byte>& src, SliceArray<byte>& dst, int length);
        bool inverseV7(SliceArray<byte>& src, SliceArray<byte>& dst, int length);
        bool inverseV6(SliceArray<byte>& src, SliceArray<byte>& dst, int length);
        bool inverseV5(SliceArray<byte>& src, SliceArray<byte>& dst, int length);

        static int emitLength(byte block[], int len);
        static void emitLiterals(const byte src[], byte dst[], int len);
        static int findMatch(const byte block[], const int pos, const int ref, const int maxMatch);
        static uint readLength(const byte block[], int& pos);
        static int32 hash(const byte* p);
        static int32 hash(uint64 value);
    };

    // Fast LZ Prediction implementation with a high min match length.
    // Meant to be used before BWT or entropy stage
    class LZPCodec FINAL : public Transform<byte> {
    public:
        LZPCodec() : _bsVersion(8)
        {
            _hashes = nullptr;
            _hashSize = 0;
        }

        LZPCodec(Context& ctx) : _bsVersion(ctx.getInt("bsVersion", 8))
        {
            _hashes = nullptr;
            _hashSize = 0;
        }

        ~LZPCodec()
        {
            delete[] _hashes;
        }

        bool forward(SliceArray<byte>& src, SliceArray<byte>& dst, int length);
        // Inverse requires 15 bytes of trailing destination padding beyond
        // the maximum decoded output. The output slice length includes padding.
        bool inverse(SliceArray<byte>& src, SliceArray<byte>& dst, int length);

        // Required encoding output buffer size
        int getMaxEncodedLength(int srcLen) const
        {
            return (srcLen <= 1024) ? srcLen + 16 : srcLen + (srcLen / 64);
        }

    private:
        static const uint HASH_LOG;
        static const uint HASH_SHIFT;
        static const int MIN_MATCH;
        static const int MIN_BLOCK_LENGTH;
        static const int MATCH_FLAG;

        int _bsVersion;
        int32* _hashes;
        int _hashSize;

        static uint32 hash(uint32 ctx);
        static int findMatch(const byte block[], const int pos, const int ref, const int maxMatch);
    };

    // LZ Prediction with absent-byte match length codes based on Matt Mahoney's FLZP
    class LZPXCodec FINAL : public Transform<byte> {
    public:
        LZPXCodec() : _hashes(nullptr), _hashes64(nullptr), _hashStride(1) {}
        LZPXCodec(Context& ctx) : _hashes(nullptr), _hashes64(nullptr),
            _hashStride(ctx.has("lzpxType") && (ctx.getInt("lzpxType", 1) == 2) ? 8 : 1) {}

        ~LZPXCodec() { delete[] _hashes; delete[] _hashes64; }

        bool forward(SliceArray<byte>& src, SliceArray<byte>& dst, int length);
        bool inverse(SliceArray<byte>& src, SliceArray<byte>& dst, int length);

        int getMaxEncodedLength(int srcLen) const { return srcLen; }

    private:
        static const uint HASH_LOG;
        static const uint HASH_SHIFT;
        static const int CHUNK_SIZE;
        static const int MIN_CHUNK_SIZE;
        static const int MIN_MATCH;
        static const int MIN_ABSENT_CODES;

        static uint32 hash(uint32 ctx, uint shift);
        static int findMatch(const byte block[], const int pos, const int ref, const int maxMatch);

        int32* _hashes;
        uint64* _hashes64;
        int _hashStride;

        LZPXCodec(const LZPXCodec&);
        LZPXCodec& operator=(const LZPXCodec&);
    };


    // Very fast LZ77 codec implementation
    // Meant to be used without entropy stage
    class LZFCodec FINAL : public Transform<byte> {
    public:
        LZFCodec() : _hashes(nullptr), _shortHashes(nullptr), _hashSize(0), _shortHashSize(0) {}
        LZFCodec(Context&) : _hashes(nullptr), _shortHashes(nullptr), _hashSize(0), _shortHashSize(0) {}

        ~LZFCodec()
        {
            delete[] _hashes;
            delete[] _shortHashes;
        }

        bool forward(SliceArray<byte>& input, SliceArray<byte>& output, int count);
        bool inverse(SliceArray<byte>& input, SliceArray<byte>& output, int count);

        int getMaxEncodedLength(int srcLen) const
        {
            return (srcLen <= 1024) ? srcLen + 32 : srcLen + (srcLen / 64) + 32;
        }

    private:
        static const uint HASH_LOG;
        static const uint SHORT_HASH_LOG;
        static const int MIN_MATCH;
        static const int MIN_DISTANCE;
        static const int MAX_DISTANCE;
        static const int MAX_MATCH;
        static const int TAIL;
        static const int MIN_BLOCK_LENGTH;
        static const int MAX_TAGGED_BLOCK;
        static const uint32 POS_MASK;
        static const uint32 TAG_MASK;

        int32* _hashes;
        int32* _shortHashes;
        int _hashSize;
        int _shortHashSize;

        template <bool USE_TAG, uint FIXED_LOG>
        static int forwardLoop(int32* hashes, int32* shortHashes, const byte* src, byte* dst,
                               int count, uint hashLog, uint shortLog);
        template <bool FUSED_REP1>
        static bool inverseLoop(const byte* src, int count, byte* dst, int size,
                                int minMatch, int maxDistance);
        template <bool USE_TAG, bool SHORT>
        static void storeHash(int32* hashes, uint64 value, uint hashShift, uint tagShift, int pos);
        template <bool USE_TAG, bool SHORT>
        static int probeHash(const int32* hashes, uint64 value, uint hashShift, uint tagShift,
                             int pos, uint32& idx, int32& storeVal, bool& tagOk);
        static uint64 hashProduct(uint64 value);
        static uint64 hash4Product(uint64 value);
        static bool equals6(uint64 value, const byte* p);
        static int findMatch(const byte src[], int pos, int ref, int limit);
        static int writeLength(byte dst[], int length);
        static bool readLength(const byte src[], int& pos, int end, int& length);
    };


    template <bool CHECK_TAIL>
    inline int findMatchForward(const byte src[], int pos, int ref, int maxMatch)
    {
        int n = 0;

        while (n + 8 <= maxMatch) {
            const uint64 diff = uint64(LittleEndian::readLong64(&src[pos + n])) ^
                                uint64(LittleEndian::readLong64(&src[ref + n]));

            if (diff != 0)
                return n + (Global::trailingZeros(diff) >> 3);

            n += 8;
        }

        if (CHECK_TAIL) {
            while ((n < maxMatch) && (src[pos + n] == src[ref + n]))
                n++;
        }

        return n;
    }


    inline uint64 LZFCodec::hashProduct(uint64 value)
    {
#if (__cplusplus >= 201103L) || (defined(_MSVC_LANG) && _MSVC_LANG >= 201103L)
        return (value << 16) * uint64(0xCF1BBCDCB7A56463ULL);
#else
        const uint64 mult = (uint64(0xCF1BBCDCU) << 32) | uint64(0xB7A56463U);
        return (value << 16) * mult;
#endif
    }

    inline uint64 LZFCodec::hash4Product(uint64 value)
    {
#if (__cplusplus >= 201103L) || (defined(_MSVC_LANG) && _MSVC_LANG >= 201103L)
        return (value << 32) * uint64(0xCF1BBCDCB7A56463ULL);
#else
        const uint64 mult = (uint64(0xCF1BBCDCU) << 32) | uint64(0xB7A56463U);
        return (value << 32) * mult;
#endif
    }

    inline bool LZFCodec::equals6(uint64 value, const byte* p)
    {
        const uint64 reference = uint64(LittleEndian::readLong64(p));
#if (__cplusplus >= 201103L) || (defined(_MSVC_LANG) && _MSVC_LANG >= 201103L)
        return ((value ^ reference) & uint64(0x0000FFFFFFFFFFFFULL)) == 0;
#else
        const uint64 mask = (uint64(0xFFFFFFFFU) << 16) | uint64(0xFFFFU);
        return ((value ^ reference) & mask) == 0;
#endif
    }

    inline int LZFCodec::findMatch(const byte src[], int pos, int ref, int limit)
    {
        return MIN_MATCH + findMatchForward<true>(src, pos + MIN_MATCH, ref + MIN_MATCH, limit - MIN_MATCH);
    }

    inline int LZFCodec::writeLength(byte dst[], int length)
    {
        if (length < 254) {
            dst[0] = byte(length);
            return 1;
        }

        if (length < 65790) {
            BigEndian::writeInt32(dst, int32((uint32(length - 254) | 0x00FE0000) << 8));
            return 3;
        }

        BigEndian::writeInt32(dst, int32(uint32(length - 255) | 0xFF000000));
        return 4;
    }

    inline bool LZFCodec::readLength(const byte src[], int& pos, int end, int& length)
    {
        if (pos >= end)
            return false;

        length = int(src[pos++]);

        if (length < 254)
            return true;

        if (length == 254) {
            length += int(BigEndian::readInt16(&src[pos]) & 0xFFFF);
            pos += 2;
            return true;
        }

        length += int(uint32(BigEndian::readInt32(&src[pos])) >> 8);
        pos += 3;
        return true;
    }

    template <bool T>
    inline int32 LZXCodec<T>::hash(const byte* p)
    {
        return ((uint64(LittleEndian::readLong64(p)) << HASH_LSHIFT) * 0x1E35A7BD) >> HASH_RSHIFT;
    }

    template <bool T>
    inline int32 LZXCodec<T>::hash(uint64 value)
    {
        return ((value << HASH_LSHIFT) * 0x1E35A7BD) >> HASH_RSHIFT;
    }

    template <bool T>
    inline void LZXCodec<T>::emitLiterals(const byte src[], byte dst[], int len)
    {
        // Callers provide trailing padding for this 16-byte copy, which may
        // read and write up to 15 bytes past the requested literal length.
        if (len <= 16) {
            KANZI_MEM_CP16(dst, src);
            return;
        }

        for (int i = 0; i < len; i += 16)
            KANZI_MEM_CP16(&dst[i], &src[i]);
    }

    template <bool T>
    inline int LZXCodec<T>::emitLength(byte dst[], int length)
    {
        if (length < 254) {
            dst[0] = byte(length);
            return 1;
        }

        if (length < 65536 + 254) {
            BigEndian::writeInt32(dst, int32((uint32(length - 254) | 0x00FE0000) << 8));
            return 3;
        }

        BigEndian::writeInt32(dst, int32(uint32(length - 255) | 0xFF000000));
        return 4;
    }

    template <bool T>
    inline uint LZXCodec<T>::readLength(const byte block[], int& pos)
    {
        uint res = uint(block[pos++]);

        if (res < 254)
            return res;

        if (res == 254) {
            res += uint((kanzi::BigEndian::readInt16(&block[pos])) & 0xFFFF);
            pos += 2;
            return res;
        }

        res += (uint32(kanzi::BigEndian::readInt32(&block[pos])) >> 8);
        pos += 3;
        return res;
    }

    template <bool T>
    inline int LZXCodec<T>::findMatch(const byte src[], const int srcIdx, const int ref, const int maxMatch)
    {
        return findMatchForward<false>(src, srcIdx, ref, maxMatch);
    }

    inline uint32 LZPCodec::hash(uint32 ctx)
    {
        return (0x7FEB352D * ctx) >> HASH_SHIFT;
    }

    inline int LZPCodec::findMatch(const byte src[], const int srcIdx, const int ref, const int maxMatch)
    {
        return findMatchForward<false>(src, srcIdx, ref, maxMatch);
    }

    inline uint32 LZPXCodec::hash(uint32 ctx, uint shift)
    {
        return (0x7FEB352D * (ctx ^ (ctx >> 16))) >> shift;
    }

    inline int LZPXCodec::findMatch(const byte src[], const int srcIdx, const int ref, const int maxMatch)
    {
        return findMatchForward<true>(src, srcIdx, ref, maxMatch);
    }
}
#endif
