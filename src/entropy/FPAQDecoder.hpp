/*
Copyright 2011-2026 Frederic Langlet
Licensed under the Apache License, Version 2.0 (the "License");
you may not use this file except in compliance with the License.
You may obtain a copy of the License at

                http://www.apache.org/licenses/LICENSE-2.0

Unless required by applicable law or agreed to in writing, software
distributed under the License is distributed on an "AS IS" BASIS,
WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
See the License for the specific language governing permissions and
limitations under the License.
*/

#pragma once
#ifndef knz_FPAQDecoder
#define knz_FPAQDecoder

#include "../Context.hpp"
#include "../EntropyDecoder.hpp"
#include "../Memory.hpp"
#include "../SliceArray.hpp"

namespace kanzi
{

   // Derived from fpaq0r by Matt Mahoney & Alexander Ratushnyak.
   // See http://mattmahoney.net/dc/#fpaq0.
   // Simple (and fast) adaptive entropy bit coder
   class FPAQDecoder : public EntropyDecoder
   {
   private:
       static const uint64 TOP;
       static const uint64 MASK_0_56;
       static const uint64 MASK_0_32;
       static const uint64 MIN_RANGE;
       static const uint DEFAULT_CHUNK_SIZE;
       static const uint MAX_BLOCK_SIZE;
       static const int PSCALE;

       uint64 _low;
       uint64 _high;
       uint64 _current;
       InputBitStream& _bitstream;
       SliceArray<byte> _sba;
       uint _bufLimit;
       uint _index;
       uint16 _probs[4][4][256]; // probability of bit=1
       uint16* _p; // pointer to current prob
       int _ctx; // previous bits
       int _bsVersion;

       void ensureCapacity(uint required);

       void _dispose() const {}

       bool reset();

   public:
       FPAQDecoder(InputBitStream& bitstream, Context* ctx = nullptr);

       ~FPAQDecoder();

       int decode(byte block[], uint blkptr, uint count);

       InputBitStream& getBitStream() const { return _bitstream; }

       void dispose() { _dispose(); }
   };
}
#endif
