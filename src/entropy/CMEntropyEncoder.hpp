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
#ifndef knz_CMEntropyEncoder
#define knz_CMEntropyEncoder

#include "../EntropyEncoder.hpp"
#include "../SliceArray.hpp"
#include "CMEntropyModel.hpp"

namespace kanzi {

   // CM predictor and binary range coder in one specialized encoder.
   class CMEntropyEncoder FINAL : public EntropyEncoder {
   private:
       CMEntropyModel _model;
       static const uint64 TOP = 0x00FFFFFFFFFFFFFF;
       static const uint64 MASK_0_24 = 0x0000000000FFFFFF;
       static const uint64 MIN_RANGE = 0x0000000001000000;
       static const uint MAX_BLOCK_SIZE = 1U << 30;
       static const uint MAX_CHUNK_SIZE = 1U << 26;

       OutputBitStream& _bitstream;
       bool _disposed;
       SliceArray<byte> _sba;

       void ensureCapacity(int required);
       void _dispose();

   public:
       explicit CMEntropyEncoder(OutputBitStream& bitstream, Context* ctx = nullptr);
       ~CMEntropyEncoder();

       int encode(const byte block[], uint blkptr, uint count);
       OutputBitStream& getBitStream() const { return _bitstream; }
       void dispose() { _dispose(); }
   };
}

#endif
