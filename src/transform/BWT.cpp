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
#include <stdexcept>
#include <vector>

#include "BWT.hpp"
#include "../Global.hpp"
#include "../Memory.hpp"

#ifdef CONCURRENCY_ENABLED
#include <future>
#endif

using namespace kanzi;
using namespace std;


const int BWT::MAX_BLOCK_SIZE = 1024 * 1024 * 1024; // 1024 MB
const int BWT::NB_FASTBITS = 17;
const int BWT::MASK_FASTBITS = (1 << NB_FASTBITS) - 1;
const int BWT::BLOCK_SIZE_THRESHOLD1 = 256;
const int BWT::BLOCK_SIZE_THRESHOLD2 = 2 * 1024 * 1024;

#define DECODE_BWT(P, S) \
    do { \
        (S) = _fastBits[(P) >> shift]; \
        if (_buckets[(S)] <= (P)) { \
            do { \
                (S)++; \
            } while (_buckets[(S)] <= (P)); \
        } \
    } while (0)


BWT::BWT(int jobs)
{
    _buffer = nullptr;
    _sa = nullptr;
    _bufferSize = 0;
    _saSize = 0;
    _chunks = 0;
    _chunksExplicit = false;

#ifdef CONCURRENCY_ENABLED
    _pool = nullptr;

    if (jobs < 1)
        throw invalid_argument("The number of jobs must be at least 1");
#else
    if (jobs != 1)
        throw invalid_argument("The number of jobs is limited to 1 in this version");
#endif

    _jobs = jobs;
    memset(_primaryIndexes, 0, sizeof(_primaryIndexes));
}


BWT::BWT(Context& ctx)
{
    _buffer = nullptr;
    _sa = nullptr;
    _bufferSize = 0;
    _saSize = 0;
    _chunks = 0;
    _chunksExplicit = false;
    int jobs = ctx.getInt("jobs", 1);

#ifdef CONCURRENCY_ENABLED
    _pool = ctx.getPool(); // can be null

    if (jobs < 1)
        throw invalid_argument("The number of jobs must be at least 1");
#else
    if (jobs != 1)
        throw invalid_argument("The number of jobs is limited to 1 in this version");
#endif

    _jobs = jobs;
    memset(_primaryIndexes, 0, sizeof(_primaryIndexes));
}

bool BWT::setPrimaryIndex(int n, int primaryIndex)
{
    if ((primaryIndex < 0) || (n < 0) || (n >= 16))
        return false;

    _primaryIndexes[n] = primaryIndex;
    return true;
}

bool BWT::setChunkCount(int chunks)
{
    if ((chunks != 1) && (chunks != 8) && (chunks != 16))
        return false;

    _chunks = chunks;
    _chunksExplicit = true;
    return true;
}

bool BWT::forward(SliceArray<kanzi::byte>& input, SliceArray<kanzi::byte>& output, int count)
{
    if (count == 0)
        return true;

    if (!SliceArray<kanzi::byte>::isValid(input))
       throw invalid_argument("BWT: Invalid input block");

    if (!SliceArray<kanzi::byte>::isValid(output))
        throw invalid_argument("BWT: Invalid output block");

    if ((count < 0) ||
        (count > input._length - input._index) ||
        (count > output._length - output._index) ||
        (count > MAX_BLOCK_SIZE))
        return false;

    if (count == 1) {
        if ((input._index >= input._length) || (output._index >= output._length))
            return false;

        output._array[output._index++] = input._array[input._index++];
        return true;
    }

    const kanzi::byte* src = &input._array[input._index];
    kanzi::byte* dst = &output._array[output._index];

    // Lazy dynamic memory allocation
    if (_saSize < count) {
         int* sa = new int[count];
         delete[] _sa;
         _sa = sa;
         _saSize = count;
    }

    _chunks = getBWTChunks(count);
    _chunksExplicit = false;

    if (_saAlgo.computeBWT(src, dst, _sa, count, _primaryIndexes, _chunks) == false)
        return false;

    input._index += count;
    output._index += count;
    return true;
}

bool BWT::inverse(SliceArray<kanzi::byte>& input, SliceArray<kanzi::byte>& output, int count)
{
    const bool chunksExplicit = _chunksExplicit;
    _chunksExplicit = false;

    if (count == 0)
        return true;

    if (!SliceArray<kanzi::byte>::isValid(input))
        throw invalid_argument("BWT: Invalid input block");

    if (!SliceArray<kanzi::byte>::isValid(output))
        throw invalid_argument("BWT: Invalid output block");

    if ((count < 0) ||
        (count > input._length - input._index) ||
        (count > output._length - output._index) ||
        (count > MAX_BLOCK_SIZE))
        return false;

    if (chunksExplicit == false)
        _chunks = getBWTChunks(count);

    if (count == 1) {
        if ((input._index >= input._length) || (output._index >= output._length))
            return false;

        output._array[output._index++] = input._array[input._index++];
        return true;
    }

    // Find the fastest way to implement inverse based on block size
    if (count <= BLOCK_SIZE_THRESHOLD2)
        return inverseMergeTPSI(input, output, count);

    return inverseBiPSIv2(input, output, count);
}

