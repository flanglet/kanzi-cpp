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
#include <cstdio>
#include <iostream>
#include <fstream>
#include <streambuf>
#include <time.h>
#include "../util/strings.hpp"
#include "../bitstream/DebugOutputBitStream.hpp"
#include "../bitstream/DefaultInputBitStream.hpp"
#include "../bitstream/DefaultOutputBitStream.hpp"
#include "../BitStreamException.hpp"
#include "../io/IOUtil.hpp"
#include "../io/IOException.hpp"

using namespace std;
using namespace kanzi;

int testBitStreamCorrectnessAligned1()
{
    // Test correctness (kanzi::byte aligned)
    cout << "Correctness Test - write long - byte aligned" << endl;
    const int length = 100;
    int* values = new int[length];
    int res = 0;
    srand((uint)time(nullptr));
    cout << "\nInitial" << endl;

    // Check correctness of read() and written()
    for (int t = 1; t <= 32; t++) {
        stringbuf buffer;
        iostream ios(&buffer);
        DefaultOutputBitStream obs(ios, 16384);
        cout << endl;
        obs.writeBits(0x01234567L, t);
        cout << "Written (before close): " << obs.written() << endl;
        obs.close();
        cout << "Written (after close): " << obs.written() << endl;
        ios.rdbuf()->pubseekpos(0);
        DefaultInputBitStream ibs(ios, 16384);
        ibs.readBits(t);

        cout << ((ibs.read() == uint64(t)) ? "OK" : "KO") << endl;
        cout << "Read (before close): " << ibs.read() << endl;
        ibs.close();
        cout << "Read (after close): " << ibs.read() << endl;
    }

    for (int test = 1; test <= 10; test++) {
        stringbuf buffer;
        iostream ios(&buffer);
        DefaultOutputBitStream obs(ios, 16384);
        DebugOutputBitStream dbs(obs, cout);
        dbs.showByte(true);

        for (int i = 0; i < length; i++) {
            values[i] = rand();
            cout << values[i] << " ";

            if ((i % 20) == 19)
                cout << endl;
        }

        cout << endl
             << endl;

        for (int i = 0; i < length; i++) {
            dbs.writeBits(values[i], 32);
        }

        // Close first to force flush()
        dbs.close();
        ios.rdbuf()->pubseekpos(0);
        istringstream is;
        char* cvalues = new char[4 * length];

        for (int i = 0; i < length; i++) {
            cvalues[4 * i] = (values[i] >> 24) & 0xFF;
            cvalues[4 * i + 1] = (values[i] >> 16) & 0xFF;
            cvalues[4 * i + 2] = (values[i] >> 8) & 0xFF;
            cvalues[4 * i + 3] = values[i] & 0xFF;
        }

        is.read(cvalues, length);

        DefaultInputBitStream ibs(ios, 16384);
        cout << endl
             << endl
             << "Read:" << endl;
        bool ok = true;

        for (int i = 0; i < length; i++) {
            int x = (int)ibs.readBits(32);
            cout << x;
            cout << ((x == values[i]) ? " " : "* ");
            ok &= (x == values[i]);

            if ((i % 20) == 19)
                cout << endl;
        }

        delete[] cvalues;
        ibs.close();
        res = (ok == true) ? 0 : 1;
        cout << endl;
        cout << endl
             << "Bits written: " << dbs.written() << endl;
        cout << endl
             << "Bits read: " << ibs.read() << endl;
        cout << endl
             << "\n" << (ok ? "Success" : "Failure") << endl;
        cout << endl;
        cout << endl;
    }

    delete[] values;
    return res;
}

