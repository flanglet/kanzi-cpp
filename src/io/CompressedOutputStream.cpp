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
#include <sstream>
#include <stdio.h>
#include "CompressedOutputStream.hpp"
#include "IOException.hpp"
#include "../Error.hpp"
#include "../Magic.hpp"
#include "../entropy/EntropyEncoderFactory.hpp"
#include "../entropy/EntropyUtils.hpp"
#include "../transform/TransformFactory.hpp"
#include "../util/fixedbuf.hpp"

using namespace kanzi;
using namespace std;

const int CompressedOutputStream::BITSTREAM_TYPE = 0x4B414E5A; // "KANZ"
const int CompressedOutputStream::BITSTREAM_FORMAT_VERSION = 8;
const int CompressedOutputStream::DEFAULT_BUFFER_SIZE = 256 * 1024;
const kanzi::byte CompressedOutputStream::COPY_BLOCK_MASK = kanzi::byte(0x80);
const kanzi::byte CompressedOutputStream::TRANSFORMS_MASK = kanzi::byte(0x10);
const int CompressedOutputStream::MIN_BITSTREAM_BLOCK_SIZE = 1024;
const int CompressedOutputStream::MAX_BITSTREAM_BLOCK_SIZE = 1024 * 1024 * 1024;
const int CompressedOutputStream::SMALL_BLOCK_SIZE = 15;
const int CompressedOutputStream::CANCEL_TASKS_ID = -1;
const int CompressedOutputStream::MAX_CONCURRENCY = 64;


CompressedOutputStream::CompressedOutputStream(OutputStream& os,
                   int tasks,
                   const string& entropy,
                   const string& transform,
                   int blockSize,
                   int checksum,
                   uint64 fileSize,
#ifdef CONCURRENCY_ENABLED
                   ThreadPool* pool,
#endif
                   bool headerless)
    : OutputStream(os.rdbuf())
{
#ifdef CONCURRENCY_ENABLED
    if ((tasks <= 0) || (tasks > MAX_CONCURRENCY)) {
        stringstream ss;
        ss << "The number of jobs must be in [1.." << MAX_CONCURRENCY << "], got " << tasks;
        throw invalid_argument(ss.str());
    }

    _pool = pool; // can be null
#else
    if (tasks != 1)
        throw invalid_argument("The number of jobs is limited to 1 in this version");
#endif

    if (blockSize > MAX_BITSTREAM_BLOCK_SIZE) {
        std::stringstream ss;
        ss << "The block size must be at most " << (MAX_BITSTREAM_BLOCK_SIZE >> 20) << " MB";
        throw invalid_argument(ss.str());
    }

    if (blockSize < MIN_BITSTREAM_BLOCK_SIZE) {
        std::stringstream ss;
        ss << "The block size must be at least " << MIN_BITSTREAM_BLOCK_SIZE;
        throw invalid_argument(ss.str());
    }

    if ((blockSize & -16) != blockSize)
        throw invalid_argument("The block size must be a multiple of 16");

    _blockId = 0;
    _inputBlockId = 0;
    _bufferId = 0;
    _blockSize = blockSize;
    _bufferThreshold = blockSize;
    _inputSize = fileSize;
    const int nbBlocks = (_inputSize == 0) ? 0 : int((_inputSize + int64(blockSize - 1)) / int64(blockSize));
    _nbInputBlocks = min(nbBlocks, MAX_CONCURRENCY);
    _headless = headerless;
    _initialized = 0;
    _closed = 0;
    _allocator = nullptr;
    _entropyType = EntropyEncoderFactory::getType(entropy.c_str());
    _transformType = TransformFactory<kanzi::byte>::getType(transform.c_str());

    if ((checksum != 0) && (checksum != 32) && (checksum != 64))
        throw invalid_argument("The block checksum size must be 0, 32 or 64");

    _jobs = tasks;
    _ctx.putInt("blockSize", _blockSize);
    _ctx.putInt("checksum", checksum);
    _ctx.putString("entropy", entropy);
    _ctx.putString("transform", transform);
    _ctx.putInt("bsVersion", BITSTREAM_FORMAT_VERSION);

#ifdef CONCURRENCY_ENABLED
    _futures.resize(_jobs);
#endif

    _jobsPerTask.resize(_jobs);

    // Assign optimal number of tasks and jobs per task (if the number of blocks is available)
    if (_jobs > 1) {
        // Limit the number of tasks if there are fewer blocks that _jobs
        // It allows more jobs per task and reduces memory usage.
        int nbTasks = (_nbInputBlocks != 0) ? min(_nbInputBlocks, _jobs) : _jobs;
        Global::computeJobsPerTask(&_jobsPerTask[0], _jobs, nbTasks);
    }
    else {
        _jobsPerTask[0] = 1;
    }

    initResources(os, checksum);
}

