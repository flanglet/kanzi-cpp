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

#include "PPMdDecoder.hpp"
#include <cstdlib>
#include <cstring>

namespace kanzi {

const uint PPMdDecoder::DEFAULT_MEM_SIZE = 1 << 24; // 16 MB
const uint PPMdDecoder::DEFAULT_MAX_ORDER = 6;

// ---------- ISzAlloc implementation ----------

void* PPMdDecoder::SzAlloc(ISzAllocPtr /*p*/, size_t size)
{
    return malloc(size);
}

void PPMdDecoder::SzFree(ISzAllocPtr /*p*/, void* address)
{
    free(address);
}

// ---------- IByteIn implementation ----------
// InStream.base is the first member, so casting IByteInPtr to InStream*
// is valid. From there we recover the PPMdDecoder.

Byte PPMdDecoder::ByteIn_Read(IByteInPtr p)
{
    InStream* in = reinterpret_cast<InStream*>(const_cast<IByteIn*>(p));
    if (!in->decoder->_bitstream.hasMoreToRead())
        return 0;
    return Byte(in->decoder->_bitstream.readBits(8));
}

// ---------- Constructor / destructor ----------

PPMdDecoder::PPMdDecoder(InputBitStream& bitstream, Context* ctx)
    : _bitstream(bitstream), _ctx(ctx), _disposed(false), _allocated(false)
{
    _maxOrder = DEFAULT_MAX_ORDER;

    if (ctx != nullptr) {
        _maxOrder = uint(ctx->getInt("ppmdMaxOrder", int(DEFAULT_MAX_ORDER)));

        // Auto-derive memory from block size when not explicitly set.
        // Must match encoder's derivation for correct decoding.
        if (ctx->has("ppmdMemSize")) {
            _memSize = uint(ctx->getInt("ppmdMemSize", int(DEFAULT_MEM_SIZE)));
        } else {
            const int blockSize = ctx->getInt("blockSize", 4 * 1024 * 1024);
            _memSize = uint(blockSize) * 4;
        }

        if (_memSize < (1 << 16)) _memSize = (1 << 16);
        if (_memSize > (1 << 28)) _memSize = (1 << 28);
        if (_maxOrder < 2) _maxOrder = 2;
        if (_maxOrder > 32) _maxOrder = 32;
    } else {
        _memSize = DEFAULT_MEM_SIZE;
    }

    Ppmd8_Construct(&_ppmd);

    _alloc.Alloc = &PPMdDecoder::SzAlloc;
    _alloc.Free = &PPMdDecoder::SzFree;
    _in.base.Read = &PPMdDecoder::ByteIn_Read;
    _in.decoder = this;
}

PPMdDecoder::~PPMdDecoder()
{
    dispose();
}

void PPMdDecoder::dispose()
{
    if (_disposed)
        return;

    release();
    _disposed = true;
}

bool PPMdDecoder::allocate()
{
    if (_allocated)
        return true;

    if (Ppmd8_Alloc(&_ppmd, _memSize, &_alloc) == 0)
        return false;

    _allocated = true;
    return true;
}

void PPMdDecoder::release()
{
    if (_allocated) {
        Ppmd8_Free(&_ppmd, &_alloc);
        _allocated = false;
    }
}

// ---------- Decode ----------

int PPMdDecoder::decode(byte block[], uint blkptr, uint count)
{
    if (_disposed || count == 0)
        return 0;

    if (!allocate())
        return -1;

    Ppmd8_Init(&_ppmd, _maxOrder, 0);
    _ppmd.Stream.In = &_in.base;

    if (Ppmd8_Init_RangeDec(&_ppmd) == 0)
        return -1;

    for (uint i = 0; i < count; i++) {
        const int symbol = Ppmd8_DecodeSymbol(&_ppmd);

        if (symbol < 0) // PPMD8_SYM_END or PPMD8_SYM_ERROR
            return -1;

        block[blkptr + i] = byte(symbol);    }

    return int(count);
}

}