int testBitStreamCorrectnessMisaligned1()
{
    // Test correctness (not kanzi::byte aligned)
    cout << "Correctness Test - write long - not byte aligned" << endl;
    const int length = 100;
    int* values = new int[length];
    int res = 0;
    srand((uint)time(nullptr));
    cout << "\nInitial" << endl;

    // Check correctness of read() and written()
    for (int t = 1; t <= 32; t++) {
        stringbuf buffer;
        iostream ios(&buffer);
        DefaultOutputBitStream obs(ios, 16384);
        cout << endl;
        obs.writeBit(1);
        obs.writeBits(0x01234567L, t);
        cout << "Written (before close): " << obs.written() << endl;
        obs.close();
        cout << "Written (after close): " << obs.written() << endl;
        ios.rdbuf()->pubseekpos(0);
        DefaultInputBitStream ibs(ios, 16384);
        ibs.readBit();
        ibs.readBits(t);

        cout << ((ibs.read() == uint64(t + 1)) ? "OK" : "KO") << endl;
        cout << "Read (before close): " << ibs.read() << endl;
        ibs.close();
        cout << "Read (after close): " << ibs.read() << endl;
    }

    for (int test = 1; test <= 10; test++) {
        stringbuf buffer;
        iostream ios(&buffer);
        DefaultOutputBitStream obs(ios, 16384);
        DebugOutputBitStream dbs(obs, cout);
        dbs.showByte(true);

        for (int i = 0; i < length; i++) {
            values[i] = rand();
            const int mask = (1 << (1 + (i % 30))) - 1;
            values[i] &= mask;
            cout << values[i] << " ";

            if ((i % 20) == 19)
                cout << endl;
        }

        cout << endl
             << endl;

        for (int i = 0; i < length; i++) {
            dbs.writeBits(values[i], 1 + (i % 30));
        }

        // Close first to force flush()
        dbs.close();

        if (test == 10) {
            try {
                cout << "\nTrying to write to closed stream" << endl;
                dbs.writeBit(1);
            } catch (const BitStreamException& e) {
                cout << "\nException: " << e.what() << endl;
            }
        }

        ios.rdbuf()->pubseekpos(0);
        istringstream is;
        char* cvalues = new char[4 * length];

        for (int i = 0; i < length; i++) {
            cvalues[4 * i] = (values[i] >> 24) & 0xFF;
            cvalues[4 * i + 1] = (values[i] >> 16) & 0xFF;
            cvalues[4 * i + 2] = (values[i] >> 8) & 0xFF;
            cvalues[4 * i + 3] = (values[i] >> 0) & 0xFF;
        }

        is.read(cvalues, length);

        DefaultInputBitStream ibs(ios, 16384);
        cout << endl
             << endl
             << "Read:" << endl;
        bool ok = true;

        for (int i = 0; i < length; i++) {
            int x = (int)ibs.readBits((1 + (i % 30)));
            cout << x;
            cout << ((x == values[i]) ? " " : "* ");
            ok &= (x == values[i]);

            if ((i % 20) == 19)
                cout << endl;
        }

        delete[] cvalues;
        ibs.close();
        res = (ok == true) ? 0 : 1;
        cout << endl;
        cout << endl
             << "Bits written: " << dbs.written() << endl;
        cout << endl
             << "Bits read: " << ibs.read() << endl;
        cout << endl
             << "\n" << (ok ? "Success" : "Failure") << endl;
        cout << endl;
        cout << endl;

        if (test == 10) {
            try {
                cout << "\nTrying to read from closed stream" << endl;
                ibs.readBit();
            } catch (const BitStreamException& e) {
                cout << "\nException: " << e.what() << endl;
            }
        }
    }

    delete[] values;
    return res;
}

int testBitStreamSpeed1(const string& fileName)
{
    // Test speed
    cout << "\nSpeed Test1" << endl;

    int values[] = { 3, 1, 4, 1, 5, 9, 2, 6, 5, 3, 5, 8, 9, 7, 9, 3,
        31, 14, 41, 15, 59, 92, 26, 65, 53, 35, 58, 89, 97, 79, 93, 32 };

    int iter = 150;
    uint64 written = 0;
    uint64 read = 0;
    double delta1 = 0, delta2 = 0;
    int nn = 100000 * 32;

    for (int test = 1; test <= iter; test++) {
        ofstream os(fileName.c_str(), std::ofstream::binary);
        DefaultOutputBitStream obs(os, 1024 * 1024);
        clock_t before = clock();

        for (int i = 0; i < nn; i++) {
            obs.writeBits((uint64)values[i % 32], 1 + (i & 63));
        }

        // Close first to force flush()
        obs.close();
        os.close();
        clock_t after = clock();
        delta1 += (after - before);
        written += obs.written();

        ifstream is(fileName.c_str(), std::ifstream::binary);
        DefaultInputBitStream ibs(is, 1024 * 1024);
        before = clock();

        for (int i = 0; i < nn; i++) {
            ibs.readBits(1 + (i & 63));
        }

        ibs.close();
        is.close();
        after = clock();
        delta2 += (after - before);
        read += ibs.read();
    }

    // MB = 1000 * 1000, MiB = 1024 * 1024
    double d = 8.0 * 1024.0 * 1024.0;
    cout << written << " bits written (" << (written / 1024 / 1024 / 8) << " MB)" << endl;
    cout << read << " bits read (" << (read / 1024 / 1024 / 8) << " MB)" << endl;
    cout << endl;
    cout << "Write [ms]         : " << (int)(delta1 / CLOCKS_PER_SEC * 1000) << endl;
    cout << "Throughput [MiB/s] : " << (int)((double)written / d / (delta1 / CLOCKS_PER_SEC)) << endl;
    cout << "Read [ms]          : " << (int)(delta2 / CLOCKS_PER_SEC * 1000) << endl;
    cout << "Throughput [MiB/s] : " << (int)((double)read / d / (delta2 / CLOCKS_PER_SEC)) << endl;
    return 0;
}