CompressedOutputStream::CompressedOutputStream(OutputStream& os, Context& ctx, bool headerless)
    : OutputStream(os.rdbuf())
    , _ctx(ctx)
{
    int tasks = ctx.getInt("jobs", 1);

#ifdef CONCURRENCY_ENABLED
    if ((tasks <= 0) || (tasks > MAX_CONCURRENCY)) {
        stringstream ss;
        ss << "The number of jobs must be in [1.." << MAX_CONCURRENCY << "], got " << tasks;
        throw invalid_argument(ss.str());
    }

    _pool = _ctx.getPool(); // can be null
#else
    if (tasks != 1)
        throw invalid_argument("The number of jobs is limited to 1 in this version");
#endif

    int blockSize = ctx.getInt("blockSize");

    if (blockSize > MAX_BITSTREAM_BLOCK_SIZE) {
        std::stringstream ss;
        ss << "The block size must be at most " << (MAX_BITSTREAM_BLOCK_SIZE >> 20) << " MB";
        throw invalid_argument(ss.str());
    }

    if (blockSize < MIN_BITSTREAM_BLOCK_SIZE) {
        std::stringstream ss;
        ss << "The block size must be at least " << MIN_BITSTREAM_BLOCK_SIZE;
        throw invalid_argument(ss.str());
    }

    if ((blockSize & -16) != blockSize)
        throw invalid_argument("The block size must be a multiple of 16");

    _inputSize = ctx.getLong("fileSize", 0);
    const int nbBlocks = (_inputSize == 0) ? 0 : int((_inputSize + int64(blockSize - 1)) / int64(blockSize));
    _nbInputBlocks = min(nbBlocks, MAX_CONCURRENCY);
    _jobs = tasks;
    _blockId = 0;
    _inputBlockId = 0;
    _bufferId = 0;
    _blockSize = blockSize;
    _bufferThreshold = blockSize;
    _initialized = 0;
    _closed = 0;
    _headless = headerless;
    _allocator = _ctx.getAllocator();
    _ctx.putInt("bsVersion", BITSTREAM_FORMAT_VERSION);
    string entropyCodec = ctx.getString("entropy");
    string transform = ctx.getString("transform");
    _entropyType = EntropyEncoderFactory::getType(entropyCodec.c_str());
    _transformType = TransformFactory<kanzi::byte>::getType(transform.c_str());
    int checksum = ctx.getInt("checksum", 0);

    if ((checksum != 0) && (checksum != 32) && (checksum != 64))
        throw invalid_argument("The block checksum size must be 0, 32 or 64");

#ifdef CONCURRENCY_ENABLED
    _futures.resize(_jobs);
#endif

    _jobsPerTask.resize(_jobs);

    // Assign optimal number of tasks and jobs per task (if the number of blocks is available)
    if (_jobs > 1) {
        // Limit the number of tasks if there are fewer blocks that _jobs
        // It allows more jobs per task and reduces memory usage.
        int nbTasks = (_nbInputBlocks != 0) ? min(_nbInputBlocks, _jobs) : _jobs;
        Global::computeJobsPerTask(&_jobsPerTask[0], _jobs, nbTasks);
    }
    else {
        _jobsPerTask[0] = 1;
    }

    initResources(os, checksum);
}

void CompressedOutputStream::initResources(OutputStream& os, int checksum)
{
    _buffers = nullptr;
    _obs = nullptr;
    _hasher32 = nullptr;
    _hasher64 = nullptr;

    try {
        if (checksum == 32)
            _hasher32 = new XXHash32(BITSTREAM_TYPE);
        else if (checksum == 64)
            _hasher64 = new XXHash64(BITSTREAM_TYPE);

        _buffers = new SliceArray<kanzi::byte>*[2 * _jobs]();

        for (int i = 0; i < 2 * _jobs; i++)
            _buffers[i] = new SliceArray<kanzi::byte>(nullptr, 0, 0);

        // Allocate first buffer and add padding for incompressible blocks.
        // If input size is known and smaller than _blockSize, avoid over-allocating.
        const int initSize = ((_inputSize > 0) && (_inputSize < int64(_blockSize))) ? int(_inputSize) : _blockSize;
        const int bufSize = max(initSize + (initSize >> 3), DEFAULT_BUFFER_SIZE);
        SliceArray<kanzi::byte>::ensureCapacity(*_buffers[0], bufSize, _allocator);

        _obs = new DefaultOutputBitStream(os, DEFAULT_BUFFER_SIZE);

        _skipBlocks = _ctx.getInt("skipBlocks", 0);
        _verbosity = _ctx.getInt("verbosity", 0);
        _dataType = _ctx.getInt("dataType", Global::UNDEFINED);
        _taskCtxs.clear();
        _taskCtxs.reserve(_jobs);

        for (int i = 0; i < _jobs; i++) {
            Context c(_ctx);
            c.putInt("jobs", _jobsPerTask[i]);
#if (__cplusplus >= 201103L) || (defined(_MSVC_LANG) && _MSVC_LANG >= 201103L)
            _taskCtxs.push_back(std::move(c));
#else
            _taskCtxs.push_back(c);
#endif
        }
    }
    catch (...) {
        releaseResources();
        throw;
    }
}

void CompressedOutputStream::releaseResources()
{
    if (_buffers != nullptr) {
        for (int i = 0; i < 2 * _jobs; i++) {
            if (_buffers[i] != nullptr) {
                SliceArray<kanzi::byte>::releaseBuffer(*_buffers[i], _allocator);
                delete _buffers[i];
            }
        }

        delete[] _buffers;
    }

    delete _obs;
    delete _hasher32;
    delete _hasher64;
}

