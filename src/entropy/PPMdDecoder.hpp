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
#ifndef knz_PPMdDecoder
#define knz_PPMdDecoder

#include "../Context.hpp"
#include "../EntropyDecoder.hpp"
#include "../InputBitStream.hpp"

extern "C" {
#include "Ppmd8.h"
}

namespace kanzi {

   // PPMd (Prediction by Partial Matching) entropy decoder.
   // Ported from 7-Zip PPMd var.I (PPMd8) by Igor Pavlov / Dmitry Shkarin.
   // Original code is public domain.
   class PPMdDecoder : public EntropyDecoder
   {
   private:
       static const uint DEFAULT_MEM_SIZE;  // 16 MB default model memory
       static const uint DEFAULT_MAX_ORDER; // 6

       // Embedded stream struct: IByteIn must be first member so that
       // the callback can recover the enclosing PPMdDecoder via cast.
       struct InStream {
           IByteIn base;
           PPMdDecoder* decoder;
       };

       CPpmd8 _ppmd;
       ISzAlloc _alloc;
       InStream _in;
       InputBitStream& _bitstream;
       Context* _ctx;
       uint _memSize;
       uint _maxOrder;
       bool _disposed;
       bool _allocated;

       static void* SzAlloc(ISzAllocPtr p, size_t size);
       static void SzFree(ISzAllocPtr p, void* address);
       static Byte ByteIn_Read(IByteInPtr p);

       bool allocate();
       void release();

   public:
       PPMdDecoder(InputBitStream& bitstream, Context* ctx = nullptr);
       ~PPMdDecoder();

       int decode(byte block[], uint blkptr, uint count);
       InputBitStream& getBitStream() const { return _bitstream; }
       void dispose();
   };

}
#endif