int testBitStreamCorrectnessAligned2()
{
    // Test correctness (kanzi::byte aligned)
    cout << "Correctness Test - write array - byte aligned" << endl;
    const int length = 100;
    kanzi::byte* input = new kanzi::byte[length];
    kanzi::byte* output = new kanzi::byte[length];
    int res = 0;
    srand((uint)time(nullptr));
    cout << "\nInitial" << endl;

    for (int test = 1; test <= 10; test++) {
        stringbuf buffer;
        iostream ios(&buffer);
        DefaultOutputBitStream obs(ios, 16384);
        DebugOutputBitStream dbs(obs, cout);
        dbs.showByte(true);

        for (int i = 0; i < length; i++) {
            input[i] = (kanzi::byte) rand();
            cout << (int(input[i]) & 0xFF) << " ";

            if ((i % 20) == 19)
                cout << endl;
        }

        cout << endl
             << endl;

        uint count = 8 + test*(20+(test&1)) + (test&3);
        dbs.writeBits(input, count);
        cout << obs.written() << endl;

        // Close first to force flush()
        dbs.close();

        if (test == 10) {
            try {
                cout << "\nTrying to write to closed stream" << endl;
                dbs.writeBit(1);
            } catch (const BitStreamException& e) {
                cout << "\nException: " << e.what() << endl;
            }
        }

        ios.rdbuf()->pubseekpos(0);
        istringstream is;
        char* cvalues = new char[length];

        for (int i = 0; i < length; i++) {
            cvalues[i] = char(input[i]) & 0xFF;
        }

        is.read(cvalues, length);

        DefaultInputBitStream ibs(ios, 16384);
        cout << endl
             << endl
             << "Read:" << endl;

        uint r = ibs.readBits(output, count);
        bool ok = r == count;

        if (ok == true) {
           for (uint i = 0; i < (r>>3); i++) {
               cout << (int(output[i]) & 0xFF);
               cout << ((output[i] == input[i]) ? " " : "* ");
               ok &= (output[i] == input[i]);

               if ((i % 20) == 19)
                   cout << endl;
           }
        }

        delete[] cvalues;
        ibs.close();
        res = (ok == true) ? 0 : 1;
        cout << endl;
        cout << endl
             << "Bits written: " << dbs.written() << endl;
        cout << endl
             << "Bits read: " << ibs.read() << endl;
        cout << endl
             << "\n" << (ok ? "Success" : "Failure") << endl;
        cout << endl;
        cout << endl;

        if (test == 10) {
            try {
                cout << "\nTrying to read from closed stream" << endl;
                ibs.readBit();
            } catch (const BitStreamException& e) {
                cout << "\nException: " << e.what() << endl;
            }
        }
    }

    delete[] input;
    delete[] output;
    return res;
}