CompressedOutputStream::~CompressedOutputStream()
{
    try {
        close();
    }
    catch (const exception&) {
        // Ignore and continue
    }

    releaseResources();
}

void CompressedOutputStream::writeHeader()
{
    if ((_headless == true) || (EXCHANGE_ATOMIC(_initialized, 1) == 1))
        return;

    if (_obs->writeBits(BITSTREAM_TYPE, 32) != 32)
        throw IOException("Cannot write bitstream type to header", Error::ERR_WRITE_FILE);

    if (_obs->writeBits(BITSTREAM_FORMAT_VERSION, 4) != 4)
        throw IOException("Cannot write bitstream version to header", Error::ERR_WRITE_FILE);

    uint ckSize = 0;

    if (_hasher32 != nullptr)
        ckSize = 1;
    else if (_hasher64 != nullptr)
        ckSize = 2;

    if (_obs->writeBits(ckSize, 2) != 2)
        throw IOException("Cannot write block checksum size to header", Error::ERR_WRITE_FILE);

    if (_obs->writeBits(_entropyType, 5) != 5)
        throw IOException("Cannot write entropy type to header", Error::ERR_WRITE_FILE);

    if (_obs->writeBits(_transformType, 48) != 48)
        throw IOException("Cannot write transform types to header", Error::ERR_WRITE_FILE);

    if (_obs->writeBits(_blockSize >> 4, 28) != 28)
        throw IOException("Cannot write block size to header", Error::ERR_WRITE_FILE);

    // _inputSize not provided or >= 2^48 -> 0, <2^16 -> 1, <2^32 -> 2, <2^48 -> 3
    const uint szMask = ((_inputSize == 0) || (_inputSize >= (int64(1) << 48))) ? 0
        : (Global::log2(uint64(_inputSize)) >> 4) + 1;

    if (_obs->writeBits(szMask, 2) != 2)
        throw IOException("Cannot write size of input to header", Error::ERR_WRITE_FILE);

    if (szMask != 0) {
        if (_obs->writeBits(_inputSize, 16 * szMask) != 16 * szMask)
            throw IOException("Cannot write size of input to header", Error::ERR_WRITE_FILE);
    }

    const uint64 padding = 0;

    if (_obs->writeBits(padding, 15) != 15)
        throw IOException("Cannot write padding to header", Error::ERR_WRITE_FILE);

    uint32 seed = 0x01030507 * BITSTREAM_FORMAT_VERSION; // no const to avoid VS2008 warning
    const uint32 HASH = 0x1E35A7BD;
    uint32 cksum = HASH * seed;
    cksum = CompressedOutputStream::mix32(cksum, HASH, ckSize);
    cksum = CompressedOutputStream::mix32(cksum, HASH, uint32(_entropyType));
    cksum = CompressedOutputStream::mix32(cksum, HASH, uint32(_transformType >> 32));
    cksum = CompressedOutputStream::mix32(cksum, HASH, uint32(_transformType));
    cksum = CompressedOutputStream::mix32(cksum, HASH, uint32(_blockSize));

    if (szMask != 0) {
        cksum = CompressedOutputStream::mix32(cksum, HASH, uint32(_inputSize >> 32));
        cksum = CompressedOutputStream::mix32(cksum, HASH, uint32(_inputSize));
    }

    cksum = (cksum >> 23) ^ (cksum >> 3);

    if (_obs->writeBits(uint64(cksum & 0xFFFFFFu), 24) != 24)
        throw IOException("Cannot write checksum to header", Error::ERR_WRITE_FILE);
}

bool CompressedOutputStream::addListener(Listener<Event>& bl)
{
    _listeners.push_back(&bl);
    return true;
}

bool CompressedOutputStream::removeListener(Listener<Event>& bl)
{
    std::vector<Listener<Event>*>::iterator it = find(_listeners.begin(), _listeners.end(), &bl);

    if (it == _listeners.end())
        return false;

    _listeners.erase(it);
    return true;
}

ostream& CompressedOutputStream::write(const char* data, streamsize length)
{
    if (length < 0)
       throw IOException("Invalid buffer size");

    streamsize off = 0;
    streamsize remaining = length;

    while (remaining > 0) {
        const streamsize lenChunk = min(remaining, streamsize(_bufferThreshold - _buffers[_bufferId]->_index));

        if (lenChunk > 0) {
            if (_buffers[_bufferId]->_index + int(lenChunk) > _buffers[_bufferId]->_length) {
                const int bufSize = max(_blockSize + (_blockSize >> 3), DEFAULT_BUFFER_SIZE);
                SliceArray<kanzi::byte>::growBuffer(*_buffers[_bufferId], bufSize, _allocator);
            }

            memcpy(&_buffers[_bufferId]->_array[_buffers[_bufferId]->_index], &data[off], size_t(lenChunk));
            _buffers[_bufferId]->_index += int(lenChunk);
            off += lenChunk;
            remaining -= lenChunk;

            if (_buffers[_bufferId]->_index >= _bufferThreshold) {
                processBuffer();
            }
        }
        else {
            // Handle full buffer / closed stream
            processBuffer();
        }
    }

    return *this;
}


