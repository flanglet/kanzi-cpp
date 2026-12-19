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
#ifndef knz_FPAQEncoder
#define knz_FPAQEncoder

#include "../Context.hpp"
#include "../EntropyEncoder.hpp"
#include "../Memory.hpp"
#include "../SliceArray.hpp"

namespace kanzi
{

   // Derived from fpaq0r by Matt Mahoney & Alexander Ratushnyak.
   // See http://mattmahoney.net/dc/#fpaq0.
   // Simple (and fast) adaptive entropy bit coder
   class FPAQEncoder : public EntropyEncoder
   {
   private:
       static const uint64 TOP;
       static const uint64 MASK_0_24;
       static const uint64 MIN_RANGE;
       static const uint DEFAULT_CHUNK_SIZE;
       static const uint MAX_BLOCK_SIZE;
       static const int PSCALE;

       bool _disposed;
       OutputBitStream& _bitstream;
       SliceArray<byte> _sba0;
       SliceArray<byte> _sba1;
       SliceArray<byte> _sba2;
       SliceArray<byte> _sba3;
       uint16 _probs[4][4][256]; // probability of bit=1

       static void ensureCapacity(SliceArray<byte>& sba, uint required, uint preserve);

       bool reset();

       void _dispose();

   public:
       FPAQEncoder(OutputBitStream& bitstream, Context* ctx = nullptr);

       ~FPAQEncoder();

       int encode(const byte block[], uint blkptr, uint count);

       OutputBitStream& getBitStream() const { return _bitstream; }

       void dispose() { _dispose(); }
   };
}
#endif