int testBitStreamCorrectnessMisaligned2()
{
    // Test correctness (not kanzi::byte aligned)
    cout << "Correctness Test - write array - not byte aligned" << endl;
    const int length = 100;
    kanzi::byte* input = new kanzi::byte[length];
    kanzi::byte* output = new kanzi::byte[length];
    int res = 0;
    srand((uint)time(nullptr));
    cout << "\nInitial" << endl;

    for (int test = 1; test <= 10; test++) {
        stringbuf buffer;
        iostream ios(&buffer);
        DefaultOutputBitStream obs(ios, 16384);
        DebugOutputBitStream dbs(obs, cout);
        dbs.showByte(true);

        for (int i = 0; i < length; i++) {
            input[i] = (kanzi::byte) rand();
            cout << (int(input[i]) & 0xFF) << " ";

            if ((i % 20) == 19)
                cout << endl;
        }

        cout << endl
             << endl;

        uint count = 8 + test*(20+(test&1)) + (test&3);
        dbs.writeBit(0);
        dbs.writeBits(&input[1], count);

        // Close first to force flush()
        dbs.close();
        ios.rdbuf()->pubseekpos(0);
        istringstream is;
        char* cvalues = new char[4 * length];

        for (int i = 0; i < length; i++) {
            cvalues[i] = char(input[i]) & 0xFF;
        }

        is.read(cvalues, length);

        DefaultInputBitStream ibs(ios, 16384);
        cout << endl
             << endl
             << "Read:" << endl;

        ibs.readBit();
        uint r = ibs.readBits(&output[1], count);
        bool ok = r == count;

        if (ok == true) {
           for (uint i = 1; i < 1 + (r>>3); i++) {
               cout << (int(output[i]) & 0xFF);
               cout << ((output[i] == input[i]) ? " " : "* ");
               ok &= (output[i] == input[i]);

               if ((i % 20) == 19)
                   cout << endl;
           }
        }

        delete[] cvalues;
        ibs.close();
        res = (ok == true) ? 0 : 1;
        cout << endl;
        cout << endl
             << "Bits written: " << dbs.written() << endl;
        cout << endl
             << "Bits read: " << ibs.read() << endl;
        cout << endl
             << "\n" << (ok ? "Success" : "Failure") << endl;
        cout << endl;
        cout << endl;
    }

    delete[] input;
    delete[] output;
    return res;
}

int testSeek(const string& name)
{
#if !defined(_MSC_VER) || _MSC_VER > 1500
    // Test correctness (not kanzi::byte aligned)
    cout << endl << "Seek Test" << endl << endl;
    kanzi::byte input[256];
    kanzi::byte output[256];

    for (int i = 0; i < 256; i++)
       input[i] = kanzi::byte(i);

    cout << "Test OutputBitStream" << endl;
    ofstream ofs(name.c_str(), ios_base::out | ios_base::binary);
    DefaultOutputBitStream obs(ofs);

    for (int i = 0; i < 128; i++)
       obs.writeBits(uint64(0xAA), 8);

    obs.seek(8 * 32);
    obs.writeBits(&input[10], 8 * 32);
    obs.seek(8 * 2);
    obs.writeBits(&input[100], 8 * 32);
    obs.close();
    ofs.close();
    cout << "Bits written: " << obs.written() << endl;

    ifstream chk(name.c_str(), ios_base::in | ios_base::binary);
    chk.read(reinterpret_cast<char*>(output), 128);
    chk.close();

    for (int i = 0; i < 128; i++) {
       kanzi::byte expected = kanzi::byte(0xAA);

       if ((i >= 2) && (i < 34))
           expected = input[98 + i];
       else if ((i >= 32) && (i < 64))
           expected = input[i - 22];

       if (output[i] != expected) {
          cout << "Write failure at index " << i << endl;
          remove(name.c_str());
          return 1;
       }
    }

    remove(name.c_str());

    // Seeking writes a padded byte, but only the caller's bits count.
    stringbuf seekBuffer;
    ostream seekOutput(&seekBuffer);
    DefaultOutputBitStream seekStream(seekOutput, 1024);
    uint64 expectedBits = 0;

    for (uint bits = 1; bits < 8; bits++) {
        seekStream.writeBits(uint64(1), bits);
        expectedBits += bits;

        if (!seekStream.seek(8 * bits) || (seekStream.written() != expectedBits)) {
            cout << "Incorrect bit count after unaligned seek" << endl;
            return 1;
        }
    }

    seekStream.close();

    if ((seekStream.written() != expectedBits) || (seekBuffer.str().size() != 7)) {
        cout << "Incorrect size after closing seek stream" << endl;
        return 1;
    }

    cout << endl;
    cout << "Test InputBitStream" << endl;

    for (int i = 0; i < 256; i++)
        input[i] = kanzi::byte(i);

    ofstream ofs2(name.c_str(), ios_base::out | ios_base::binary);
    ofs2.write(reinterpret_cast<const char*>(input), 256);
    ofs2.close();
    ifstream ifs(name.c_str(), ios_base::in | ios_base::binary);
    DefaultInputBitStream ibs(ifs);
    memset(output, 0, 256);
    ibs.readBits(&output[0], 8 * 16);

    for (int i = 0; i < 16; i++) {
       if (output[i] != kanzi::byte(i)) {
          cout << "Read failure" << endl;
          remove(name.c_str());
          return 1;
       }
    }

    // Positions in bytes
    int64 positions[5] = { 50, 0, 20, 33, 0 };
    memset(output, 0, 256);

    for (int i = 0; i < 5; i ++) {
       int64 pos = positions[i];
       cout << "Seek " << pos << endl;
       ibs.seek(8 * pos);

       if (ibs.tell() != 8 * pos) {
          cout << "Seek/tell mismatch" << endl;
          remove(name.c_str());
          return 2;
       }

       if (ibs.tell() != 8 * ifs.tellg()) {
          cout << "Seek/tell mismatch" << endl;
          remove(name.c_str());
          return 3;
       }

       cout << "Read bits at position " << pos << endl;
       ibs.readBits(&output[pos], 8 * 10);
       int64 r = ibs.readBits(8);

       if (r != pos + 10) {
          cout << "Incorrect number of read bits" << endl;
          remove(name.c_str());
          return 4;
       }

       for (int j = 0; j < 10; j++) {
          if (output[pos + j] != kanzi::byte(pos + j)) {
             cout << "Read failure" << endl;
             remove(name.c_str());
             return 5;
          }
       }

       cout << "OK" << endl;
    }

    cout << "Bits read: " << ibs.read() << endl;
    remove(name.c_str());
    cout << endl << "Success" << endl;
#endif
    return 0;
}