// When count <= BLOCK_SIZE_THRESHOLD2, mergeTPSI algo
bool BWT::inverseMergeTPSI(SliceArray<kanzi::byte>& input, SliceArray<kanzi::byte>& output, int count)
{
    if (count == 0)
       return true;

    const int pIdx = getPrimaryIndex(0);

    if ((pIdx <= 0) || (pIdx > count))
        return false;

    // Lazy dynamic memory allocation
    if (_bufferSize < count) {
        const int newSize = max(count, 256);
        uint* buffer = new uint[newSize];
        delete[] _buffer;
        _buffer = buffer;
        _bufferSize = newSize;
    }

    // Build array of packed index + value (assumes block size < 1<<24)
    uint buckets[256] = { 0 };
    Global::computeHistogram(&input._array[input._index], count, buckets);

    for (int i = 0, sum = 0; i < 256; i++) {
        const int tmp = buckets[i];
        buckets[i] = sum;
        sum += tmp;
    }

    const kanzi::byte* src = &input._array[input._index];
    kanzi::byte* dst = &output._array[output._index];
    const uint end1 = uint(pIdx);
    const uint end2 = uint(count);

    _buffer[buckets[uint8(src[0])]] = uint(src[0]);
    buckets[uint8(src[0])]++;

    for (uint i = 1; i < end1; i++) {
        const uint8 val = uint8(src[i]);
        _buffer[buckets[val]] = ((i - 1) << 8) | val;
        buckets[val]++;
    }

    for (uint i = end1; i < end2; i++) {
        const uint8 val = uint8(src[i]);
        _buffer[buckets[val]] = (i << 8) | val;
        buckets[val]++;
    }

    if (_chunks != 8) {
        int t = pIdx - 1;
        int n = 0;

        while (n < count) {
            const int ptr = _buffer[t];
            dst[n++] = kanzi::byte(ptr);
            t = ptr >> 8;
        }
    }
    else {
        const int ckSize = ((count & 7) == 0) ? count >> 3 : (count >> 3) + 1;
        int t0 = getPrimaryIndex(0) - 1;
        if ((t0 < 0) || (t0 >= count)) return false;
        int t1 = getPrimaryIndex(1) - 1;
        if ((t1 < 0) || (t1 >= count)) return false;
        int t2 = getPrimaryIndex(2) - 1;
        if ((t2 < 0) || (t2 >= count)) return false;
        int t3 = getPrimaryIndex(3) - 1;
        if ((t3 < 0) || (t3 >= count)) return false;
        int t4 = getPrimaryIndex(4) - 1;
        if ((t4 < 0) || (t4 >= count)) return false;
        int t5 = getPrimaryIndex(5) - 1;
        if ((t5 < 0) || (t5 >= count)) return false;
        int t6 = getPrimaryIndex(6) - 1;
        if ((t6 < 0) || (t6 >= count)) return false;
        int t7 = getPrimaryIndex(7) - 1;
        if ((t7 < 0) || (t7 >= count)) return false;

        // Last interval [7*chunk:count] smaller when 8*ckSize != count
        const int end = count - ckSize * 7;
        kanzi::byte* d0 = &dst[end + ckSize * 0];
        kanzi::byte* d1 = &dst[end + ckSize * 1];
        kanzi::byte* d2 = &dst[end + ckSize * 2];
        kanzi::byte* d3 = &dst[end + ckSize * 3];
        kanzi::byte* d4 = &dst[end + ckSize * 4];
        kanzi::byte* d5 = &dst[end + ckSize * 5];
        kanzi::byte* d6 = &dst[end + ckSize * 6];
        kanzi::byte* d7 = &dst[end + ckSize * 7];
        int n = -end;
        int ptr;

        #define S(t, d) ptr = _buffer[t]; \
           d[n] = kanzi::byte(ptr); \
           t = ptr >> 8

        while (n < 0) {
            S(t0, d0);
            S(t1, d1);
            S(t2, d2);
            S(t3, d3);
            S(t4, d4);
            S(t5, d5);
            S(t6, d6);
            S(t7, d7);
            n++;
        }

        while (n < ckSize - end) {
            S(t0, d0);
            S(t1, d1);
            S(t2, d2);
            S(t3, d3);
            S(t4, d4);
            S(t5, d5);
            S(t6, d6);
            n++;
        }
    }

    input._index += count;
    output._index += count;
    return true;
}

// Compare two words so a 16-byte repeated-symbol run needs only two loads.
static bool isBWTRun16(const kanzi::byte* src, uint64 repeated)
{
    uint64 first, last;
    memcpy(&first, src, sizeof(first));
    memcpy(&last, &src[8], sizeof(last));
    return first == repeated && last == repeated;
}

// Scatter rows in [first, last) into bigram buckets. freqs[c] is pre-adjusted
// for c > cP so src[p] needs no per-byte branch on pIdx; only the single
// occurrence (p == skipP && c == cP) is skipped.
static void scatterBWTRows(const kanzi::byte src[], uint buffer[], uint buckets[],
    uint freqs[], int first, int last, uint rowOffset, int cP, int& skipP)
{
    const uint64 repeat = (uint64(0x01010101) << 32) | uint64(0x01010101);
    int n = first;

    while (n < last) {
        const int limit = min(n + 16, last);

        if (limit - n == 16) {
            const int c = int(src[n]);

            if ((src[n] == src[n + 1]) && isBWTRun16(&src[n], repeat * uint(c))) {
                const int p = int(freqs[c]);

                // Keep the 16-byte probe on one side of skipP.
                if ((c != cP) || (p + 15 < skipP) || (skipP < 0)) {
                    const int d = int(src[p]);

                    if (isBWTRun16(&src[p], repeat * uint(d))) {
                        // A constant bigram maps to 16 consecutive rows.
                        uint& bucket = buckets[(d << 8) | c];
                        uint* rows = &buffer[bucket];

                        for (int k = 0; k < 16; k++)
                            rows[k] = uint(n + k) + rowOffset;

                        bucket += 16;
                        freqs[c] += 16;
                        n += 16;
                        continue;
                    }
                }
            }
        }

        for (; n < limit; n++) {
            const int c = int(src[n]);
            const int p = int(freqs[c]++);

            if (KANZI_UNLIKELY((p == skipP) && (c == cP))) {
                freqs[c]--;
                skipP = -1;
                continue;
            }

            const int d = int(src[p]);
            buffer[buckets[(d << 8) | c]++] = uint(n) + rowOffset;
        }
    }
}

#ifdef CONCURRENCY_ENABLED

// Each worker owns source occurrences and private counters. Prefix sums turn
// those counters into disjoint destination ranges before workers fill the map.
class BWTSetupTask : public Task<int> {
public:
    const kanzi::byte* src;
    uint* data;
    uint* counts;
    uint* freqs;
    uint* buckets;
    int start;
    int end;
    int total;
    int primary;
    int phase;

    BWTSetupTask(const kanzi::byte source[], uint map[], uint scratch[],
        int first, int last, int size, int index)
        : src(source), data(map), counts(scratch), freqs(&scratch[256]),
          buckets(&scratch[512]), start(first), end(last), total(size),
          primary(index), phase(0) {}

