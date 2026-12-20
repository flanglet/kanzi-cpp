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
#ifndef knz_TPAQEncoder
#define knz_TPAQEncoder

#include "../EntropyEncoder.hpp"
#include "../SliceArray.hpp"
#include "TPAQModel.hpp"

namespace kanzi
{
   // TPAQ model and binary range coder in one specialized entropy encoder.
   template <bool T>
   class TPAQEncoder FINAL : public EntropyEncoder
   {
   private:
       TPAQModel<T> _model;
       static const uint64 TOP = 0x00FFFFFFFFFFFFFF;
       static const uint64 MASK_0_24 = 0x0000000000FFFFFF;
       static const uint64 MASK_0_32 = 0x00000000FFFFFFFF;
       static const uint MAX_BLOCK_SIZE = 1u << 30;

       uint64 _low;
       uint64 _high;
       OutputBitStream& _bitstream;
       bool _disposed;
       bool _byteBypass;
       SliceArray<byte> _sba;

       void ensureCapacity(int required);
       void flush();
       KANZI_ALWAYS_INLINE void encodeFirstBit(int bit) { _model.preparePrediction(); encodeBit(bit); }
       void encodeBit(int bit);
       void encodeLastBit(int bit);
       void encodeBypassBit(int bit, int pred);
       void encodeByte(byte value);
       void _dispose();

   public:
       TPAQEncoder(OutputBitStream& bitstream, Context* ctx = nullptr, bool byteBypass = false);
       ~TPAQEncoder();

       int encode(const byte block[], uint blkptr, uint count);
       OutputBitStream& getBitStream() const { return _bitstream; }
       void dispose() { _dispose(); }
   };

   template <bool T>
   KANZI_ALWAYS_INLINE void TPAQEncoder<T>::encodeBit(int bit)
   {
       const int value = bit != 0;
       const uint64 mid = _low + ((((_high - _low) >> 4) * uint64(_model.prediction())) >> 8);
       (value != 0) ? _high = mid : _low = mid + 1;
       _model.update(value);

       if (((_low ^ _high) >> 24) == 0)
           flush();
   }

   template <bool T>
   KANZI_ALWAYS_INLINE void TPAQEncoder<T>::encodeLastBit(int bit)
   {
       const int value = bit != 0;
       const uint64 mid = _low + ((((_high - _low) >> 4) * uint64(_model.prediction())) >> 8);
       (value != 0) ? _high = mid : _low = mid + 1;
       _model.updateLastBit(value);

       if (((_low ^ _high) >> 24) == 0)
           flush();
   }
}

#endif