int testBitStreamSpeed2(const string& fileName)
{
    // Test speed
    cout << "\nSpeed Test2" << endl;

    kanzi::byte values[] = { (kanzi::byte)3, (kanzi::byte)1, (kanzi::byte)4, (kanzi::byte)1, (kanzi::byte)5,(kanzi::byte) 9, (kanzi::byte)2, (kanzi::byte)6,
        (kanzi::byte)5, (kanzi::byte)3, (kanzi::byte)5, (kanzi::byte)8, (kanzi::byte)9, (kanzi::byte)7, (kanzi::byte)9, (kanzi::byte)3,
        (kanzi::byte)31, (kanzi::byte)14, (kanzi::byte)41, (kanzi::byte)15, (kanzi::byte)59, (kanzi::byte)92, (kanzi::byte)26, (kanzi::byte)65,
        (kanzi::byte)53, (kanzi::byte)35, (kanzi::byte)58, (kanzi::byte)89, (kanzi::byte)97, (kanzi::byte)79, (kanzi::byte)93, (kanzi::byte)32 };

    int iter = 150;
    uint64 written = 0;
    uint64 read = 0;
    double delta1 = 0, delta2 = 0;
    kanzi::byte* input = new kanzi::byte[3250000*32];
    kanzi::byte* output = new kanzi::byte[3250000*32];

    for (int i = 0; i < 3250000; i++) {
        memcpy(&input[i*32], &values[0], 32);
    }

    for (int test = 1; test <= iter; test++) {
        ofstream os(fileName.c_str(), std::ofstream::binary);
        DefaultOutputBitStream obs(os, 1024 * 1024);
        clock_t before = clock();

        obs.writeBits(input, 3250000*32);

        // Close first to force flush()
        obs.close();
        os.close();
        clock_t after = clock();
        delta1 += (after - before);
        written += obs.written();

        ifstream is(fileName.c_str(), std::ifstream::binary);
        DefaultInputBitStream ibs(is, 1024 * 1024);
        before = clock();

        ibs.readBits(output, 3250000*32);

        ibs.close();
        is.close();
        after = clock();
        delta2 += (after - before);
        read += ibs.read();
    }

    // MiB = 1024 * 1024, MB = 1000 * 1000
    double d = 1024.0 * 8192.0;
    cout << written << " bits written (" << (written / 1024 / 1024 / 8) << " MiB)" << endl;
    cout << read << " bits read (" << (read / 1024 / 1024 / 8) << " MiB)" << endl;
    cout << endl;
    cout << "Write [ms]         : " << (int)(delta1 / CLOCKS_PER_SEC * 1000) << endl;
    cout << "Throughput [MiB/s] : " << (int)((double)written / d / (delta1 / CLOCKS_PER_SEC)) << endl;
    cout << "Read [ms]          : " << (int)(delta2 / CLOCKS_PER_SEC * 1000) << endl;
    cout << "Throughput [MiB/s] : " << (int)((double)read / d / (delta2 / CLOCKS_PER_SEC)) << endl;

    delete[] input;
    delete[] output;
    return 0;
}

