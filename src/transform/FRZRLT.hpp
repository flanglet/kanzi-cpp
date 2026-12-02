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
#ifndef knz_FRZRLT
#define knz_FRZRLT

#include "../Context.hpp"
#include "../Transform.hpp"

namespace kanzi
{
   // Fused Rank and Zero Run Length Transform (FRZRLT).
   // Combines a Move-Quarter rank transform (promoting rank r > 0 to r >> 2)
   // with base-2 zero-run-length encoding in a single pass, avoiding
   // intermediate rank-0 buffer traffic and timestamp sorting overhead.
   class FRZRLT FINAL : public Transform<byte>
   {
   public:
       FRZRLT();
       FRZRLT(Context& ctx);
       ~FRZRLT();

       bool forward(SliceArray<byte>& input, SliceArray<byte>& output, int length);

       bool inverse(SliceArray<byte>& input, SliceArray<byte>& output, int length);

       int getMaxEncodedLength(int srcLen) const;
   };

}
#endif
