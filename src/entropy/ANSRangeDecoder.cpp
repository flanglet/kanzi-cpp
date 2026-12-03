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

#include <algorithm>
#include <cstring>
#include <sstream>
#include "../BitStreamException.hpp"
#include "../Global.hpp"
#include "../Memory.hpp"
#include "ANSRangeDecoder.hpp"
#include "EntropyUtils.hpp"

using namespace kanzi;
using namespace std;

const uint ANSRangeDecoder::ANS_TOP = 1 << 15; // max possible for ANS_TOP=1<<23
const int ANSRangeDecoder::DEFAULT_ANS0_CHUNK_SIZE = 16384;
const int ANSRangeDecoder::DEFAULT_LOG_RANGE = 12;
const int ANSRangeDecoder::MIN_CHUNK_SIZE = 1024;
const int ANSRangeDecoder::MAX_CHUNK_SIZE = 1 << 27; // 8*MAX_CHUNK_SIZE must not over
static const int ANS_DECODE_CHECK_INTERVAL = 128;
static const uint ANS_PAYLOAD_GUARD = 2 * ANS_DECODE_CHECK_INTERVAL + 2;


// The chunk size indicates how many bytes are encoded (per block) before
// resetting the frequency stats.
ANSRangeDecoder::ANSRangeDecoder(InputBitStream& bitstream, int order, int chunkSize) : _bitstream(bitstream)
{
    if ((order != 0) && (order != 1))
        throw invalid_argument("ANS Codec: The order must be 0 or 1");

    if (chunkSize < MIN_CHUNK_SIZE) {
        stringstream ss;
        ss << "ANS Codec: The chunk size must be at least " << MIN_CHUNK_SIZE;
        throw invalid_argument(ss.str());
    }

    if (chunkSize > MAX_CHUNK_SIZE) {
        stringstream ss;
        ss << "ANS Codec: The chunk size must be at most " << MAX_CHUNK_SIZE;
        throw invalid_argument(ss.str());
    }

    const uint64 scaledChunkSize = uint64(chunkSize) << (8 * order);
    _chunkSize = uint(min(scaledChunkSize, uint64(MAX_CHUNK_SIZE)));
    _order = order;
    const int dim = 255 * order + 1;
    _freqs = new uint[dim * 256];
    try {
        _symbols = new ANSDecSymbol[dim * 256];
        memset(_symbols, 0, sizeof(ANSDecSymbol) * size_t(dim * 256));
    }
    catch (...) {
        delete[] _freqs;
        throw;
    }
    _packed = nullptr;
    _buffer = nullptr;
    _bufferSize = 0;
    _f2s = nullptr;
    _f2sSize = 0;
    _logRange = DEFAULT_LOG_RANGE;
}

ANSRangeDecoder::~ANSRangeDecoder()
{
    _dispose();

    if (_buffer != nullptr)
       delete[] _buffer;

    if (_f2s != nullptr)
       delete[] _f2s;

    delete[] _freqs;
    delete[] _symbols;
    delete[] _packed;
}