void CompressedOutputStream::close()
{
    if (LOAD_ATOMIC(_closed) == 1)
        return;

    string errMsg;
    int errCode = Error::ERR_WRITE_FILE;

    try {
        // Submit the last partial block (if any)
        submitBlock();

#ifdef CONCURRENCY_ENABLED
        // Wait for ALL pending tasks to complete
        for (int i = 0; i < _jobs; i++) {
            if (_futures[i].valid()) {
                try {
                    EncodingTaskResult res = _futures[i].get();

                    // Keep the first real worker error. Later tasks may only
                    // report cancellation or a secondary cleanup failure.
                    if ((res._error != 0) && (errMsg == "")) {
                        errMsg = res._msg;
                        errCode = res._error;
                    }
                }
                catch (const exception& e) {
                    if (errMsg == "") {
                        errMsg = e.what();
                        errCode = Error::ERR_PROCESS_BLOCK;
                    }
                }
                catch (...) {
                    if (errMsg == "") {
                        errMsg = "Unknown asynchronous block processing error";
                        errCode = Error::ERR_PROCESS_BLOCK;
                    }
                }
            }
        }
#endif

        if (errMsg == "") {
            // Write last block: length-3 (0) and 0 bits
            _obs->writeBits(uint64(0), 5);
            _obs->writeBits(uint64(0), 3);
            _obs->close();
        }
    }
    catch (const IOException& e) {
        setstate(ios::badbit);
        errMsg = e.what();
        errCode = e.error();
    }
    catch (const exception& e) {
        setstate(ios::badbit);
        errMsg = e.what();
    }
    catch (...) {
        setstate(ios::badbit);
        errMsg = "Unknown compressed stream error";
        errCode = Error::ERR_WRITE_FILE;
    }

    if (errMsg != "")
        setstate(ios::badbit);

    STORE_ATOMIC(_closed, 1);

    // Force subsequent writes to trigger submitBlock immediately
    _bufferThreshold = 0;

    // Release resources
    for (int i = 0; i < 2 * _jobs; i++) {
        SliceArray<kanzi::byte>::releaseBuffer(*_buffers[i], _allocator);
        _buffers[i]->_index = 0;
    }

    if (errMsg != "")
       throw IOException(errMsg, errCode);

    setstate(ios::eofbit);
}


void CompressedOutputStream::processBuffer()
{
    submitBlock();
    _bufferId = (_bufferId + 1) % _jobs;

#ifdef CONCURRENCY_ENABLED
    if (_futures[_bufferId].valid()) {
        try {
            EncodingTaskResult res = _futures[_bufferId].get();

            if (res._error != 0) {
                throw IOException(res._msg, res._error);
            }
        }
        catch (...) {
            // Do not let another worker access buffers or the shared bitstream
            // after the caller starts destroying this stream.
            drainTasks();
            throw;
        }
    }
#endif

    const int bufSize = max(_blockSize + (_blockSize >> 3), DEFAULT_BUFFER_SIZE);

    if (_buffers[_bufferId]->_length < bufSize)
        SliceArray<kanzi::byte>::ensureCapacity(*_buffers[_bufferId], bufSize, _allocator);

    _buffers[_bufferId]->_index = 0;
}


#ifdef CONCURRENCY_ENABLED
void CompressedOutputStream::drainTasks() noexcept
{
    for (int i = 0; i < _jobs; i++) {
        if (_futures[i].valid()) {
            try {
                _futures[i].get();
            }
            catch (...) {
                // The caller already has the primary error. The purpose of
                // this method is to complete every worker before teardown.
            }
        }
    }
}
#endif


void CompressedOutputStream::submitBlock()
{
    if (LOAD_ATOMIC(_closed) == 1)
        throw IOException("Stream closed", Error::ERR_WRITE_FILE);

    writeHeader(); // Ensure header is written before first block processing

    const int dataLength = _buffers[_bufferId]->_index;

    if (dataLength == 0)
        return;

    // Increment input block counter (1-based for the Task logic)
    _inputBlockId++;

    EncodingTaskParams params;
    params._blockId = _inputBlockId;
    params._blockLength = dataLength;
    params._tType = _transformType;
    params._eType = _entropyType;
    params._skipBlocks = _skipBlocks;
    params._verbosity = _verbosity;
    params._dataType = _dataType;

    // Prepare the buffer for processing
    _buffers[_bufferId]->_index = 0;

    // Create the task
    // Note: Input is _buffers[_bufferId], Output is _buffers[_jobs + _bufferId]
#ifdef CONCURRENCY_ENABLED
    std::shared_ptr<EncodingTask<EncodingTaskResult>> safeTask =
        std::make_shared<EncodingTask<EncodingTaskResult>>(
            _buffers[_bufferId],
            _buffers[_jobs + _bufferId],
            _obs, _hasher32, _hasher64,
            &_blockMutex, &_blockCondition,
            &_blockId, _listeners, &_taskCtxs[_bufferId], params);

    auto taskWrapper = [safeTask]() {
        return safeTask->run();
    };

    if (_pool == nullptr) {
        _futures[_bufferId] = std::async(std::launch::async, taskWrapper);
    }
    else {
        // REQUIRES: Pool size > Number of concurrent tasks to avoid deadlock
        _futures[_bufferId] = _pool->schedule(taskWrapper);
    }
#else
    // Synchronous fallback
    EncodingTask<EncodingTaskResult> task(
        _buffers[_bufferId],
        _buffers[_jobs + _bufferId],
        _obs, _hasher32, _hasher64,
        &_blockId, _listeners, &_taskCtxs[_bufferId], params);
    EncodingTaskResult res = task.run();

    if (res._error != 0)
        throw IOException(res._msg, res._error);
#endif
}

