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

#include "PPMdEncoder.hpp"
#include <cstdlib>
#include <cstring>

namespace kanzi {

const uint PPMdEncoder::DEFAULT_MEM_SIZE = 1 << 24; // 16 MB
const uint PPMdEncoder::DEFAULT_MAX_ORDER = 6;

// ---------- ISzAlloc implementation ----------

void* PPMdEncoder::SzAlloc(ISzAllocPtr /*p*/, size_t size)
{
    return malloc(size);
}

void PPMdEncoder::SzFree(ISzAllocPtr /*p*/, void* address)
{
    free(address);
}

// ---------- IByteOut implementation ----------
// OutStream.base is the first member, so casting IByteOutPtr to OutStream*
// is valid. From there we recover the PPMdEncoder.

void PPMdEncoder::ByteOut_Write(IByteOutPtr p, Byte b)
{
    OutStream* out = reinterpret_cast<OutStream*>(const_cast<IByteOut*>(p));
    out->encoder->_bitstream.writeBits(b, 8);
}

// ---------- Constructor / destructor ----------

PPMdEncoder::PPMdEncoder(OutputBitStream& bitstream, Context* ctx)
    : _bitstream(bitstream), _ctx(ctx), _disposed(false), _allocated(false)
{
    _maxOrder = DEFAULT_MAX_ORDER;

    if (ctx != nullptr) {
        _maxOrder = uint(ctx->getInt("ppmdMaxOrder", int(DEFAULT_MAX_ORDER)));

        // Auto-derive memory from block size when not explicitly set.
        // PPMd context storage typically needs ~4x the input size for
        // text/log data at order 6. Use blockSize * 4 as default.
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

    _alloc.Alloc = &PPMdEncoder::SzAlloc;
    _alloc.Free = &PPMdEncoder::SzFree;
    _out.base.Write = &PPMdEncoder::ByteOut_Write;
    _out.encoder = this;
}

PPMdEncoder::~PPMdEncoder()
{
    dispose();
}

void PPMdEncoder::dispose()
{
    if (_disposed)
        return;

    release();
    _disposed = true;
}

bool PPMdEncoder::allocate()
{
    if (_allocated)
        return true;

    if (Ppmd8_Alloc(&_ppmd, _memSize, &_alloc) == 0)
        return false;

    _allocated = true;
    return true;
}

void PPMdEncoder::release()
{
    if (_allocated) {
        Ppmd8_Free(&_ppmd, &_alloc);
        _allocated = false;
    }
}

// ---------- Encode ----------

int PPMdEncoder::encode(const byte block[], uint blkptr, uint count)
{
    if (_disposed || count == 0)
        return 0;

    if (!allocate())
        return -1;

    Ppmd8_Init(&_ppmd, _maxOrder, 0);
    _ppmd.Stream.Out = &_out.base;
    Ppmd8_Init_RangeEnc(&_ppmd);

    for (uint i = 0; i < count; i++)
        Ppmd8_EncodeSymbol(&_ppmd, int(block[blkptr + i]));

    Ppmd8_Flush_RangeEnc(&_ppmd);

    return int(count);
}

}
