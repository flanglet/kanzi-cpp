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
#ifndef knz_EntropyDecoderFactory
#define knz_EntropyDecoderFactory

#include <algorithm>
#include "../util/strings.hpp"
#include "../Context.hpp"
#include "ANSRangeDecoder.hpp"
#include "CMEntropyDecoder.hpp"
#include "HuffmanDecoder.hpp"
#include "NullEntropyDecoder.hpp"
#include "RangeDecoder.hpp"
#include "FPAQDecoder.hpp"
#include "PPMdDecoder.hpp"
#include "TPAQDecoder.hpp"


namespace kanzi {

   class EntropyDecoderFactory {
   public:
       static const short NONE_TYPE = 0; // No compression
       static const short HUFFMAN0_TYPE = 1; // Huffman order 0
       static const short FPAQ_TYPE = 2; // Fast PAQ (order 0)
       static const short PAQ_TYPE = 3; // Obsolete
       static const short RANGE_TYPE = 4; // Range
       static const short ANS0_TYPE = 5; // Asymmetric Numerical System order 0
       static const short CM_TYPE = 6; // Context Model
       static const short TPAQ_TYPE = 7; // Tangelo PAQ
       static const short ANS1_TYPE = 8; // Asymmetric Numerical System order 1
       static const short TPAQX_TYPE = 9; // Tangelo PAQ Extra
       static const short HUFFMAN1_TYPE = 10; // Huffman order 1
       static const short PPMD_TYPE = 11; // PPMd (Prediction by Partial Matching)
       static const short RESERVED3 = 12; //Reserved
       static const short RESERVED4 = 13; //Reserved
       static const short RESERVED5 = 14; //Reserved
       static const short RESERVED6 = 15; //Reserved

       static EntropyDecoder* newDecoder(InputBitStream& ibs, Context& ctx, short entropyType);

       static const char* getName(short entropyType);

       static short getType(const char* name);
   };


   inline EntropyDecoder* EntropyDecoderFactory::newDecoder(InputBitStream& ibs, Context& ctx, short entropyType)
   {
       switch (entropyType) {
       // Each block is decoded separately
       // Rebuild the entropy decoder to reset block statistics
       case HUFFMAN0_TYPE:
           return new HuffmanDecoder(ibs, 0, &ctx);

       case HUFFMAN1_TYPE:
           return new HuffmanDecoder(ibs, 1, &ctx);

       case ANS0_TYPE:
           return new ANSRangeDecoder(ibs, 0);

       case ANS1_TYPE:
           return new ANSRangeDecoder(ibs, 1);

       case RANGE_TYPE:
           return new RangeDecoder(ibs);

       case FPAQ_TYPE:
           return new FPAQDecoder(ibs, &ctx);

       case CM_TYPE:
           return new CMEntropyDecoder(ibs, &ctx);

       case TPAQ_TYPE:
           return new TPAQDecoder<false>(ibs, &ctx);

       case TPAQX_TYPE:
           return new TPAQDecoder<true>(ibs, &ctx);

       case PPMD_TYPE:
           return new PPMdDecoder(ibs, &ctx);

       case NONE_TYPE:
           return new NullEntropyDecoder(ibs);

       default:
           std::string msg = "Unknown entropy codec type: '";
           msg += char(entropyType);
           msg += '\'';
           throw std::invalid_argument(msg);
       }
   }


   inline const char* EntropyDecoderFactory::getName(short entropyType)
   {
       switch (entropyType) {
       case HUFFMAN0_TYPE:
           return "HUFFMAN";

       case HUFFMAN1_TYPE:
           return "HUFFMAN1";

       case ANS0_TYPE:
           return "ANS0";

       case ANS1_TYPE:
           return "ANS1";

       case RANGE_TYPE:
           return "RANGE";

       case FPAQ_TYPE:
           return "FPAQ";

       case CM_TYPE:
           return "CM";

       case TPAQ_TYPE:
           return "TPAQ";

       case TPAQX_TYPE:
           return "TPAQX";

       case PPMD_TYPE:
           return "PPMD";

       case NONE_TYPE:
           return "NONE";

       default:
           std::string msg = "Unknown entropy codec type: '";
           msg += char(entropyType);
           msg += '\'';
           throw std::invalid_argument(msg);
       }
   }


   inline short EntropyDecoderFactory::getType(const char* str)
   {
       std::string name = str;
       transform(name.begin(), name.end(), name.begin(), safeToUpper);

       if ((name == "HUFFMAN") || (name == "HUFFMAN0"))
           return HUFFMAN0_TYPE;

       if (name == "HUFFMAN1")
           return HUFFMAN1_TYPE;

       if ((name == "ANS") || (name == "ANS0"))
           return ANS0_TYPE;

       if (name == "ANS1")
           return ANS1_TYPE;

       if (name == "FPAQ")
           return FPAQ_TYPE;

       if (name == "RANGE")
           return RANGE_TYPE;

       if (name == "CM")
           return CM_TYPE;

       if (name == "TPAQ")
           return TPAQ_TYPE;

       if (name == "TPAQX")
           return TPAQX_TYPE;

       if ((name == "PPMD") || (name == "PPMD8"))
           return PPMD_TYPE;

       if (name == "NONE")
           return NONE_TYPE;

       throw std::invalid_argument("Unsupported entropy codec type: '" + name + "'");
   }
}
#endif
