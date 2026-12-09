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

#include "ExpGolombDecoder.hpp"
#include "../Global.hpp"

using namespace kanzi;

ExpGolombDecoder::ExpGolombDecoder(InputBitStream& bitstream, bool sgn)
    : _bitstream(bitstream), _signed(sgn)
{
}


int ExpGolombDecoder::decode(kanzi::byte block[], uint blkptr, uint len)
{
    kanzi::byte* buf = &block[blkptr];
    uint64 bitBuf = 0;
    uint avail = 0;
    uint i = 0;

    if (_signed == true) {
        while (i < len) {
            if (avail < 16) {
                if (len - i < avail + 32)
                    break;

                bitBuf |= _bitstream.readBits(32) << (32 - avail);
                avail += 32;
            }

            if (int64(bitBuf) < 0) {
                buf[i++] = kanzi::byte(0);
                bitBuf <<= 1;
                avail--;
            }
            else {
                if ((bitBuf >> 56) == 0)
                    break;

                const uint lz = uint(63 - Global::_log2(bitBuf));
                const uint total = 2 * lz + 2;
                const uint res = uint(bitBuf >> (64 - total)) & ((1u << (lz + 1)) - 1);
                const uint value = (res >> 1) + ((1u << lz) - 1);
                const uint sgn = res & 1;
                buf[i++] = kanzi::byte((value ^ (0u - sgn)) + sgn);
                bitBuf <<= total;
                avail -= total;
            }
        }
    }
    else {
        while (i < len) {
            if (avail < 17) {
                if (len - i < avail + 32)
                    break;

                bitBuf |= _bitstream.readBits(32) << (32 - avail);
                avail += 32;
            }

            if (int64(bitBuf) < 0) {
                buf[i++] = kanzi::byte(0);
                bitBuf <<= 1;
                avail--;
            }
            else {
                if ((bitBuf >> 55) == 0)
                    break;

                const uint lz = uint(63 - Global::_log2(bitBuf));
                const uint total = 2 * lz + 1;
                const uint suffix = uint(bitBuf >> (64 - total)) & ((1u << lz) - 1);
                buf[i++] = kanzi::byte(((1u << lz) - 1) + suffix);
                bitBuf <<= total;
                avail -= total;
            }
        }
    }

    // Drain any buffered bits before falling back to decodeByte()
    const uint maxLog2 = 8u - uint(_signed);

    while ((i < len) && (avail > 0)) {
        const uint bit = uint(bitBuf >> 63);
        bitBuf <<= 1;
        avail--;

        if (bit != 0) {
            buf[i++] = kanzi::byte(0);
            continue;
        }

        uint log2 = 1;

        while (true) {
            uint b;

            if (avail > 0) {
                b = uint(bitBuf >> 63);
                bitBuf <<= 1;
                avail--;
            }
            else {
                b = uint(_bitstream.readBit());
            }

            if (b != 0)
                break;

            log2++;
        }

        log2 = (log2 <= maxLog2) ? log2 : maxLog2;
        const uint base = (1u << log2) - 1;
        const uint n = log2 + uint(_signed);
        uint res;

        if (avail >= n) {
            res = uint(bitBuf >> (64 - n));
            bitBuf <<= n;
            avail -= n;
        }
        else if (avail > 0) {
            const uint rem = n - avail;
            res = (uint(bitBuf >> (64 - avail)) << rem) | uint(_bitstream.readBits(rem));
            bitBuf = 0;
            avail = 0;
        }
        else {
            res = uint(_bitstream.readBits(n));
        }

        if (_signed == true) {
            const uint value = (res >> 1) + base;
            const uint sgn = res & 1;
            buf[i++] = kanzi::byte((value ^ (0u - sgn)) + sgn);
        }
        else {
            buf[i++] = kanzi::byte(base + res);
        }
    }

    for (; i < len; i++)
        buf[i] = decodeByte();

    return len;
}
