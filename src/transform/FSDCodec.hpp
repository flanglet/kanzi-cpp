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
#ifndef knz_FSDCodec
#define knz_FSDCodec

#include "../Context.hpp"
#include "../Transform.hpp"


// Fixed Step Delta codec
// Decorrelate values separated by a constant distance (step) and encode residuals
namespace kanzi {

   class FSDCodec FINAL : public Transform<byte> {

   public:
       FSDCodec() { _pCtx = nullptr; }

       FSDCodec(Context& ctx) : _pCtx(&ctx) {}

       ~FSDCodec() {}

       bool forward(SliceArray<byte>& src, SliceArray<byte>& dst, int length);

       bool inverse(SliceArray<byte>& src, SliceArray<byte>& dst, int length);

       // Required encoding output buffer size
       int getMaxEncodedLength(int srcLen) const
       {
           return srcLen + ((srcLen < 1024) ? 64 : srcLen >> 4); // limit expansion
       }

   private:
       static const int MIN_LENGTH;
       static const int SHUFFLE_MIN_LENGTH;
       static const byte SHUFFLE_CODING;
       static const byte ESCAPE_TOKEN;
       static const byte DELTA_CODING;
       static const byte XOR_CODING;
       static const int8 ZIGZAG2[256];
       static const uint64 SWAR_MASK_01;
       static const uint64 SWAR_MASK_7F;
       static const uint64 SWAR_MASK_80;

       Context* _pCtx;

       static uint8 zigzagByte(byte cur, byte prev);
       static uint64 zigzagSwar64(uint64 a, uint64 b);
       static uint64 unzigzagSwar64(uint64 v);
       static uint64 addBytesSwar64(uint64 a, uint64 b);
       static void sampleHistograms(const byte src[], int count10, int count5, uint histo[7][256], uint lanes[8][256]);
       static int findShuffleDistance(const uint lanes[8][256], int total, int ent0);
       bool tryForwardShuffle(const byte src[], byte dst[], int srcEnd, uint eq1,
                              const uint lanes[8][256], int total, int ent0,
                              SliceArray<byte>& input, SliceArray<byte>& output);
       template <bool Delta>
       static void forwardBucketed(const byte src[], byte dst[], int srcEnd, int dist, int& dstIdx);
       static void inverseBucketedDelta(const byte src[], byte dst[], int dataLength, int dist, int& srcIdx);
       static bool inverseLegacy(const byte src[], byte dst[], int srcEnd, int dstEnd,
                                 int dist, byte mode, int& srcIdx, int& dstIdx);
   };
}
#endif