int ANSRangeDecoder::decodeHeader(uint frequencies[], uint alphabet[], bool usePacked)
{
    _logRange = int(8 + _bitstream.readBits(3));

    if (_logRange > 15) {
        stringstream ss;
        ss << "Invalid bitstream: range = " << _logRange << " (must be in [8..15])";
        throw BitStreamException(ss.str(), BitStreamException::INVALID_STREAM);
    }

    int res = 0;
    const int dim = 255 * _order + 1;
    // Packed tables replace two dependent lookups with one for default ranges.
    const bool packed = usePacked && (((_order == 0) && (_logRange == 12)) || ((_order == 1) && (_logRange == 11)));

    if (!packed && (_f2sSize < (dim << _logRange))) {
        const int newSize = dim << _logRange;
        uint8* f2s = new uint8[newSize];
        delete[] _f2s;
        _f2s = f2s;
        _f2sSize = newSize;
    }

    if (packed && (_packed == nullptr))
        _packed = new uint32[dim << _logRange];

    const uint scale = 1 << _logRange;
    const int llr = Global::_log2(_logRange) + 1;

    for (int k = 0; k < dim; k++) {
        const int alphabetSize = EntropyUtils::decodeAlphabet(_bitstream, alphabet);

        if (alphabetSize == 0) {
            if ((_order == 1) && (k == 0))
                throw BitStreamException("Invalid bitstream: missing ANS1 context 0",
                    BitStreamException::INVALID_STREAM);

            if (_order == 1) {
                // Empty ANS1 alphabets implicitly model the singleton {0}.
                if (packed) {
                    if (_symbols[k << 8]._cumFreq != 0xFFFF) {
                        uint32* dst = &_packed[k << 11];
                        const uint32 base = (scale - 1) << 19;

                        for (uint j = 0; j < scale; j++)
                            dst[j] = base + j;

                        _symbols[k << 8]._cumFreq = 0xFFFF;
                        _symbols[k << 8]._freq = 0;
                    }
                }
                else if (_symbols[k << 8]._freq != uint16(scale - 1)) {
                    memset(&_f2s[k << _logRange], 0, size_t(scale));
                    _symbols[k << 8].reset(0, scale, _logRange);
                }
            }

            continue;
        }

        uint* f = &frequencies[k << 8];
        const int chkSize = (alphabetSize >= 64) ? 8 : 6;
        uint sum = 0;

        // Decode all frequencies (but the first one) by chunks
        for (int i = 1; i < alphabetSize; i += chkSize) {
            // Read frequencies size for current chunk
            const uint logMax = uint(_bitstream.readBits(llr));

            if (logMax > _logRange) {
                stringstream ss;
                ss << "Invalid bitstream: incorrect frequency size ";
                ss << logMax << " in ANS range decoder";
                throw BitStreamException(ss.str(), BitStreamException::INVALID_STREAM);
            }

            const int endj = min(i + chkSize, alphabetSize);

            // Read frequencies
            for (int j = i; j < endj; j++) {
                const uint freq = (logMax == 0) ? 1 : uint(_bitstream.readBits(logMax) + 1);

                if (freq >= scale) {
                    stringstream ss;
                    ss << "Invalid bitstream: incorrect frequency " << freq;
                    ss << " for symbol '" << alphabet[j] << "' in ANS range decoder";
                    throw BitStreamException(ss.str(), BitStreamException::INVALID_STREAM);
                }

                f[alphabet[j]] = freq;
                sum += freq;
            }
        }

        // Infer first frequency
        if (scale <= sum) {
            stringstream ss;
            ss << "Invalid bitstream: ANS frequency sum " << sum;
            ss << " must be less than scale " << scale << " in context " << k;
            throw BitStreamException(ss.str(), BitStreamException::INVALID_STREAM);
        }

        f[alphabet[0]] = uint(scale - sum);
        sum = 0;
        ANSDecSymbol* symb = &_symbols[k << 8];
        uint8* freq2sym = packed ? nullptr : &_f2s[k << _logRange];

        // Create reverse mapping
        for (int i = 0; i < alphabetSize; i++) {
            const int s = alphabet[i];
            const uint freqSym = f[s];

            if (packed) {
                const uint freq = (freqSym >= scale) ? scale - 1 : freqSym;

                if (_order == 0) {
                    // Order 0 (12-bit): symbol[8], frequency[12], offset[12].
                    const uint32 entry = (uint32(s) << 24) | (freq << 12);
                    uint32* dst = &_packed[sum];

                    for (uint j = 0; j < freqSym; j++)
                        dst[j] = entry + j;
                }
                else {
                    // Order 1 (11-bit): frequency[11], symbol[8], offset[11].
                    const uint32 entry = (freq << 19) | (uint32(s) << 11);
                    uint32* dst = &_packed[(k << 11) + sum];

                    for (uint j = 0; j < freqSym; j++)
                        dst[j] = entry + j;
                }
            }
            else {
                memset(&freq2sym[sum], s, size_t(freqSym));
                symb[s].reset(sum, freqSym, _logRange);
            }

            sum += freqSym;
        }

        if (packed && (_order == 1)) {
            symb[0]._cumFreq = 0;
            symb[0]._freq = 0;
        }

        res += alphabetSize;
    }

    return res;
}

