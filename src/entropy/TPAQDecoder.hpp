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
#ifndef knz_TPAQDecoder
#define knz_TPAQDecoder

#include "../EntropyDecoder.hpp"
#include "../SliceArray.hpp"
#include "TPAQModel.hpp"

namespace kanzi
{
   // TPAQ model and binary range coder in one specialized entropy decoder.
   template <bool T>
   class TPAQDecoder FINAL : public EntropyDecoder
   {
   private:
       TPAQModel<T> _model;
       static const uint64 TOP = 0x00FFFFFFFFFFFFFF;
       static const uint64 MASK_0_56 = 0x00FFFFFFFFFFFFFF;
       static const uint64 MASK_0_32 = 0x00000000FFFFFFFF;
       static const uint MAX_BLOCK_SIZE = 1u << 30;

       uint64 _low;
       uint64 _high;
       uint64 _current;
       InputBitStream& _bitstream;
       bool _byteBypass;
       SliceArray<byte> _sba;
       uint _payloadEnd;

       void read();
       void ensureCapacity(int required);
       int decodeBypassBit(int pred);
       KANZI_ALWAYS_INLINE int decodeFirstBit() { _model.preparePrediction(); return decodeBit(); }
       int decodeBit();
       int decodeLastBit();
       byte decodeByte();

   public:
       TPAQDecoder(InputBitStream& bitstream, Context* ctx = nullptr);
       ~TPAQDecoder();

       int decode(byte block[], uint blkptr, uint count);
       InputBitStream& getBitStream() const { return _bitstream; }
       void dispose() {}
   };

   template <bool T>
   KANZI_ALWAYS_INLINE int TPAQDecoder<T>::decodeBit()
   {
       const uint64 split = ((((_high - _low) >> 4) * uint64(_model.prediction())) >> 8) + _low;
       int bit;

       if (split >= _current) {
           bit = 1;
           _high = split;
       }
       else {
           bit = 0;
           _low = split + 1;
       }

       _model.update(bit);

       if (((_low ^ _high) >> 24) == 0)
           read();

       return bit;
   }

   template <bool T>
   KANZI_ALWAYS_INLINE int TPAQDecoder<T>::decodeLastBit()
   {
       const uint64 split = ((((_high - _low) >> 4) * uint64(_model.prediction())) >> 8) + _low;
       int bit;

       if (split >= _current) {
           bit = 1;
           _high = split;
       }
       else {
           bit = 0;
           _low = split + 1;
       }

       _model.updateLastBit(bit);

       if (((_low ^ _high) >> 24) == 0)
           read();

       return bit;
   }
}

#endif
