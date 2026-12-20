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
#ifndef knz_AdaptiveProbMap
#define knz_AdaptiveProbMap

#include "../Global.hpp"

// APM maps a probability and a context into a new probability
// that the next bit will be 1. After each guess, it updates
// its state to improve future guesses.

namespace kanzi {
   template <int RATE>
   class LinearAdaptiveProbMap {
   public:
       LinearAdaptiveProbMap(int n);

       ~LinearAdaptiveProbMap() { delete[] _data; }

       int get(int bit, int pr, int ctx);

   private:
       int _index; // last p, context
       uint16* _data; // [NbCtx][65]:  p, context -> p

       LinearAdaptiveProbMap(const LinearAdaptiveProbMap&);
       LinearAdaptiveProbMap& operator=(const LinearAdaptiveProbMap&);
   };

   template <int RATE>
   inline LinearAdaptiveProbMap<RATE>::LinearAdaptiveProbMap(int n)
   {
       const int size = (n == 0) ? 65 : n * 65;
       _data = new uint16[size];
       _index = 0;

       for (int j = 0; j <= 64; j++) {
           // 65536 does not fit in uint16. Keep the endpoint aligned
           // with the maximum target used by the adaptive update.
           _data[j] = (j == 64) ? uint16(65528) : uint16(j << 10);
       }

       for (int i = 1; i < n; i++) {
           memcpy(&_data[i * 65], &_data[0], 65 * sizeof(uint16));
       }
   }

   // Return improved prediction given current bit, prediction and context
   template <int RATE>
   KANZI_ALWAYS_INLINE int LinearAdaptiveProbMap<RATE>::get(int bit, int pr, int ctx)
   {
       // Update probability based on error and learning rate
       const int g = -bit & 65528;
       _data[_index] = uint16(int(_data[_index]) +
           (((g - int(_data[_index])) >> RATE) + bit));
       _data[_index + 1] = uint16(int(_data[_index + 1]) +
           (((g - int(_data[_index + 1])) >> RATE) + bit));

       // Keep both interpolation entries within the current context.
       if (pr < 0)
           pr = 0;
       else if (pr > 4095)
           pr = 4095;

       // Find index: 65*ctx + quantized prediction in [0..63]
       _index = (pr >> 6) + 65 * ctx;

       // Return interpolated probability. The table index advances every 64
       // prediction units, so use the matching 6-bit fractional part.
       const uint16 w = uint16(pr & 63);
       return ((_data[_index] << 6) +
               (int(_data[_index + 1]) - int(_data[_index])) * int(w)) >> 10;
   }



   template <bool LOGIT, int RATE>
   class LogisticAdaptiveProbMap {
   public:
       LogisticAdaptiveProbMap(int n);

       ~LogisticAdaptiveProbMap() { delete[] _data; }

       int get(int bit, int prediction, int ctx);

   private:
       int updateAndGet(int bit, int logit, int ctx);
       int _index; // last p, context
       uint16* _data; // [NbCtx][33]:  p, context -> p

       LogisticAdaptiveProbMap(const LogisticAdaptiveProbMap&);
       LogisticAdaptiveProbMap& operator=(const LogisticAdaptiveProbMap&);
   };

   template <bool LOGIT, int RATE>
   inline LogisticAdaptiveProbMap<LOGIT, RATE>::LogisticAdaptiveProbMap(int n)
   {
       const int mult = 33;
       _index = 0;

       const int size = (n == 0) ? mult : n * mult;
       _data = new uint16[size];

       for (int j = 0; j < mult; j++)
           _data[j] = uint16(Global::squash((j - 16) * 128) << 4);

       for (int i = 1; i < n; i++)
           memcpy(&_data[i * mult], &_data[0], mult * sizeof(uint16));
   }

   // Return improved prediction given the configured input type and context
   template <bool LOGIT, int RATE>
   KANZI_ALWAYS_INLINE int LogisticAdaptiveProbMap<LOGIT, RATE>::get(int bit, int prediction, int ctx)
   {
       const int logit = (LOGIT == true) ? prediction : Global::stretch(prediction);
       return updateAndGet(bit, logit, ctx);
   }

   template <bool LOGIT, int RATE>
   KANZI_ALWAYS_INLINE int LogisticAdaptiveProbMap<LOGIT, RATE>::updateAndGet(int bit, int logit, int ctx)
   {
       // Update probability based on error and learning rate.
       const int g = -bit & 65528;
       _data[_index] = uint16(int(_data[_index]) +
           (((g - int(_data[_index])) >> RATE) + bit));
       _data[_index + 1] = uint16(int(_data[_index + 1]) +
           (((g - int(_data[_index + 1])) >> RATE) + bit));

       // Keep the interpolation interval within this context's 33 entries.
       if (logit < -2047)
           logit = -2047;
       else if (logit > 2047)
           logit = 2047;

       const uint16 w = uint16(logit & 127);
       _index = ((logit + 2048) >> 7) + 33 * ctx;
       return ((_data[_index] << 7) +
               (int(_data[_index + 1]) - int(_data[_index])) * int(w)) >> 11;
   }

}
#endif