int testHasMoreToRead()
{
    cout << endl << "hasMoreToRead Test" << endl << endl;
    stringbuf buffer;
    iostream ios(&buffer);
    const char value = char(0xAB);
    ios.write(&value, 1);
    ios.rdbuf()->pubseekpos(0);
    DefaultInputBitStream ibs(ios, 1024);

    if (ibs.hasMoreToRead() == false) {
        cout << "Unexpected end of stream" << endl;
        return 1;
    }

    if (ibs.hasMoreToRead() == false) {
        cout << "Repeated probe lost buffered data" << endl;
        return 2;
    }

    if (ibs.readBits(8) != 0xAB) {
        cout << "Read failure" << endl;
        return 3;
    }

    if (ibs.hasMoreToRead() == true) {
        cout << "Unexpected data after end of stream" << endl;
        return 4;
    }

    cout << "Success" << endl;
    return 0;
}

int testInputErrorState()
{
    cout << endl << "Input Error-State Test" << endl << endl;
    stringbuf buffer;
    iostream ios(&buffer);
    ios.setstate(ios_base::failbit);
    DefaultInputBitStream ibs(ios, 1024);

    try {
        ibs.hasMoreToRead();
        cout << "Expected input error" << endl;
        return 1;
    }
    catch (const BitStreamException& e) {
        if (e.error() != BitStreamException::INPUT_OUTPUT) {
            cout << "Unexpected exception code: " << e.error() << endl;
            return 2;
        }
    }

    cout << "Success" << endl;
    return 0;
}

int testOutputErrorState()
{
    cout << endl << "Output Error-State Test" << endl << endl;
    stringbuf buffer;
    iostream ios(&buffer);
    DefaultOutputBitStream obs(ios, 1024);
    obs.writeBits(0xAB, 8);
    ios.setstate(ios_base::failbit);

    try {
        obs.close();
        cout << "Expected output error" << endl;
        return 1;
    }
    catch (const BitStreamException& e) {
        if (e.error() != BitStreamException::INPUT_OUTPUT) {
            cout << "Unexpected exception code: " << e.error() << endl;
            return 2;
        }
    }

    cout << "Success" << endl;
    return 0;
}


int testBitStreamBufferBoundary()
{
    cout << "Correctness Test - readBits across internal buffer tail" << endl;
    const uint bufSize = 1024;
    const uint totalBytes = bufSize * 2 + 512;
    string payload(totalBytes, '\0');

    for (uint i = 0; i < totalBytes; i++)
        payload[i] = char((i * 131 + 17) & 0xFF);

    kanzi::byte tmp[bufSize];

    for (uint bitOffset = 0; bitOffset < 8; bitOffset++) {
        for (uint tailRem = 1; tailRem <= 7; tailRem++) {
            stringbuf sb(payload);
            iostream ios(&sb);
            DefaultInputBitStream ibs(ios, bufSize);

            uint bitPos = 0;

            if (bitOffset > 0) {
                const uint64 got = ibs.readBits(bitOffset);
                const uint64 exp = uint64(uint8(payload[0])) >> (8 - bitOffset);

                if (got != exp) {
                    cout << "Bit offset mismatch: bitOffset=" << bitOffset << " tailRem=" << tailRem << endl;
                    return 1;
                }

                bitPos += bitOffset;
            }

            // Advance via array read so _position lands at bufSize - tailRem
            const uint arrBytes = bufSize - tailRem - (bitOffset > 0 ? 1 : 0);
            ibs.readBits(tmp, arrBytes * 8);

            for (uint i = 0; i < arrBytes; i++) {
                const uint bIdx = bitPos >> 3;
                const uint shift = bitPos & 7;
                uint8 expByte = uint8(payload[bIdx]);

                if (shift != 0)
                    expByte = uint8((uint(uint8(payload[bIdx])) << shift) | (uint(uint8(payload[bIdx + 1])) >> (8 - shift)));

                if (uint8(tmp[i]) != expByte) {
                    cout << "Array read mismatch at byte " << i << " (bitOffset=" << bitOffset
                         << ", tailRem=" << tailRem << ")" << endl;
                    return 2;
                }

                bitPos += 8;
            }

            // Read 64, 64, and 32 bits directly across the buffer boundary
            const uint widths[3] = { 64, 64, 32 };

            for (int w = 0; w < 3; w++) {
                const uint count = widths[w];
                const uint64 got = ibs.readBits(count);
                uint64 exp = 0;

                for (uint b = 0; b < count; b++) {
                    const uint p = bitPos + b;
                    const uint64 bit = (uint64(uint8(payload[p >> 3])) >> (7 - (p & 7))) & 1;
                    exp = (exp << 1) | bit;
                }

                if (got != exp) {
                    cout << "Boundary readBits(" << count << ") mismatch (bitOffset=" << bitOffset
                         << ", tailRem=" << tailRem << "): got " << got << ", expected " << exp << endl;
                    return 3;
                }

                bitPos += count;
            }

            if (ibs.read() != uint64(bitPos)) {
                cout << "Bit count mismatch (bitOffset=" << bitOffset << ", tailRem=" << tailRem
                     << "): got " << ibs.read() << ", expected " << bitPos << endl;
                return 4;
            }

            ibs.close();
        }
    }

    cout << "Success" << endl;
    return 0;
}