ostream& CompressedOutputStream::put(char c)
{
    try {
        if (_buffers[_bufferId]->_index >= _bufferThreshold)
            processBuffer();

        if (_buffers[_bufferId]->_index >= _buffers[_bufferId]->_length) {
            const int bufSize = max(_blockSize + (_blockSize >> 3), DEFAULT_BUFFER_SIZE);
            SliceArray<kanzi::byte>::growBuffer(*_buffers[_bufferId], bufSize, _allocator);
        }

        _buffers[_bufferId]->_array[_buffers[_bufferId]->_index++] = kanzi::byte(c);
        return *this;
    }
    catch (const IOException&) {
        try {
            setstate(ios::badbit);
        }
        catch (const ios_base::failure&) {
            // Keep the original error code even if badbit is in the exception mask.
        }

        throw;
    }
    catch (const exception& e) {
        setstate(std::ios::badbit);
        throw std::ios_base::failure(e.what());
    }
}

void CompressedOutputStream::notifyListeners(vector<Listener<Event>*>& listeners, const Event& evt)
{
    for (vector<Listener<Event>*>::iterator it = listeners.begin(); it != listeners.end(); ++it)
        (*it)->processEvent(evt);
}

template <class T>
EncodingTask<T>::EncodingTask(SliceArray<kanzi::byte>* iBuffer, SliceArray<kanzi::byte>* oBuffer,
    DefaultOutputBitStream* obs, XXHash32* hasher32, XXHash64* hasher64,
#ifdef CONCURRENCY_ENABLED
    std::mutex* blockMutex, std::condition_variable* blockCondition,
#endif
    atomic_int_t* processedBlockId, vector<Listener<Event>*>& listeners,
    Context* pCtx, const EncodingTaskParams& params)
    : _obs(obs)
    , _listeners(listeners)
    , _pCtx(pCtx)
    , _params(params)
{
    _data = iBuffer;
    _buffer = oBuffer;
    _hasher32 = hasher32;
    _hasher64 = hasher64;
#ifdef CONCURRENCY_ENABLED
    _blockMutex = blockMutex;
    _blockCondition = blockCondition;
#endif
    _processedBlockId = processedBlockId;
}

template <class T>
void EncodingTask<T>::storeProcessedBlockId(int value)
{
#ifdef CONCURRENCY_ENABLED
    {
        std::lock_guard<std::mutex> lock(*_blockMutex);
        STORE_ATOMIC(*_processedBlockId, value);
    }

    _blockCondition->notify_all();
#else
    STORE_ATOMIC(*_processedBlockId, value);
#endif
}

template <class T>
void EncodingTask<T>::fetchAddProcessedBlockId()
{
#ifdef CONCURRENCY_ENABLED
    {
        std::lock_guard<std::mutex> lock(*_blockMutex);

        if (LOAD_ATOMIC(*_processedBlockId) != CompressedOutputStream::CANCEL_TASKS_ID)
            FETCH_ADD_ATOMIC(*_processedBlockId, 1);
    }

    _blockCondition->notify_all();
#else
    if (LOAD_ATOMIC(*_processedBlockId) != CompressedOutputStream::CANCEL_TASKS_ID)
        FETCH_ADD_ATOMIC(*_processedBlockId, 1);
#endif
}