    int run()
    {
        if (phase == 0) {
            // Complete all clears before any worker writes scattered map rows.
            // On a new allocation this also distributes first touch across workers.
            memset(&data[start], 0, size_t(end - start + (end == total)) * sizeof(uint));
            memset(counts, 0, 256 * sizeof(uint));
            Global::computeHistogram(&src[start], end - start, counts);
        }
        else if (phase == 1) {
            memset(buckets, 0, 65536 * sizeof(uint));

            for (int c = 0; c < 256; c++) {
                if (counts[c] == 0)
                    continue;

                const int first = int(freqs[c]);
                const int last = first + int(counts[c]);
                const int lo = first - (first > primary ? 1 : 0);
                const int hi = last - (last > primary ? 1 : 0);
                Global::computeHistogram(&src[lo], hi - lo, &buckets[c << 8]);
            }
        }
        else {
            if (start < primary)
                mapRows(start, min(end, primary), 0);

            if (end > primary)
                mapRows(max(start, primary), end, 1);
        }

        return 0;
    }

private:
    void mapRows(int first, int last, int offset)
    {
        const uint64 repeat = (uint64(0x01010101) << 32) | uint64(0x01010101);
        int n = first;

        while (n < last) {
            const int limit = min(n + 16, last);

            if (limit - n == 16) {
                const int c = int(src[n]);
                const int p = int(freqs[c]);

                if ((p + 15 < primary || (p > primary && p + 15 <= total)) &&
                    isBWTRun16(&src[n], repeat * uint(c))) {
                    const int q = p - (p > primary ? 1 : 0);
                    const int d = int(src[q]);

                    if (isBWTRun16(&src[q], repeat * uint(d))) {
                        uint& bucket = buckets[(c << 8) | d];
                        uint* rows = &data[bucket];

                        for (int k = 0; k < 16; k++)
                            rows[k] = uint(n + k + offset);

                        bucket += 16;
                        freqs[c] += 16;
                        n += 16;
                        continue;
                    }
                }
            }

            for (; n < limit; n++) {
                const int c = int(src[n]);
                const int p = int(freqs[c]++);

                if (p != primary) {
                    const int d = int(src[p - (p > primary ? 1 : 0)]);
                    data[buckets[(c << 8) | d]++] = uint(n + offset);
                }
            }
        }
    }
};

static void runBWTSetupTasks(vector<BWTSetupTask>& tasks, ThreadPool* pool, int phase)
{
    vector<future<int> > futures;
    futures.reserve(tasks.size());

    try {
        for (size_t t = 0; t < tasks.size(); t++) {
            tasks[t].phase = phase;

            if (pool == nullptr)
                futures.push_back(std::async(launch::async, &BWTSetupTask::run, &tasks[t]));
            else
                futures.push_back(pool->schedule(&BWTSetupTask::run, &tasks[t]));
        }

        for (size_t t = 0; t < futures.size(); t++)
            futures[t].get();
    }
    catch (...) {
        for (size_t t = 0; t < futures.size(); t++) {
            if (futures[t].valid())
                futures[t].wait();
        }

        throw;
    }
}

static void setupBWTParallel(const kanzi::byte src[], uint data[], int count,
    int primary, int jobs, uint buckets[], uint16 fastBits[], int shift, ThreadPool* pool)
{
    const int stride = 65536 + 512;
    uint* scratch = new uint[size_t(jobs) * stride];

    try {
        vector<BWTSetupTask> tasks;
        tasks.reserve(jobs);
        const int step = (count / jobs) & ~1023;

        for (int t = 0; t < jobs; t++) {
            const int end = t + 1 == jobs ? count : (t + 1) * step;
            tasks.push_back(BWTSetupTask(src, data, &scratch[t * stride],
                t * step, end, count, primary));
        }

        runBWTSetupTasks(tasks, pool, 0);

        // Each worker's first occurrence of a symbol follows earlier workers'
        // occurrences, preserving the serial stable ordering of equal symbols.
        int sum = 1;

        for (int c = 0; c < 256; c++) {
            for (int t = 0; t < jobs; t++) {
                tasks[t].freqs[c] = uint(sum);
                sum += tasks[t].counts[c];
            }
        }

        runBWTSetupTasks(tasks, pool, 1);
        sum = 1;
        const int lastc = int(src[0]);
        int v = 0;

        for (int d = 0; d < 256; d++) {
            if (d == lastc)
                sum++;

            for (int c = 0; c < 256; c++) {
                const int start = sum;
                const int key = (c << 8) | d;

                for (int t = 0; t < jobs; t++) {
                    const uint size = tasks[t].buckets[key];
                    tasks[t].buckets[key] = uint(sum);
                    sum += size;
                }

                // Decoding needs the final bucket ends. Workers mutate only
                // their private starts while writing disjoint parts of the map.
                buckets[(d << 8) | c] = uint(sum);

                if (start != sum) {
                    for (; v <= ((sum - 1) >> shift); v++)
                        fastBits[v] = uint16((d << 8) | c);
                }
            }
        }

        runBWTSetupTasks(tasks, pool, 2);
    }
    catch (...) {
        delete[] scratch;
        throw;
    }

    delete[] scratch;
}

#endif

