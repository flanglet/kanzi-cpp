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

#include <cstring>
#include <cstdio>
#include "Decompressor.hpp"
#include "../types.hpp"
#include "../Error.hpp"
#include "../io/IOException.hpp"
#include "../io/CompressedInputStream.hpp"
#include "../transform/TransformFactory.hpp"
#include "../entropy/EntropyDecoderFactory.hpp"


using namespace std;
using namespace kanzi;

/**
 *  Decompression context: encapsulates decompressor state (opaque: could change in future versions)
 */
struct dContext {
    kanzi::CompressedInputStream* pCis;
    size_t bufferSize;
    void* fis;
};


namespace kanzi {

   class ifstreambuf FINAL : public streambuf {
     public:
       ifstreambuf(FILE* file) : _file(file), _buffer(BUF_SIZE) {
          // gptr() = egptr() initially forces underflow() on first read
          setg(&_buffer[4], &_buffer[4], &_buffer[4]);
       }

     protected:
       // Override xsgetn to bypass the internal buffer on large reads, avoiding
       // repeated underflow()/fread() calls and double copies (FILE -> _buffer -> dst).
       virtual streamsize xsgetn(char* s, streamsize n) {
           streamsize total = 0;

           while (total < n) {
               const streamsize avail = egptr() - gptr();

               if (avail > 0) {
                   const streamsize toCopy = (n - total < avail) ? (n - total) : avail;
                   std::memcpy(s + total, gptr(), size_t(toCopy));
                   gbump(int(toCopy));
                   total += toCopy;

                   if (total == n)
                       return total;
               }

               const streamsize remaining = n - total;

               // Large read: fread directly into caller buffer to avoid double copy
               if (remaining >= streamsize(BUF_SIZE - 4)) {
                   const size_t got = fread(s + total, 1, size_t(remaining), _file);

                   if (got == 0)
                       return total;

                   const int putback = (got >= 4) ? 4 : int(got);
                   std::memcpy(&_buffer[4 - putback], s + total + got - putback, size_t(putback));
                   setg(&_buffer[4 - putback], &_buffer[4], &_buffer[4]);
                   return total + streamsize(got);
               }

               if (underflow() == EOF)
                   return total;
           }

           return total;
       }

       virtual int_type underflow() {
           if (gptr() < egptr())
               return traits_type::to_int_type(*gptr());

           // Preserve up to 4 characters for putback
           int putback = int(gptr() - eback());

           if (putback > 4) putback = 4;

           // Only move putback if > 0
           if (putback > 0) {
               std::memmove(&_buffer[4 - putback], gptr() - putback, size_t(putback));
           }

           // Read new data
           const int n = int(fread(&_buffer[4], 1, BUF_SIZE - 4, _file));

           if (n <= 0)
               return EOF;

           // Reset get pointers:
           //   eback = start of buffer (including putback area)
           //   gptr  = first new kanzi::byte
           //   egptr = end of new data
           setg(&_buffer[4 - putback], &_buffer[4], &_buffer[4] + n);
           return traits_type::to_int_type(*gptr());
       }

     private:
       static const int BUF_SIZE = 65536 + 4;
       FILE* _file;
       std::vector<char> _buffer;
   };

   class FileInputStream FINAL : public istream
   {
      private:
         ifstreambuf _buf;

      public:
         FileInputStream(FILE* file) : istream(nullptr), _buf(file) {
            rdbuf(&_buf);
         }
   };
}