// Encode mode + transformed entropy coded data
// mode | 0b1yy0xxxx => raw copy block
//      | 0b1yy1xxxx => transformed copy block (version >= 7)
//      | 0b0yy00000 => size(size(block))-1
//  case 4 transforms or less
//      | 0b0001xxxx => transform sequence skip flags (1 means skip)
//  case more than 4 transforms
//      | 0b0yy00000 0bxxxxxxxx => transform sequence skip flags in next kanzi::byte (1 means skip)
template <class T>
T EncodingTask<T>::run()
{
    const int blockId = _params._blockId;
    const int blockLength = _params._blockLength;
    TransformSequence<kanzi::byte>* transform = nullptr;
    EntropyEncoder* ee = nullptr;

    try {
        if (blockLength == 0) {
            // Last block (only block with 0 length)
            fetchAddProcessedBlockId();
            return T(blockId, 0, "Success");
        }

        kanzi::byte mode = kanzi::byte(0);
        int postTransformLength = blockLength;
        uint64 checksum = 0;
        uint64 tType = _params._tType;
        short eType = _params._eType;
        Event::HashType hashType = Event::NO_HASH;
        WallTimer timer;

        // Compute block checksum
        if (_hasher32 != nullptr) {
            checksum = _hasher32->hash(&_data->_array[_data->_index], blockLength);
            hashType = Event::SIZE_32;
        }
        else if (_hasher64 != nullptr) {
            checksum = _hasher64->hash(&_data->_array[_data->_index], blockLength);
            hashType = Event::SIZE_64;
        }

        if (_listeners.size() > 0) {
            // Notify before transform
            Event evt(Event::BEFORE_TRANSFORM, blockId,
                int64(blockLength), timer.getCurrentTime(), checksum, hashType);
            CompressedOutputStream::notifyListeners(_listeners, evt);
        }

        if (blockLength <= CompressedOutputStream::SMALL_BLOCK_SIZE) {
            tType = TransformFactory<kanzi::byte>::NONE_TYPE;
            eType = EntropyEncoderFactory::NONE_TYPE;
            mode |= CompressedOutputStream::COPY_BLOCK_MASK;
        }
        else {
            if (_params._skipBlocks != 0) {
                bool skip = Magic::isCompressed(Magic::getType(&_data->_array[_data->_index]));

                if (skip == false) {
                    uint histo[256] = { 0 };
                    Global::computeHistogram(&_data->_array[_data->_index], blockLength, histo);
                    const int entropy = Global::computeOrder0Entropy1024(blockLength, histo);
                    skip = entropy >= EntropyUtils::INCOMPRESSIBLE_THRESHOLD;
                    //_pCtx->putString("histo0", toString(histo, 256));
                }

                if (skip == true) {
                    tType = TransformFactory<kanzi::byte>::NONE_TYPE;
                    eType = EntropyEncoderFactory::NONE_TYPE;
                    mode |= CompressedOutputStream::COPY_BLOCK_MASK;
                }
            }
        }

        _pCtx->putInt("size", blockLength);
        _pCtx->putInt("dataType", _params._dataType);
        transform = TransformFactory<kanzi::byte>::newTransform(*_pCtx, tType);
        const int requiredSize = transform->getMaxEncodedLength(blockLength);

        if (blockLength >= 4) {
           uint magic = Magic::getType(&_data->_array[_data->_index]);

           if (Magic::isCompressed(magic) == true)
               _pCtx->putInt("dataType", Global::BIN);
           else if (Magic::isMultimedia(magic) == true)
               _pCtx->putInt("dataType", Global::MULTIMEDIA);
           else if (Magic::isExecutable(magic) == true)
               _pCtx->putInt("dataType", Global::EXE);
        }

        SliceArray<kanzi::byte>::ensureCapacity(*_buffer, requiredSize, _pCtx->getAllocator());

        // Forward transform (ignore error, encode skipFlags)
        // _data->_length is at least blockLength
        _buffer->_index = 0;
        transform->forward(*_data, *_buffer, blockLength);
        const int nbTransforms = transform->getNbTransforms();
        const kanzi::byte skipFlags = transform->getSkipFlags();
        deleteAndNull(transform);
        postTransformLength = _buffer->_index;

        if (postTransformLength < 0) {
            storeProcessedBlockId(CompressedOutputStream::CANCEL_TASKS_ID);
            return T(blockId, Error::ERR_WRITE_FILE, "Invalid transform size");
        }

        _pCtx->putInt("size", postTransformLength);
        const int dataSize = (postTransformLength < 256) ? 1 : (Global::_log2(uint32(postTransformLength)) >> 3) + 1;

        if (dataSize > 4) {
            storeProcessedBlockId(CompressedOutputStream::CANCEL_TASKS_ID);
            return T(blockId, Error::ERR_WRITE_FILE, "Invalid block data length");
        }

        // Record size of 'block size' - 1 in bytes
        mode |= kanzi::byte(((dataSize - 1) & 0x03) << 5);

        // Binary entropy codecs reject blocks at or above 1 GiB. The
        // transformed-copy representation can preserve the transformed data
        // without passing it through entropy coding.
        bool transformedCopy = false;

        if ((mode & CompressedOutputStream::COPY_BLOCK_MASK) == kanzi::byte(0)) {
            if (uint(postTransformLength) >= uint(CompressedOutputStream::MAX_BITSTREAM_BLOCK_SIZE)) {
                transformedCopy = true;
                mode |= CompressedOutputStream::COPY_BLOCK_MASK |
                    CompressedOutputStream::TRANSFORMS_MASK;
            }
        }

        if (_listeners.size() > 0) {
            // Notify after transform
            Event evt(Event::AFTER_TRANSFORM, blockId,
                int64(postTransformLength), timer.getCurrentTime(), checksum, hashType);
            CompressedOutputStream::notifyListeners(_listeners, evt);
        }

        const int bufSize = max(CompressedOutputStream::DEFAULT_BUFFER_SIZE,
                                max(postTransformLength + 64, blockLength + (blockLength >> 3)));

        if (_data->_length < bufSize) {
            // Rare case where the transform expanded the input or
            // entropy coder may expand size.
            SliceArray<kanzi::byte>::ensureCapacity(*_data, bufSize, _pCtx->getAllocator());
        }

        _data->_index = 0;
        growable_ofixedbuf buf(_data, _pCtx->getAllocator());
        ostream os(&buf);
        const uint obsBufSize = min(uint(16384), max(uint(1024), (uint(postTransformLength) + 64u + 7u) & ~7u));
        DefaultOutputBitStream obs(os, obsBufSize);

        // Write block 'header' (mode + compressed length)
        kanzi::byte headerSkipFlags = skipFlags;

        if (transformedCopy == true) {
            if (nbTransforms <= 4) {
                mode |= kanzi::byte(skipFlags >> 4);
                headerSkipFlags = (mode << 4) | kanzi::byte(0x0F);
            }
            else {
                headerSkipFlags = skipFlags;
            }

            obs.writeBits(uint64(mode), 8);

            if (nbTransforms > 4)
                obs.writeBits(uint64(skipFlags), 8);
        }
        else if (((mode & CompressedOutputStream::COPY_BLOCK_MASK) != kanzi::byte(0)) || (nbTransforms <= 4)) {
            mode |= kanzi::byte(skipFlags >> 4);

            if ((mode & CompressedOutputStream::COPY_BLOCK_MASK) != kanzi::byte(0))
                headerSkipFlags = kanzi::byte(0);
            else
                headerSkipFlags = (mode << 4) | kanzi::byte(0x0F);

            obs.writeBits(uint64(mode), 8);
        }
        else {
            mode |= CompressedOutputStream::TRANSFORMS_MASK;
            obs.writeBits(uint64(mode), 8);
            obs.writeBits(uint64(skipFlags), 8);
        }

        obs.writeBits(postTransformLength, 8 * dataSize);
        // Reserve the block header checksum byte. The encoded block length is
        // only known after entropy coding, so patch this byte once the complete
        // temporary block has been written.
        uint headerChecksumIndex = uint(1 + dataSize);

        if (((mode & CompressedOutputStream::TRANSFORMS_MASK) != kanzi::byte(0)) && (nbTransforms > 4))
            headerChecksumIndex++;

        obs.writeBits(uint64(0), 8);

        // Write checksum
        if (_hasher32 != nullptr)
            obs.writeBits(checksum, 32);
        else if (_hasher64 != nullptr)
            obs.writeBits(checksum, 64);

        if (_listeners.size() > 0) {
            // Notify before entropy
            Event evt(Event::BEFORE_ENTROPY, blockId,
                int64(postTransformLength), timer.getCurrentTime(), checksum, hashType);
            CompressedOutputStream::notifyListeners(_listeners, evt);
        }

        uint64 written = 0;

        if (transformedCopy == true) {
            // Entropy coding is unavailable for this transformed block. Keep
            // the transformed bytes and let the decoder reverse the transforms.
            for (uint n = 0, remaining = uint(postTransformLength); remaining > 0; ) {
                const uint chunk = min(remaining, uint(1) << 27);
                obs.writeBits(&_buffer->_array[n], 8 * chunk);
                n += chunk;
                remaining -= chunk;
            }

            obs.close();
            written = obs.written();
        }
        else {
            // Each block is encoded separately
            // Rebuild the entropy encoder to reset block statistics
            ee = EntropyEncoderFactory::newEncoder(obs, *_pCtx, eType);

            // Entropy encode block
            if (ee->encode(_buffer->_array, 0, postTransformLength) != postTransformLength) {
                try {
                    deleteAndNull(ee);
                }
                catch (...) {
                }

                storeProcessedBlockId(CompressedOutputStream::CANCEL_TASKS_ID);
                return T(blockId, Error::ERR_PROCESS_BLOCK, "Entropy coding failed");
            }

            // Dispose before processing statistics (may write to the bitstream)
            ee->dispose();
            deleteAndNull(ee);
            obs.close();
            written = obs.written();
        }

        // If not a copy block, check if entropy expanded the transformed block
        if ((mode & CompressedOutputStream::COPY_BLOCK_MASK) == kanzi::byte(0)) {
            const uint64 rawPayloadBytes = uint64(postTransformLength);
            const uint64 entropyPayloadBytes = (written + 7) >> 3;

            // If entropy coding expanded the block, rebuild the temporary payload as
            // a "transformed copy" block. This keeps the transform gains while
            // bypassing the entropy coder for pathological cases.
            if (rawPayloadBytes < entropyPayloadBytes) {
                _data->_index = 0;
                growable_ofixedbuf copyBuf(_data, _pCtx->getAllocator());
                ostream copyOs(&copyBuf);
                DefaultOutputBitStream copyObs(copyOs, obsBufSize);
                kanzi::byte copyMode = kanzi::byte(mode | CompressedOutputStream::COPY_BLOCK_MASK |
                    CompressedOutputStream::TRANSFORMS_MASK);

                copyObs.writeBits(uint64(copyMode), 8);

                if (nbTransforms > 4)
                    copyObs.writeBits(uint64(skipFlags), 8);

                copyObs.writeBits(postTransformLength, 8 * dataSize);
                headerChecksumIndex = uint(1 + dataSize);

                if (nbTransforms > 4) {
                    headerChecksumIndex++;
                    headerSkipFlags = skipFlags;
                }
                else {
                    headerSkipFlags = (copyMode << 4) | kanzi::byte(0x0F);
                }

                copyObs.writeBits(uint64(0), 8);

                if (_hasher32 != nullptr)
                    copyObs.writeBits(checksum, 32);
                else if (_hasher64 != nullptr)
                    copyObs.writeBits(checksum, 64);

                // Reuse the post-transform bytes already present in _buffer:
                // no entropy coding, just emit the transformed payload verbatim.
                for (uint n = 0, remaining = uint(postTransformLength); remaining > 0; ) {
                    const uint chunk = min(remaining, uint(1) << 27);
                    copyObs.writeBits(&_buffer->_array[n], 8 * chunk);
                    n += chunk;
                    remaining -= chunk;
                }

                copyObs.close();
                written = copyObs.written();
                mode = copyMode;
            }
        }

        // Protect the block header and its outer encoded bit length independently
        // from the optional checksum of the decoded payload.
        const uint32 hash = 0x1E35A7BDu;
#if (__cplusplus >= 201103L) || (defined(_MSVC_LANG) && _MSVC_LANG >= 201103L)
        uint32 cksum = hash * 0x01030507u;
#else
        uint32 cksum = uint32(uint64(hash) * 0x01030507u);
#endif
        cksum = CompressedOutputStream::mix32(cksum, hash, uint32(mode));
        cksum = CompressedOutputStream::mix32(cksum, hash, uint32(uint8_t(headerSkipFlags)));
        cksum = CompressedOutputStream::mix32(cksum, hash, uint32(postTransformLength));
        cksum = CompressedOutputStream::mix32(cksum, hash, uint32(written >> 32));
        cksum = CompressedOutputStream::mix32(cksum, hash, uint32(written));
        cksum = (cksum >> 23) ^ (cksum >> 3);
        _data->_array[headerChecksumIndex] = kanzi::byte(cksum & 0xFFu);

        const uint lw = (written < 8) ? 3 : uint(Global::log2(uint32(written >> 3)) + 4);

#ifdef CONCURRENCY_ENABLED
        int taskId = LOAD_ATOMIC(*_processedBlockId);

        if ((taskId != CompressedOutputStream::CANCEL_TASKS_ID) && (taskId != blockId - 1)) {
            std::unique_lock<std::mutex> lock(*_blockMutex);
            _blockCondition->wait(lock, [this, blockId, &taskId]() {
                taskId = LOAD_ATOMIC(*_processedBlockId);
                return (taskId == CompressedOutputStream::CANCEL_TASKS_ID) || (taskId == blockId - 1);
            });
        }

        if (taskId == CompressedOutputStream::CANCEL_TASKS_ID)
            return T(blockId, 0, "Canceled");
#endif

        // Emit block size in bits (max size pre-entropy is 1 GB = 1 << 30 bytes)
#if !defined(_MSC_VER) || _MSC_VER > 1500
        const int64 blockOffset = ((_listeners.size() > 0) && (_params._verbosity > 4)) ? _obs->tell() : 0;
#endif
        _obs->writeBits(lw - 3, 5); // write length-3 (5 bits max)
        _obs->writeBits(written, lw);
        int64 ww = int64((written + 7) >> 3);

        // Emit data to shared bitstream
        uint64 remaining = written;

        for (uint n = 0; remaining > 0; ) {
            uint chkSize = uint(min(remaining, uint64(1) << 30));
            _obs->writeBits(&_data->_array[n], chkSize);
            n += ((chkSize + 7) >> 3);
            remaining -= uint64(chkSize);
        }

        // After completion of the entropy coding, increment the block id.
        // It unblocks the task processing the next block (if any).
        storeProcessedBlockId(blockId);

        if (_listeners.size() > 0) {
            // Notify after entropy
            Event evt1(Event::AFTER_ENTROPY, blockId, ww, timer.getCurrentTime(), checksum, hashType);
            CompressedOutputStream::notifyListeners(_listeners, evt1);

#if !defined(_MSC_VER) || _MSC_VER > 1500
            if (_params._verbosity > 4) {
                Event evt2(Event::BLOCK_INFO, blockId,
                   int64((written + 7) >> 3), timer.getCurrentTime(), checksum, hashType, blockOffset, uint8(skipFlags));
                CompressedOutputStream::notifyListeners(_listeners, evt2);
            }
#endif
        }

        return T(blockId, 0, "Success");
    }
    catch (const exception& e) {
        // Cancel any in-flight task waiting on this block.
        storeProcessedBlockId(CompressedOutputStream::CANCEL_TASKS_ID);

        // Cleanup must not replace the original block-processing error. In
        // particular, an encoder destructor may flush its bitstream and can
        // itself report a stream error while unwinding.
        if (transform != nullptr) {
            try {
                deleteAndNull(transform);
            }
            catch (...) {
            }
        }

        if (ee != nullptr) {
            try {
                deleteAndNull(ee);
            }
            catch (...) {
            }
        }

        return T(blockId, Error::ERR_PROCESS_BLOCK, e.what());
    }
    catch (...) {
        // Keep the cancellation and cleanup guarantees even for an exception
        // type that does not derive from std::exception.
        storeProcessedBlockId(CompressedOutputStream::CANCEL_TASKS_ID);

        if (transform != nullptr) {
            try {
                deleteAndNull(transform);
            }
            catch (...) {
            }
        }

        if (ee != nullptr) {
            try {
                deleteAndNull(ee);
            }
            catch (...) {
            }
        }

        return T(blockId, Error::ERR_PROCESS_BLOCK, "Unknown block processing error");
    }
}