int testWriteBitsUpperBitMasking()
{
    cout << endl << "WriteBits Upper-Bit Masking Test" << endl << endl;

    for (uint prefixBits = 1; prefixBits <= 16; prefixBits++) {
        for (uint count = 1; count <= 63; count++) {
            stringbuf buffer;
            iostream ios(&buffer);
            DefaultOutputBitStream obs(ios, 1024);
            const uint64 mask = ~uint64(0) >> (64 - count);
            const uint64 payload = 0x123456789ABCDEF0ULL & mask;
            const uint64 dirtyValue = payload | ~mask;

            // Prefix with zeros so any leaked high bit from dirtyValue flips a prefix bit to 1.
            obs.writeBits(uint64(0), prefixBits);
            obs.writeBits(dirtyValue, count);
            obs.close();

            ios.rdbuf()->pubseekpos(0);
            DefaultInputBitStream ibs(ios, 1024);
            const uint64 gotPrefix = ibs.readBits(prefixBits);
            const uint64 gotPayload = ibs.readBits(count);
            ibs.close();

            if ((gotPrefix != 0) || (gotPayload != payload)) {
                cout << "Upper-bit leak for prefixBits=" << prefixBits
                     << ", count=" << count << endl;
                return 1;
            }
        }
    }

    cout << "Success" << endl;
    return 0;
}


#ifdef __GNUG__
int main(int argc, const char* argv[])
#else
int TestDefaultBitStream_main(int argc, const char* argv[])
#endif
{
    bool doPerf = true;

    if (argc <= 1) {
        cout << "Missing temp output file" << endl;
        exit(1);
    }

    if (argc > 2) {
        string str = argv[2];
        transform(str.begin(), str.end(), str.begin(), safeToUpper);
        doPerf = str != "-NOPERF";
    }

    int res = 0;

    try {
       string fileName = argv[1];
       struct STAT buffer;

       if ((STAT(fileName.c_str(), &buffer) == 0) && S_ISDIR(buffer.st_mode)) {
          cout << "Temp output path must be a file, not a directory" << endl;
          return 1;
       }

       res |= testBitStreamCorrectnessAligned1();
       res |= testBitStreamCorrectnessAligned2();
       res |= testBitStreamCorrectnessMisaligned1();
       res |= testBitStreamCorrectnessMisaligned2();
       res |= testBitStreamBufferBoundary();
       res |= testWriteBitsUpperBitMasking();
       res |= testHasMoreToRead();
       res |= testInputErrorState();
       res |= testOutputErrorState();
       res |= testSeek(fileName);

       if (doPerf == true) {
          res |= testBitStreamSpeed1(fileName);
          res |= testBitStreamSpeed2(fileName);
       }
    } catch (const kanzi::IOException& e) {
       cout << "Exception: " << e.what() << endl;
       res = 99;
    } catch (const BitStreamException& e) {
       cout << "Exception: " << e.what() << endl;
       res = 99;
    }

    return res;
}