// When count > BLOCK_SIZE_THRESHOLD2, biPSIv2 algo
// It groups source rows by two-symbol keys, builds the inverse row map from
// those buckets, then decodes independent chunks in parallel. Checkpoints
// speed bucket construction, and repeated bigrams batch row-map assignments.
bool BWT::inverseBiPSIv2(SliceArray<kanzi::byte>& input, SliceArray<kanzi::byte>& output, int count)
{
    // Lazy dynamic memory allocations
    if (_bufferSize < count + 1) {
        const int newSize = max(count + 1, 256);
        uint* buffer = new uint[newSize]();
        delete[] _buffer;
        _buffer = buffer;
        _bufferSize = newSize;
    }

    const kanzi::byte* src = &input._array[input._index];
    kanzi::byte* dst = &output._array[output._index];
    const int pIdx = getPrimaryIndex(0);

    if ((pIdx <= 0) || (pIdx > count))
        return false;

    for (int i = 1; i < _chunks; i++) {
        const int p = getPrimaryIndex(i);

        if ((p <= 0) || (p > count))
            return false;
    }

    uint* buckets = nullptr;
    uint16* fastBits = nullptr;
#ifdef CONCURRENCY_ENABLED
    vector<InverseBiPSIv2Task<int>*> tasks;
#endif

    try {
        buckets = new uint[65536];
        const int lastc = int(src[0]);

#ifdef CONCURRENCY_ENABLED
        if (_jobs > 1 && count >= (8 << 20)) {
            int shift = 0;

            while ((count >> shift) > MASK_FASTBITS)
                shift++;

            const int fastBitsSize = (count >> shift) + 1;
            fastBits = new uint16[fastBitsSize];
            memset(&fastBits[0], 0, size_t(fastBitsSize) * sizeof(uint16));
            const int setupJobs = min(_jobs, _chunks);
            setupBWTParallel(src, _buffer, count, pIdx, setupJobs, buckets, fastBits, shift, _pool);
        }
        else
#endif
        {
            memset(&buckets[0], 0, 65536 * sizeof(uint));
            uint freqs[256] = { 0 };

            // Save cumulative histograms in the mapping buffer until mapping begins.
            // The checkpoint spacing balances stored histograms against edge rescans.
            int checkpointShift = 11;

            while (checkpointShift < 16 && (1 << (2 * checkpointShift - 1)) < count)
                checkpointShift++;

            const int checkpointSize = 1 << checkpointShift;
            const int checkpointCount = count >> checkpointShift;
            memset(_buffer, 0, 256 * sizeof(uint));

            // Each checkpoint stores counts for the source prefix ending at that point.
            for (int k = 0; k < checkpointCount; k++) {
                Global::computeHistogram(&src[k << checkpointShift], checkpointSize, freqs);
                memcpy(&_buffer[(k + 1) << 8], freqs, 256 * sizeof(uint));
            }

            Global::computeHistogram(&src[checkpointCount << checkpointShift],
                count - (checkpointCount << checkpointShift), freqs);

            // Find tile-aligned bounds for the symbols present in this block.
            int symbolStart = 0;
            while ((symbolStart < 255) && (freqs[symbolStart] == 0))
                symbolStart++;

            int symbolEnd = 256;
            while ((symbolEnd > symbolStart + 1) && (freqs[symbolEnd - 1] == 0))
                symbolEnd--;

            symbolStart &= ~7;
            symbolEnd = (symbolEnd + 7) & ~7;

            for (int sum = 1, c = 0; c < 256; c++) {
                const int f = sum;
                sum += int(freqs[c]);
                freqs[c] = f;

                if (f != sum) {
                    uint* ptr = &buckets[c << 8];
                    // Exclude the primary row, then count this symbol's source interval.
                    const int start = f - (f > pIdx ? 1 : 0);
                    const int end = sum - (sum > pIdx ? 1 : 0);
                    const int first = (start + checkpointSize - 1) >> checkpointShift;
                    const int last = end >> checkpointShift;

                    // Subtract full checkpoint prefixes and scan the two partial edges.
                    if (last > first) {
                        const uint* low = &_buffer[first << 8];
                        const uint* high = &_buffer[last << 8];

                        for (int d = 0; d < 256; d++)
                            ptr[d] = high[d] - low[d];

                        Global::computeHistogram(&src[start], (first << checkpointShift) - start, ptr);
                        Global::computeHistogram(&src[last << checkpointShift], end - (last << checkpointShift), ptr);
                    }
                    else {
                        Global::computeHistogram(&src[start], end - start, ptr);
                    }
                }
            }

            // Counts outside the active byte range are zero, so transpose only its tiles.
            for (int c = symbolStart; c < symbolEnd; c += 8) {
                for (int d = symbolStart; d <= c; d += 8) {
                    for (int x = c; x < c + 8; x++) {
                        const int end = d == c ? x : d + 8;
                        for (int y = d; y < end; y++)
                            swap(buckets[(y << 8) | x], buckets[(x << 8) | y]);
                    }
                }
            }

            int shift = 0;

            while ((count >> shift) > MASK_FASTBITS)
                shift++;

            const int fastBitsSize = (count >> shift) + 1;
            fastBits = new uint16[fastBitsSize];
            memset(&fastBits[0], 0, size_t(fastBitsSize) * sizeof(uint16));

            for (int v = 0, sum = 1, c = 0; c < 256; c++) {
                if (c == lastc)
                    sum++;

                uint* ptr = &buckets[c << 8];

                for (int d = 0; d < 256; d++) {
                    const int s = sum;
                    sum += ptr[d];
                    ptr[d] = s;

                    if (s == sum)
                        continue;

                    for (; v <= ((sum - 1) >> shift); v++)
                        fastBits[v] = uint16((c << 8) | d);
                }
            }

            // Every slot in [1..count] except the lastc sentinel is written below.
            _buffer[0] = 0;
            _buffer[buckets[lastc << 8] - 1] = 0;

            // Locate the unique symbol whose frequency range contains pIdx and
            // pre-decrement freqs[c] for all c > cP so src[p] needs no branch.
            int cP = 255;

            for (int c = 0; c < 256; c++) {
                const uint endC = (c < 255) ? freqs[c + 1] : uint(count + 1);

                if ((int(freqs[c]) <= pIdx) && (pIdx < int(endC))) {
                    cP = c;
                    break;
                }
            }

            for (int c = cP + 1; c < 256; c++)
                freqs[c]--;

            int skipP = pIdx;
            scatterBWTRows(src, _buffer, buckets, freqs, 0, pIdx, 0, cP, skipP);
            scatterBWTRows(src, _buffer, buckets, freqs, pIdx, count, 1, cP, skipP);
        }

        const int chunks = _chunks;

        // Build inverse
        const int st = count / chunks;
        const int ckSize = (chunks * st == count) ? st : st + 1;
        const int nbTasks = (_jobs < chunks) ? _jobs : chunks;

        if (nbTasks == 1) {
            InverseBiPSIv2Task<int> task(_buffer, buckets, fastBits, dst, _primaryIndexes,
                count, 0, ckSize, 0, chunks);
            task.run();
        }
        else {
#ifdef CONCURRENCY_ENABLED
            // Several chunks may be decoded concurrently (depending on the availability
            // of jobs per block).
            int jobsPerTask[64];
            Global::computeJobsPerTask(jobsPerTask, chunks, nbTasks);
            vector<future<int> > futures;
            tasks.reserve(nbTasks);
            futures.reserve(nbTasks);

            try {
                // Create one task per job
                for (int j = 0, c = 0; j < nbTasks; j++) {
                    // Each task decodes jobsPerTask[j] chunks
                    tasks.push_back(new InverseBiPSIv2Task<int>(_buffer, buckets, fastBits, dst, _primaryIndexes,
                        count, c * ckSize, ckSize, c, c + jobsPerTask[j]));

                    if (_pool == nullptr)
                       futures.push_back(std::async(launch::async, &InverseBiPSIv2Task<int>::run, tasks[j]));
                    else
                       futures.push_back(_pool->schedule(&InverseBiPSIv2Task<int>::run, tasks[j]));

                    c += jobsPerTask[j];
                }

                // Wait for completion of all concurrent tasks
                for (int j = 0; j < nbTasks; j++)
                    futures[j].get();
            }
            catch (...) {
                for (uint i = 0; i < futures.size(); i++) {
                    try {
                        if (futures[i].valid())
                            futures[i].wait();
                    }
                    catch (const exception&) {
                    }
                }

                throw;
            }
#else
            // nbTasks > 1 but concurrency is not enabled (should never happen)
            throw invalid_argument("Error during BWT inverse: concurrency not supported");
#endif
        }

        dst[count - 1] = kanzi::byte(lastc);
        input._index += count;
        output._index += count;
    }
    catch (...) {
#ifdef CONCURRENCY_ENABLED
        for (uint i = 0; i < tasks.size(); i++)
            delete tasks[i];
#endif
        delete[] fastBits;
        delete[] buckets;
        throw;
    }

#ifdef CONCURRENCY_ENABLED
    for (uint i = 0; i < tasks.size(); i++)
        delete tasks[i];
#endif
    delete[] fastBits;
    delete[] buckets;
    return true;
}