int ANSRangeDecoder::decode(kanzi::byte block[], uint blkptr, uint count)
{
    if (count <= 32) {
        _bitstream.readBits(&block[blkptr], 8 * count);
        return count;
    }

    const uint size = min(uint(_chunkSize), count);
    const uint extra = max(size >> 3, min(size, uint(1 << 16)));
    const uint minBufSize = size + extra + ANS_PAYLOAD_GUARD;

    if (_bufferSize < minBufSize) {
        kanzi::byte* buffer = new kanzi::byte[minBufSize];
        delete[] _buffer;
        _buffer = buffer;
        _bufferSize = minBufSize;
    }

    const uint end = blkptr + count;
    uint startChunk = blkptr;
    uint alphabet[256];

    while (startChunk < end) {
        const uint sizeChunk = min(uint(_chunkSize), end - startChunk);
        const bool usePacked = (_order == 0) || (sizeChunk >= (1 << 20));
        const int alphabetSize = decodeHeader(_freqs, alphabet, usePacked);

        if (alphabetSize == 0)
            return startChunk - blkptr;

        if ((_order == 0) && (alphabetSize == 1)) {
            // Shortcut for chunks with only one symbol
            memset(&block[startChunk], alphabet[0], size_t(sizeChunk));
        } else {
            if (decodeChunk(&block[startChunk], sizeChunk, usePacked) == false)
                return -1;
        }

        startChunk += sizeChunk;
    }

    return count;
}

