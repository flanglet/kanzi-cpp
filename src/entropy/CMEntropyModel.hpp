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
#ifndef knz_CMEntropyModel
#define knz_CMEntropyModel

#include "../Context.hpp"
#include "../Global.hpp"
#include "../Memory.hpp"

namespace kanzi
{

   // Shared by CMEntropyEncoder and CMEntropyDecoder so chunk boundaries cannot diverge.
   inline uint cmChunkLength(uint count)
   {
       const uint maxChunkSize = 1U << 26;
       const uint length = (count > 64u) ? count : 64u;

       if (length >= maxChunkSize)
           return (length / 8 < maxChunkSize) ? (count >> 3) : (count >> 4);

       return length;
   }

   // Context mixing probability model shared by CMEntropyEncoder and CMEntropyDecoder.
   class CMEntropyModel {
   private:
       enum { FAST_RATE = 2, MEDIUM_RATE = 4, SLOW_RATE = 6, PSCALE = 65536 };

       int _c1;
       int _c2;
       int _runMask;
       int _bsVersion;
       uint16 _counter1[256][257];
       int _counter2[1536][17];

   public:
       explicit CMEntropyModel(Context* ctx = nullptr);

       int getBsVersion() const { return _bsVersion; }

       // Returns the 12-bit probability of bit==1 in [0, 4095] and outputs cached counter state.
       template <bool V8>
       KANZI_ALWAYS_INLINE int getBitProbEx(int c1, int c2, int ctx, int runMask,
                                            uint16*& pc1Out, int*& pc2Out, int& aOut, int& bOut)
       {
           uint16* pc1 = _counter1[ctx];
           const int a = int(pc1[256]);
           const int b = int(pc1[c1]);
           pc1Out = pc1;
           aOut = a;
           bOut = b;
           const int p = (13 * (a + b) + 6 * int(pc1[c2])) >> 5;
           // Track whether the bits of the current byte seen so far still match the previous
           // byte c1, and if so, whether c1's next bit is 0 or 1. This lets SSE predict byte
           // repeats directly and stop predicting a repeat as soon as any bit differs from c1:
           // - shifted: shifts (0x100 | c1) right to the current bit position so (shifted >> 1)
           //   matches ctx when all prior bits equal c1, and (shifted & 1) is c1's current bit.
           // - c1Match: selects the SSE bank (0 = already differed from c1, 0x200 = matches c1
           //   so far and c1's bit is 0, 0x400 = matches c1 so far and c1's bit is 1).
           const int shifted = (0x100 | c1) >> (7 - Global::_log2(uint32(ctx)));
           const int c1Match = ((shifted >> 1) == ctx) ? (0x200 << (shifted & 1)) : 0;
           const int sseCtx = V8 ? (ctx | runMask | c1Match) : (ctx | runMask);
           int* pc2 = &_counter2[sseCtx][p >> 12];
           pc2Out = pc2;
           return (p + p + 3 * (pc2[0] + pc2[1]) + 64) >> 7;
       }

       // Updates the order-0, order-1, and SSE counters using cached pointers and values.
       template <bool V8>
       KANZI_ALWAYS_INLINE void updateBitEx(uint16* pc1, int c1, int* pc2,
                                            int a, int b, int bit)
       {
           const int offset = (PSCALE - 16) & -bit;
           pc1[256] = uint16(a - ((a - offset) >> FAST_RATE));
           pc1[c1] = uint16(b - ((b - offset) >> MEDIUM_RATE));
           pc2[0] -= ((pc2[0] - offset) >> SLOW_RATE);
           pc2[1] -= ((pc2[1] - offset) >> SLOW_RATE);
       }

       // Loads rolling byte contexts into local variables for the chunk loop.
       void loadToLocals(int& c1, int& c2, int& runMask) const
       {
           c1 = _c1;
           c2 = _c2;
           runMask = _runMask;
       }

       // Persists rolling byte contexts back to the model after a chunk.
       void syncFromLocals(int c1, int c2, int runMask)
       {
           _c1 = c1;
           _c2 = c2;
           _runMask = runMask;
       }
   };


   inline CMEntropyModel::CMEntropyModel(Context* ctx)
       : _c1(0), _c2(0), _runMask(0)
       , _bsVersion((ctx == nullptr) ? 8 : ctx->getInt("bsVersion", 8))
   {
       const int offset = (_bsVersion >= 8) ? 2048 : 0;
       const int last = (_bsVersion >= 7) ? 65535 : 65536;
       const int sseCount = (_bsVersion >= 8) ? 1536 : 512;

       for (int i = 0; i < 256; i++) {
           for (int j = 0; j <= 256; j++)
               _counter1[i][j] = 32768;
       }

       for (int i = 0; i < sseCount; i++) {
           for (int j = 0; j < 16; j++)
               _counter2[i][j] = (j << 12) + offset;

           _counter2[i][16] = last;
       }
   }

}

#endif