// Create internal dContext and CompressedInputStream
KANZI_API int CDECL initDecompressor(struct dData* pData, FILE* src, struct dContext** pCtx) KANZI_NOEXCEPT
{
    if ((pData == nullptr) || (pCtx == nullptr) || (src == nullptr))
        return Error::ERR_INVALID_PARAM;

    // Validate buffer size (sanity check against huge allocations, e.g., > 2GB)
    if (pData->bufferSize > size_t(2) * 1024 * 1024 * 1024)
        return Error::ERR_INVALID_PARAM;

    dContext* dctx = nullptr;
    FileInputStream* fis = nullptr;

    try {
        if ((pData->headerless != 0) &&
            ((memchr(pData->transform, 0, sizeof(pData->transform)) == nullptr) ||
             (memchr(pData->entropy, 0, sizeof(pData->entropy)) == nullptr))) {
            return Error::ERR_INVALID_PARAM;
        }

        // Create decompression stream and context
        *pCtx = nullptr;
        fis = new FileInputStream(src);
        dctx = new dContext();
        dctx->pCis = nullptr;
        dctx->fis = nullptr;

        if (pData->headerless != 0) {
           // Headerless mode: process params
           string transform = TransformFactory<kanzi::byte>::getName(TransformFactory<kanzi::byte>::getType(pData->transform));
           string entropy = EntropyDecoderFactory::getName(EntropyDecoderFactory::getType(pData->entropy));

           // Validate sizes
           if ((transform.length() >= sizeof(pData->transform)) ||
               (entropy.length() >= sizeof(pData->entropy))) {
               delete fis;
               delete dctx;
               return Error::ERR_INVALID_PARAM;
           }

           memset(pData->transform, 0, sizeof(pData->transform));
           strncpy(pData->transform, transform.c_str(), sizeof(pData->transform) - 1);
           memset(pData->entropy, 0, sizeof(pData->entropy));
           strncpy(pData->entropy, entropy.c_str(), sizeof(pData->entropy) - 1);

           pData->blockSize = (pData->blockSize + 15) & -16;

           dctx->pCis = new CompressedInputStream(*fis, pData->jobs,
                                                  pData->entropy, pData->transform,
                                                  pData->blockSize, pData->checksum,
                                                  pData->originalSize,
#ifdef CONCURRENCY_ENABLED
                                                  nullptr,
#endif
                                                  true, pData->bsVersion);
        }
        else {
           dctx->pCis = new CompressedInputStream(*fis, pData->jobs);
        }

        dctx->bufferSize = pData->bufferSize;
        dctx->fis = fis;
        *pCtx = dctx;
    }
    catch (const exception&) {
        if (dctx != nullptr) {
            if (dctx->pCis != nullptr) {
               delete dctx->pCis;
               dctx->pCis = nullptr;
            }

            delete dctx;
            dctx = nullptr;
        }

        if (fis != nullptr) {
           delete fis;
           fis = nullptr;
        }

        return Error::ERR_CREATE_DECOMPRESSOR;
    }

    return 0;
}


KANZI_API int CDECL decompress(struct dContext* pCtx, unsigned char* dst,
                               size_t* inSize, size_t* outSize) KANZI_NOEXCEPT
{
    if ((pCtx == nullptr) || (outSize == nullptr)) {
        return Error::ERR_INVALID_PARAM;
    }

    if (*outSize > pCtx->bufferSize) {
         return Error::ERR_INVALID_PARAM;
    }

    if (*outSize == 0)
        return 0;

    if (dst == nullptr) {
        return Error::ERR_INVALID_PARAM;
    }

    if (inSize)
        *inSize = 0;

    CompressedInputStream* pCis = pCtx->pCis;

    if (pCis == nullptr) {
        *outSize = 0;
        return Error::ERR_INVALID_PARAM;
    }

    try {
        const uint64 r = pCis->getRead();
        pCis->read((char*)dst, std::streamsize(*outSize));

        if (pCis->bad() || (pCis->fail() && !pCis->eof())) {
            *outSize = 0;
            return Error::ERR_READ_FILE;
        }

        if (inSize)
            *inSize = size_t(pCis->getRead() - r);

        *outSize = size_t(pCis->gcount());
    }
    catch (const IOException& ioe) {
        *outSize = 0;
        return ioe.error();
    }
    catch (const exception&) {
        *outSize = 0;
        return Error::ERR_UNKNOWN;
    }

    return 0;
}

// Cleanup allocated internal data structures
KANZI_API int CDECL disposeDecompressor(struct dContext** ppCtx) KANZI_NOEXCEPT
{
    if ((ppCtx == nullptr) || (*ppCtx == nullptr))
        return Error::ERR_INVALID_PARAM;

    dContext* pCtx = *ppCtx;
    CompressedInputStream* pCis = static_cast<CompressedInputStream*>(pCtx->pCis);

    try {
        if (pCis != nullptr) {
            pCis->close();
            delete pCis;
            pCis = nullptr;
            pCtx->pCis = nullptr;
        }

        if (pCtx->fis != nullptr)
            delete (FileInputStream*)pCtx->fis;

        pCtx->fis = nullptr;
        delete pCtx;
        *ppCtx = nullptr;
    }
    catch (const IOException& ioe) {
        if (pCis != nullptr) {
            delete pCis;
            pCis = nullptr;
            pCtx->pCis = nullptr;
        }

        if (pCtx->fis != nullptr)
            delete (FileInputStream*)pCtx->fis;

        pCtx->fis = nullptr;
        delete pCtx;
        *ppCtx = nullptr;
        return ioe.error();
    }
    catch (const exception&) {
        if (pCis != nullptr) {
            delete pCis;
            pCtx->pCis = nullptr;
        }

        if (pCtx->fis != nullptr)
            delete (FileInputStream*)pCtx->fis;

        pCtx->fis = nullptr;
        delete pCtx;
        *ppCtx = nullptr;
        return Error::ERR_UNKNOWN;
    }

    return 0;
}

KANZI_API unsigned int CDECL getDecompressorVersion(void) KANZI_NOEXCEPT
{
    return  (KANZI_DECOMP_VERSION_MAJOR << 16) |
            (KANZI_DECOMP_VERSION_MINOR << 8)  |
             KANZI_DECOMP_VERSION_PATCH;
}
