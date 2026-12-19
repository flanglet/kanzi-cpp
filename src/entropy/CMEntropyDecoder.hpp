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
#ifndef knz_CMEntropyDecoder
#define knz_CMEntropyDecoder

#include "../EntropyDecoder.hpp"
#include "../SliceArray.hpp"
#include "CMEntropyModel.hpp"

namespace kanzi {

   // CM predictor and binary range coder in one specialized decoder.
   class CMEntropyDecoder FINAL : public EntropyDecoder {
   private:
       CMEntropyModel _model;
       static const uint64 TOP = 0x00FFFFFFFFFFFFFF;
       static const uint64 MASK_0_56 = 0x00FFFFFFFFFFFFFF;
       static const uint64 MASK_0_32 = 0x00000000FFFFFFFF;
       static const uint64 MIN_RANGE = 0x0000000001000000;
       static const uint MAX_BLOCK_SIZE = 1U << 30;
       static const uint MAX_CHUNK_SIZE = 1U << 26;

       uint64 _low;
       uint64 _high;
       uint64 _current;
       InputBitStream& _bitstream;
       SliceArray<byte> _sba;
       uint _payloadEnd;

       void ensureCapacity(int required);
       void readPayload(uint szBytes);
       int decodeV7(byte block[], uint blkptr, uint count);
       int decodeV8(byte block[], uint blkptr, uint count);

   public:
       explicit CMEntropyDecoder(InputBitStream& bitstream, Context* ctx = nullptr);
       ~CMEntropyDecoder();

       int decode(byte block[], uint blkptr, uint count);
       InputBitStream& getBitStream() const { return _bitstream; }
       void dispose() {}
   };
}

#endif