template <class T>
InverseBiPSIv2Task<T>::InverseBiPSIv2Task(uint* buf, uint* buckets, uint16* fastBits, kanzi::byte* output,
                                          int* primaryIndexes, int total, int start, int ckSize, int firstChunk, int lastChunk)
                                          : _data(buf)
                                          , _buckets(buckets)
                                          , _fastBits(fastBits)
                                          , _primaryIndexes(primaryIndexes)
                                          , _dst(output)
                                          , _total(total)
                                          , _start(start)
                                          , _ckSize(ckSize)
                                          , _firstChunk(firstChunk)
                                          , _lastChunk(lastChunk)
{
}

template <class T>
T InverseBiPSIv2Task<T>::run()
{
    uint sh = 0;

    while ((_total >> sh) > BWT::MASK_FASTBITS)
        sh++;

    const uint shift = sh;
    int c = _firstChunk;
    kanzi::byte* d0 = &_dst[0 * _ckSize];
    kanzi::byte* d1 = &_dst[1 * _ckSize];
    kanzi::byte* d2 = &_dst[2 * _ckSize];
    kanzi::byte* d3 = &_dst[3 * _ckSize];
    kanzi::byte* d4 = &_dst[4 * _ckSize];
    kanzi::byte* d5 = &_dst[5 * _ckSize];
    kanzi::byte* d6 = &_dst[6 * _ckSize];
    kanzi::byte* d7 = &_dst[7 * _ckSize];

    // Interleave sixteen independent inverse walks when one worker owns all chunks.
    if (_start + 15 * _ckSize <= _total) {
        for (; c + 16 <= _lastChunk; c += 16) {
            const int lastLength = min(_ckSize, _total - (c + 15) * _ckSize);
            const int pairEnd = lastLength & ~1;
            uint p0 = _primaryIndexes[c + 0];
            kanzi::byte* d0 = &_dst[(c + 0) * _ckSize];
            uint p1 = _primaryIndexes[c + 1];
            kanzi::byte* d1 = &_dst[(c + 1) * _ckSize];
            uint p2 = _primaryIndexes[c + 2];
            kanzi::byte* d2 = &_dst[(c + 2) * _ckSize];
            uint p3 = _primaryIndexes[c + 3];
            kanzi::byte* d3 = &_dst[(c + 3) * _ckSize];
            uint p4 = _primaryIndexes[c + 4];
            kanzi::byte* d4 = &_dst[(c + 4) * _ckSize];
            uint p5 = _primaryIndexes[c + 5];
            kanzi::byte* d5 = &_dst[(c + 5) * _ckSize];
            uint p6 = _primaryIndexes[c + 6];
            kanzi::byte* d6 = &_dst[(c + 6) * _ckSize];
            uint p7 = _primaryIndexes[c + 7];
            kanzi::byte* d7 = &_dst[(c + 7) * _ckSize];
            uint p8 = _primaryIndexes[c + 8];
            kanzi::byte* d8 = &_dst[(c + 8) * _ckSize];
            uint p9 = _primaryIndexes[c + 9];
            kanzi::byte* d9 = &_dst[(c + 9) * _ckSize];
            uint p10 = _primaryIndexes[c + 10];
            kanzi::byte* d10 = &_dst[(c + 10) * _ckSize];
            uint p11 = _primaryIndexes[c + 11];
            kanzi::byte* d11 = &_dst[(c + 11) * _ckSize];
            uint p12 = _primaryIndexes[c + 12];
            kanzi::byte* d12 = &_dst[(c + 12) * _ckSize];
            uint p13 = _primaryIndexes[c + 13];
            kanzi::byte* d13 = &_dst[(c + 13) * _ckSize];
            uint p14 = _primaryIndexes[c + 14];
            kanzi::byte* d14 = &_dst[(c + 14) * _ckSize];
            uint p15 = _primaryIndexes[c + 15];
            kanzi::byte* d15 = &_dst[(c + 15) * _ckSize];
            for (int i = 0; i < pairEnd; i += 2) {
                prefetchRead(&_data[p0]);
                prefetchRead(&_data[p1]);
                prefetchRead(&_data[p2]);
                prefetchRead(&_data[p3]);
                prefetchRead(&_data[p4]);
                prefetchRead(&_data[p5]);
                prefetchRead(&_data[p6]);
                prefetchRead(&_data[p7]);
                prefetchRead(&_data[p8]);
                prefetchRead(&_data[p9]);
                prefetchRead(&_data[p10]);
                prefetchRead(&_data[p11]);
                prefetchRead(&_data[p12]);
                prefetchRead(&_data[p13]);
                prefetchRead(&_data[p14]);
                prefetchRead(&_data[p15]);
                uint16 s0;
                uint16 s1;
                uint16 s2;
                uint16 s3;
                uint16 s4;
                uint16 s5;
                uint16 s6;
                uint16 s7;
                uint16 s8;
                uint16 s9;
                uint16 s10;
                uint16 s11;
                uint16 s12;
                uint16 s13;
                uint16 s14;
                uint16 s15;
                DECODE_BWT(p0, s0);
                DECODE_BWT(p1, s1);
                DECODE_BWT(p2, s2);
                DECODE_BWT(p3, s3);
                DECODE_BWT(p4, s4);
                DECODE_BWT(p5, s5);
                DECODE_BWT(p6, s6);
                DECODE_BWT(p7, s7);
                DECODE_BWT(p8, s8);
                DECODE_BWT(p9, s9);
                DECODE_BWT(p10, s10);
                DECODE_BWT(p11, s11);
                DECODE_BWT(p12, s12);
                DECODE_BWT(p13, s13);
                DECODE_BWT(p14, s14);
                DECODE_BWT(p15, s15);
                d0[i] = kanzi::byte(s0 >> 8);
                d0[i + 1] = kanzi::byte(s0);
                d1[i] = kanzi::byte(s1 >> 8);
                d1[i + 1] = kanzi::byte(s1);
                d2[i] = kanzi::byte(s2 >> 8);
                d2[i + 1] = kanzi::byte(s2);
                d3[i] = kanzi::byte(s3 >> 8);
                d3[i + 1] = kanzi::byte(s3);
                d4[i] = kanzi::byte(s4 >> 8);
                d4[i + 1] = kanzi::byte(s4);
                d5[i] = kanzi::byte(s5 >> 8);
                d5[i + 1] = kanzi::byte(s5);
                d6[i] = kanzi::byte(s6 >> 8);
                d6[i + 1] = kanzi::byte(s6);
                d7[i] = kanzi::byte(s7 >> 8);
                d7[i + 1] = kanzi::byte(s7);
                d8[i] = kanzi::byte(s8 >> 8);
                d8[i + 1] = kanzi::byte(s8);
                d9[i] = kanzi::byte(s9 >> 8);
                d9[i + 1] = kanzi::byte(s9);
                d10[i] = kanzi::byte(s10 >> 8);
                d10[i + 1] = kanzi::byte(s10);
                d11[i] = kanzi::byte(s11 >> 8);
                d11[i + 1] = kanzi::byte(s11);
                d12[i] = kanzi::byte(s12 >> 8);
                d12[i + 1] = kanzi::byte(s12);
                d13[i] = kanzi::byte(s13 >> 8);
                d13[i + 1] = kanzi::byte(s13);
                d14[i] = kanzi::byte(s14 >> 8);
                d14[i + 1] = kanzi::byte(s14);
                d15[i] = kanzi::byte(s15 >> 8);
                d15[i + 1] = kanzi::byte(s15);
                p0 = _data[p0];
                p1 = _data[p1];
                p2 = _data[p2];
                p3 = _data[p3];
                p4 = _data[p4];
                p5 = _data[p5];
                p6 = _data[p6];
                p7 = _data[p7];
                p8 = _data[p8];
                p9 = _data[p9];
                p10 = _data[p10];
                p11 = _data[p11];
                p12 = _data[p12];
                p13 = _data[p13];
                p14 = _data[p14];
                p15 = _data[p15];
            }
            uint positions[16] = {p0, p1, p2, p3, p4, p5, p6, p7, p8, p9, p10, p11, p12, p13, p14, p15};
            kanzi::byte* destinations[16] = {d0, d1, d2, d3, d4, d5, d6, d7, d8, d9, d10, d11, d12, d13, d14, d15};
            for (int k = 0; k < 16; k++) {
                const int length = min(_ckSize, _total - (c + k) * _ckSize);
                uint p = positions[k];
                int i = pairEnd;
                for (; i + 1 < length; i += 2) {
                    uint16 s;
                    DECODE_BWT(p, s);
                    destinations[k][i] = kanzi::byte(s >> 8);
                    destinations[k][i + 1] = kanzi::byte(s);
                    p = _data[p];
                }
                if (i < length) {
                    uint16 s;
                    DECODE_BWT(p, s);
                    destinations[k][i] = kanzi::byte(s >> 8);
                }
            }
            _start += 16 * _ckSize;
        }
    }
    if (_start + 7 * _ckSize <= _total) {
        for (; c + 8 <= _lastChunk; c += 8) {
            const int end = _start + _ckSize - 1;
            const int end8 = min(end, _total - 7 * _ckSize - 1);
            uint p0 = _primaryIndexes[c + 0];
            uint p1 = _primaryIndexes[c + 1];
            uint p2 = _primaryIndexes[c + 2];
            uint p3 = _primaryIndexes[c + 3];
            uint p4 = _primaryIndexes[c + 4];
            uint p5 = _primaryIndexes[c + 5];
            uint p6 = _primaryIndexes[c + 6];
            uint p7 = _primaryIndexes[c + 7];

            for (int i = _start + 1; i <= end8; i += 2) {
                prefetchRead(&_data[p0]);
                prefetchRead(&_data[p1]);
                prefetchRead(&_data[p2]);
                prefetchRead(&_data[p3]);
                prefetchRead(&_data[p4]);
                prefetchRead(&_data[p5]);
                prefetchRead(&_data[p6]);
                prefetchRead(&_data[p7]);
                uint16 s0 = _fastBits[p0 >> shift];
                uint16 s1 = _fastBits[p1 >> shift];
                uint16 s2 = _fastBits[p2 >> shift];
                uint16 s3 = _fastBits[p3 >> shift];
                uint16 s4 = _fastBits[p4 >> shift];
                uint16 s5 = _fastBits[p5 >> shift];
                uint16 s6 = _fastBits[p6 >> shift];
                uint16 s7 = _fastBits[p7 >> shift];

                if (_buckets[s0] <= p0) {
                   do {
                      s0++;
                   } while (_buckets[s0] <= p0);
                }

                if (_buckets[s1] <= p1) {
                   do {
                      s1++;
                   } while (_buckets[s1] <= p1);
                }

                if (_buckets[s2] <= p2) {
                   do {
                      s2++;
                    } while (_buckets[s2] <= p2);
                }

                if (_buckets[s3] <= p3) {
                   do {
                      s3++;
                    } while (_buckets[s3] <= p3);
                }

                if (_buckets[s4] <= p4) {
                   do {
                      s4++;
                    } while (_buckets[s4] <= p4);
                }

                if (_buckets[s5] <= p5) {
                   do {
                      s5++;
                    } while (_buckets[s5] <= p5);
                }

                if (_buckets[s6] <= p6) {
                   do {
                      s6++;
                    } while (_buckets[s6] <= p6);
                }

                if (_buckets[s7] <= p7) {
                   do {
                      s7++;
                    } while (_buckets[s7] <= p7);
                }

                d0[i - 1] = kanzi::byte(s0 >> 8);
                d0[i] = kanzi::byte(s0);
                d1[i - 1] = kanzi::byte(s1 >> 8);
                d1[i] = kanzi::byte(s1);
                d2[i - 1] = kanzi::byte(s2 >> 8);
                d2[i] = kanzi::byte(s2);
                d3[i - 1] = kanzi::byte(s3 >> 8);
                d3[i] = kanzi::byte(s3);
                d4[i - 1] = kanzi::byte(s4 >> 8);
                d4[i] = kanzi::byte(s4);
                d5[i - 1] = kanzi::byte(s5 >> 8);
                d5[i] = kanzi::byte(s5);
                d6[i - 1] = kanzi::byte(s6 >> 8);
                d6[i] = kanzi::byte(s6);
                d7[i - 1] = kanzi::byte(s7 >> 8);
                d7[i] = kanzi::byte(s7);

                p0 = _data[p0];
                p1 = _data[p1];
                p2 = _data[p2];
                p3 = _data[p3];
                p4 = _data[p4];
                p5 = _data[p5];
                p6 = _data[p6];
                p7 = _data[p7];
            }

            // Keep the eighth chain within its logical end. If the common
            // extent is odd, retain the low byte for the first seven chains.
            const bool oddCommon = ((end8 - _start + 1) & 1) != 0;

            if (oddCommon) {
                // Keep the low byte for the first seven chains; the eighth
                // chain ends at end8 and only needs the high byte.
                uint16 s0, s1, s2, s3, s4, s5, s6, s7;
                DECODE_BWT(p0, s0);
                DECODE_BWT(p1, s1);
                DECODE_BWT(p2, s2);
                DECODE_BWT(p3, s3);
                DECODE_BWT(p4, s4);
                DECODE_BWT(p5, s5);
                DECODE_BWT(p6, s6);
                DECODE_BWT(p7, s7);
                d0[end8] = kanzi::byte(s0 >> 8);
                d1[end8] = kanzi::byte(s1 >> 8);
                d2[end8] = kanzi::byte(s2 >> 8);
                d3[end8] = kanzi::byte(s3 >> 8);
                d4[end8] = kanzi::byte(s4 >> 8);
                d5[end8] = kanzi::byte(s5 >> 8);
                d6[end8] = kanzi::byte(s6 >> 8);
                d7[end8] = kanzi::byte(s7 >> 8);

                if (end8 < end) {
                    d0[end8 + 1] = kanzi::byte(s0);
                    d1[end8 + 1] = kanzi::byte(s1);
                    d2[end8 + 1] = kanzi::byte(s2);
                    d3[end8 + 1] = kanzi::byte(s3);
                    d4[end8 + 1] = kanzi::byte(s4);
                    d5[end8 + 1] = kanzi::byte(s5);
                    d6[end8 + 1] = kanzi::byte(s6);
                }

                p0 = _data[p0];
                p1 = _data[p1];
                p2 = _data[p2];
                p3 = _data[p3];
                p4 = _data[p4];
                p5 = _data[p5];
                p6 = _data[p6];
                p7 = _data[p7];
            }

            // The last chunk can be shorter than the other seven. Finish the
            // common extent of the first seven chains without a per-iteration
            // boundary check for the eighth chain.
            if (end8 < end) {
                const int nextPos = end8 + (oddCommon ? 2 : 1);
                const int tailStart = nextPos + 1;

                for (int i = tailStart; i <= end; i += 2) {
                    prefetchRead(&_data[p0]);
                    prefetchRead(&_data[p1]);
                    prefetchRead(&_data[p2]);
                    prefetchRead(&_data[p3]);
                    prefetchRead(&_data[p4]);
                    prefetchRead(&_data[p5]);
                    prefetchRead(&_data[p6]);
                    uint16 s0, s1, s2, s3, s4, s5, s6;
                    DECODE_BWT(p0, s0);
                    DECODE_BWT(p1, s1);
                    DECODE_BWT(p2, s2);
                    DECODE_BWT(p3, s3);
                    DECODE_BWT(p4, s4);
                    DECODE_BWT(p5, s5);
                    DECODE_BWT(p6, s6);
                    d0[i - 1] = kanzi::byte(s0 >> 8);
                    d0[i] = kanzi::byte(s0);
                    d1[i - 1] = kanzi::byte(s1 >> 8);
                    d1[i] = kanzi::byte(s1);
                    d2[i - 1] = kanzi::byte(s2 >> 8);
                    d2[i] = kanzi::byte(s2);
                    d3[i - 1] = kanzi::byte(s3 >> 8);
                    d3[i] = kanzi::byte(s3);
                    d4[i - 1] = kanzi::byte(s4 >> 8);
                    d4[i] = kanzi::byte(s4);
                    d5[i - 1] = kanzi::byte(s5 >> 8);
                    d5[i] = kanzi::byte(s5);
                    d6[i - 1] = kanzi::byte(s6 >> 8);
                    d6[i] = kanzi::byte(s6);
                    p0 = _data[p0];
                    p1 = _data[p1];
                    p2 = _data[p2];
                    p3 = _data[p3];
                    p4 = _data[p4];
                    p5 = _data[p5];
                    p6 = _data[p6];
                }

                if ((nextPos <= end) && (((end - nextPos + 1) & 1) != 0)) {
                    prefetchRead(&_data[p0]);
                    prefetchRead(&_data[p1]);
                    prefetchRead(&_data[p2]);
                    prefetchRead(&_data[p3]);
                    prefetchRead(&_data[p4]);
                    prefetchRead(&_data[p5]);
                    prefetchRead(&_data[p6]);
                    uint16 s0, s1, s2, s3, s4, s5, s6;
                    DECODE_BWT(p0, s0);
                    DECODE_BWT(p1, s1);
                    DECODE_BWT(p2, s2);
                    DECODE_BWT(p3, s3);
                    DECODE_BWT(p4, s4);
                    DECODE_BWT(p5, s5);
                    DECODE_BWT(p6, s6);
                    d0[end] = kanzi::byte(s0 >> 8);
                    d1[end] = kanzi::byte(s1 >> 8);
                    d2[end] = kanzi::byte(s2 >> 8);
                    d3[end] = kanzi::byte(s3 >> 8);
                    d4[end] = kanzi::byte(s4 >> 8);
                    d5[end] = kanzi::byte(s5 >> 8);
                    d6[end] = kanzi::byte(s6 >> 8);
                }
            }

            _start += (8 * _ckSize);
        }
    }

    // Preserve interleaving when a worker owns four or two chunks.
    if ((_start + 3 * _ckSize <= _total) && ((_ckSize & 1) == 0)) {
        for (; c + 4 <= _lastChunk; c += 4) {
            const int end = _start + _ckSize - 1;
            const int end4 = min(end, _total - 3 * _ckSize - 1);
            uint p0 = _primaryIndexes[c + 0];
            uint p1 = _primaryIndexes[c + 1];
            uint p2 = _primaryIndexes[c + 2];
            uint p3 = _primaryIndexes[c + 3];

            for (int i = _start + 1; i <= end4; i += 2) {
                prefetchRead(&_data[p0]);
                prefetchRead(&_data[p1]);
                prefetchRead(&_data[p2]);
                prefetchRead(&_data[p3]);
                uint16 s0, s1, s2, s3;
                DECODE_BWT(p0, s0);
                DECODE_BWT(p1, s1);
                DECODE_BWT(p2, s2);
                DECODE_BWT(p3, s3);
                d0[i - 1] = kanzi::byte(s0 >> 8);
                d0[i] = kanzi::byte(s0);
                d1[i - 1] = kanzi::byte(s1 >> 8);
                d1[i] = kanzi::byte(s1);
                d2[i - 1] = kanzi::byte(s2 >> 8);
                d2[i] = kanzi::byte(s2);
                d3[i - 1] = kanzi::byte(s3 >> 8);
                d3[i] = kanzi::byte(s3);
                p0 = _data[p0];
                p1 = _data[p1];
                p2 = _data[p2];
                p3 = _data[p3];
            }

            if (end4 < end) {
                const int tailStart = end4 + 1 + (end4 & 1);

                for (int i = tailStart; i <= end; i += 2) {
                    prefetchRead(&_data[p0]);
                    prefetchRead(&_data[p1]);
                    prefetchRead(&_data[p2]);
                    uint16 s0, s1, s2;
                    DECODE_BWT(p0, s0);
                    DECODE_BWT(p1, s1);
                    DECODE_BWT(p2, s2);
                    d0[i - 1] = kanzi::byte(s0 >> 8);
                    d0[i] = kanzi::byte(s0);
                    d1[i - 1] = kanzi::byte(s1 >> 8);
                    d1[i] = kanzi::byte(s1);
                    d2[i - 1] = kanzi::byte(s2 >> 8);
                    d2[i] = kanzi::byte(s2);
                    p0 = _data[p0];
                    p1 = _data[p1];
                    p2 = _data[p2];
                }
            }

            _start += (4 * _ckSize);
        }
    }

    if ((_start + _ckSize <= _total) && ((_ckSize & 1) == 0)) {
        for (; c + 2 <= _lastChunk; c += 2) {
            const int end = _start + _ckSize - 1;
            const int end2 = min(end, _total - _ckSize - 1);
            uint p0 = _primaryIndexes[c + 0];
            uint p1 = _primaryIndexes[c + 1];

            for (int i = _start + 1; i <= end2; i += 2) {
                prefetchRead(&_data[p0]);
                prefetchRead(&_data[p1]);
                uint16 s0, s1;
                DECODE_BWT(p0, s0);
                DECODE_BWT(p1, s1);
                d0[i - 1] = kanzi::byte(s0 >> 8);
                d0[i] = kanzi::byte(s0);
                d1[i - 1] = kanzi::byte(s1 >> 8);
                d1[i] = kanzi::byte(s1);
                p0 = _data[p0];
                p1 = _data[p1];
            }

            if (end2 < end) {
                const int tailStart = end2 + 1 + (end2 & 1);

                for (int i = tailStart; i <= end; i += 2) {
                    prefetchRead(&_data[p0]);
                    uint16 s0;
                    DECODE_BWT(p0, s0);
                    d0[i - 1] = kanzi::byte(s0 >> 8);
                    d0[i] = kanzi::byte(s0);
                    p0 = _data[p0];
                }
            }

            _start += (2 * _ckSize);
        }
    }

    for (; c < _lastChunk; c++) {
        const int end = min(_start + _ckSize, _total - 1);
        uint p = _primaryIndexes[c];
        int i = _start + 1;

        for (; i < end; i += 2) {
            uint16 s = _fastBits[p >> shift];

            while (_buckets[s] <= p)
                s++;

            _dst[i - 1] = kanzi::byte(s >> 8);
            _dst[i] = kanzi::byte(s);
            p = _data[p];
        }

        if (i == end) {
            uint16 s = _fastBits[p >> shift];

            while (_buckets[s] <= p)
                s++;

            _dst[end - 1] = kanzi::byte(s >> 8);
        }

        _start = end;
    }

    return T(0);
}

#undef DECODE_BWT