bool ANSRangeDecoder::decodeChunk(kanzi::byte block[], uint count, bool usePacked)
{
    // Read chunk size
    const uint sz = uint(EntropyUtils::readVarInt(_bitstream));

    if ((sz >= MAX_CHUNK_SIZE) || (sz > _bufferSize - ANS_PAYLOAD_GUARD))
       return false;

    // Read initial ANS states
    uint st0 = uint(_bitstream.readBits(32));
    uint st1 = uint(_bitstream.readBits(32));
    uint st2 = uint(_bitstream.readBits(32));
    uint st3 = uint(_bitstream.readBits(32));

    if (count == 0)
        return true;

    // Read encoded data from bitstream. The branchless decodeSymbol() path may
    // speculatively read two bytes when no renormalization is needed. Keep a
    // small, zeroed guard after the declared payload and validate consumption
    // in batches below.
    _bitstream.readBits(&_buffer[0], 8 * sz);
    memset(&_buffer[sz], 0, ANS_PAYLOAD_GUARD);
    kanzi::byte* p = &_buffer[0];
    kanzi::byte* const endPayload = &_buffer[sz];

    const int mask = (1 << _logRange) - 1;
    const int count4 = count & -4;

    if (_order == 0) {
        for (int batch = 0; batch < count4; batch += ANS_DECODE_CHECK_INTERVAL) {
            const int endBatch = min(batch + ANS_DECODE_CHECK_INTERVAL, count4);

            if (_logRange == 12) {
                const uint32* const packed = _packed;

                for (int i = batch; i < endBatch; i += 4) {
                    const uint32 entry3 = packed[st3 & mask];
                    block[i] = kanzi::byte(entry3 >> 24);
                    st3 = decodeSymbol(p, st3, entry3);
                    const uint32 entry2 = packed[st2 & mask];
                    block[i + 1] = kanzi::byte(entry2 >> 24);
                    st2 = decodeSymbol(p, st2, entry2);
                    const uint32 entry1 = packed[st1 & mask];
                    block[i + 2] = kanzi::byte(entry1 >> 24);
                    st1 = decodeSymbol(p, st1, entry1);
                    const uint32 entry0 = packed[st0 & mask];
                    block[i + 3] = kanzi::byte(entry0 >> 24);
                    st0 = decodeSymbol(p, st0, entry0);
                }
            }
            else {
                for (int i = batch; i < endBatch; i += 4) {
                    const uint8 cur3 = _f2s[st3 & mask];
                    block[i] = kanzi::byte(cur3);
                    st3 = decodeSymbol<false>(p, st3, _symbols[cur3], mask);
                    const uint8 cur2 = _f2s[st2 & mask];
                    block[i + 1] = kanzi::byte(cur2);
                    st2 = decodeSymbol<false>(p, st2, _symbols[cur2], mask);
                    const uint8 cur1 = _f2s[st1 & mask];
                    block[i + 2] = kanzi::byte(cur1);
                    st1 = decodeSymbol<false>(p, st1, _symbols[cur1], mask);
                    const uint8 cur0 = _f2s[st0 & mask];
                    block[i + 3] = kanzi::byte(cur0);
                    st0 = decodeSymbol<false>(p, st0, _symbols[cur0], mask);
                }
            }

            if (p > endPayload)
                return false;
        }
    }
    else {
        const int quarter = count4 >> 2;
        int i0 = 0;
        int i1 = 1 * quarter;
        int i2 = 2 * quarter;
        int i3 = 3 * quarter;
        int prv0 = 0, prv1 = 0, prv2 = 0, prv3 = 0;

        for (int batch = 0; batch < quarter; batch += ANS_DECODE_CHECK_INTERVAL >> 2) {
            const int endBatch = min(batch + (ANS_DECODE_CHECK_INTERVAL >> 2), quarter);

            if ((_logRange == 11) && usePacked) {
                const uint32* const packed = _packed;

                for ( ; i0 < endBatch; i0++, i1++, i2++, i3++) {
                    const uint32 e3 = packed[(prv3 << 11) + (st3 & 2047)];
                    const uint32 e2 = packed[(prv2 << 11) + (st2 & 2047)];
                    const uint32 e1 = packed[(prv1 << 11) + (st1 & 2047)];
                    const uint32 e0 = packed[(prv0 << 11) + (st0 & 2047)];
                    st3 = (e3 >> 19) * (st3 >> 11) + (e3 & 2047);
                    st2 = (e2 >> 19) * (st2 >> 11) + (e2 & 2047);
                    st1 = (e1 >> 19) * (st1 >> 11) + (e1 & 2047);
                    st0 = (e0 >> 19) * (st0 >> 11) + (e0 & 2047);
                    if (st3 < ANS_TOP) { st3 = (st3 << 16) | uint(uint16(BigEndian::readInt16(p))); p += 2; }
                    if (st2 < ANS_TOP) { st2 = (st2 << 16) | uint(uint16(BigEndian::readInt16(p))); p += 2; }
                    if (st1 < ANS_TOP) { st1 = (st1 << 16) | uint(uint16(BigEndian::readInt16(p))); p += 2; }
                    if (st0 < ANS_TOP) { st0 = (st0 << 16) | uint(uint16(BigEndian::readInt16(p))); p += 2; }
                    prv3 = uint8(e3 >> 11);
                    prv2 = uint8(e2 >> 11);
                    prv1 = uint8(e1 >> 11);
                    prv0 = uint8(e0 >> 11);
                    block[i3] = kanzi::byte(prv3);
                    block[i2] = kanzi::byte(prv2);
                    block[i1] = kanzi::byte(prv1);
                    block[i0] = kanzi::byte(prv0);
                }
            }
            else if (_logRange == 11) {
                const uint8* const f2s = _f2s;
                const ANSDecSymbol* const symbols = _symbols;

                for ( ; i0 < endBatch; i0++, i1++, i2++, i3++) {
                    const uint8 cur3 = f2s[(prv3 << 11) + (st3 & 2047)];
                    const uint8 cur2 = f2s[(prv2 << 11) + (st2 & 2047)];
                    const uint8 cur1 = f2s[(prv1 << 11) + (st1 & 2047)];
                    const uint8 cur0 = f2s[(prv0 << 11) + (st0 & 2047)];
                    const ANSDecSymbol& sym3 = symbols[(prv3 << 8) | cur3];
                    const ANSDecSymbol& sym2 = symbols[(prv2 << 8) | cur2];
                    const ANSDecSymbol& sym1 = symbols[(prv1 << 8) | cur1];
                    const ANSDecSymbol& sym0 = symbols[(prv0 << 8) | cur0];
                    st3 = sym3._freq * (st3 >> 11) + (st3 & 2047) - sym3._cumFreq;
                    st2 = sym2._freq * (st2 >> 11) + (st2 & 2047) - sym2._cumFreq;
                    st1 = sym1._freq * (st1 >> 11) + (st1 & 2047) - sym1._cumFreq;
                    st0 = sym0._freq * (st0 >> 11) + (st0 & 2047) - sym0._cumFreq;
                    if (st3 < ANS_TOP) { st3 = (st3 << 16) | uint(uint16(BigEndian::readInt16(p))); p += 2; }
                    if (st2 < ANS_TOP) { st2 = (st2 << 16) | uint(uint16(BigEndian::readInt16(p))); p += 2; }
                    if (st1 < ANS_TOP) { st1 = (st1 << 16) | uint(uint16(BigEndian::readInt16(p))); p += 2; }
                    if (st0 < ANS_TOP) { st0 = (st0 << 16) | uint(uint16(BigEndian::readInt16(p))); p += 2; }
                    block[i3] = kanzi::byte(cur3);
                    block[i2] = kanzi::byte(cur2);
                    block[i1] = kanzi::byte(cur1);
                    block[i0] = kanzi::byte(cur0);
                    prv3 = cur3;
                    prv2 = cur2;
                    prv1 = cur1;
                    prv0 = cur0;
                }
            }
            else {
                for ( ; i0 < endBatch; i0++, i1++, i2++, i3++) {
                    const uint8 cur3 = _f2s[(prv3 << _logRange) + (st3 & mask)];
                    const uint8 cur2 = _f2s[(prv2 << _logRange) + (st2 & mask)];
                    const uint8 cur1 = _f2s[(prv1 << _logRange) + (st1 & mask)];
                    const uint8 cur0 = _f2s[(prv0 << _logRange) + (st0 & mask)];
                    st3 = decodeSymbol<true>(p, st3, _symbols[(prv3 << 8) | cur3], mask);
                    st2 = decodeSymbol<true>(p, st2, _symbols[(prv2 << 8) | cur2], mask);
                    st1 = decodeSymbol<true>(p, st1, _symbols[(prv1 << 8) | cur1], mask);
                    st0 = decodeSymbol<true>(p, st0, _symbols[(prv0 << 8) | cur0], mask);
                    block[i3] = kanzi::byte(cur3);
                    block[i2] = kanzi::byte(cur2);
                    block[i1] = kanzi::byte(cur1);
                    block[i0] = kanzi::byte(cur0);
                    prv3 = cur3;
                    prv2 = cur2;
                    prv1 = cur1;
                    prv0 = cur0;
                }
            }

            if (p > endPayload)
                return false;
        }
    }

    const uint tail = count - uint(count4);

    if (size_t(endPayload - p) < tail)
        return false;

    for (uint i = count4; i < count; i++)
        block[i] = *p++;

    return p == endPayload;
}
