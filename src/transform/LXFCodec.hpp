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
#ifndef knz_LXFCodec
#define knz_LXFCodec

#include "../Context.hpp"
#include "../Transform.hpp"
#include "../types.hpp"

namespace kanzi {

    // LXF pre-transform: LZP token stream with fading-hash matching and
    // literal-bitmap chunk coding. Ported from the ZPAQL-based LXF format
    // (zpq transform id 15). The decoder is a native implementation of the
    // format originally expressed as a ZPAQL pcomp program.
    //
    // Format (per block):
    //   [3-byte header: M, H, chunkLog]
    //   repeating chunks: [32-byte literal bitmap, LSB first][tokens][EOC]
    //   present byte values are literals; absent values ascending are codes:
    //     rank 0      = EOC (end of chunk)
    //     rank 1..K-2 = match length 2+rank-1 (short, maxShort = K-1)
    //     rank K-1    = LONG: match length maxShort + ULEB128 excess
    //   K = absent count (>= 16; encoder caps distinct bytes at 240/chunk).
    //   MINMATCH is fixed at 2.
    //   Matcher: fading hash h = h*M+c (mod 2^32), table of 2^H positions.
    //   The table spans chunks. Matches reference the full block (no window
    //   limit, same as LZPX).
    //   Default params: M=192, H=18, chunkLog=22.
    class LXFCodec FINAL : public Transform<byte> {
    public:
        explicit LXFCodec(const Context& ctx);

        ~LXFCodec() override;

        bool forward(SliceArray<byte>& src, SliceArray<byte>& dst, int length) override;
        bool inverse(SliceArray<byte>& src, SliceArray<byte>& dst, int length) override;

        // Required encoding output buffer size
        int getMaxEncodedLength(int srcLen) const override;

    private:
        static const int HASH_MULT;      // M: hash multiplier (192 = best avg rank with TPAQ)
        static const uint HASH_LOG;      // log2 hash table entries
        static const int CHUNK_LOG;      // log2 chunk size (encoder only)
        static const int MIN_MATCH;
        static const int MIN_ABSENT_CODES;
        static const int MAX_DISTINCT;
        static const int MIN_BLOCK_LENGTH;
        static const int HEADER_SIZE;

        int _hashMult;   // M
        int _chunkLog;   // chunkLog
        int32* _hashes;
        int _hashSize;

        static inline uint32 hashUpdate(uint32 h, uint32 c, uint32 mult)
        {
            return h * mult + c;
        }

        static int findMatch(const byte src[], int pos, int ref, int limit);

        LXFCodec(const LXFCodec&);
        LXFCodec& operator=(const LXFCodec&);
    };

}
#endif
