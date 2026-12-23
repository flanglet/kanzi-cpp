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
#ifndef knz_concurrent
#define knz_concurrent

#include "types.hpp"

#if __cplusplus >= 201103L || (defined(_MSC_VER) && _MSC_VER >= 1700)
    // C++ 11 (or partial)
    #include <atomic>
    #define HAVE_STD_ATOMICS 1

    #ifndef CONCURRENCY_DISABLED
        #ifdef __clang__
            // Process clang first because it may define __GNUC__ with an old version
            #define CONCURRENCY_ENABLED
        #elif __GNUC__
            // Require g++ 5.0 minimum, 4.8.4 generates exceptions on futures (?)
            #if ((__GNUC__ << 16) + __GNUC_MINOR__ >= (5 << 16) + 0)
                #define CONCURRENCY_ENABLED
            #endif
        #else
            #define CONCURRENCY_ENABLED
        #endif
    #endif
#else
    #define HAVE_STD_ATOMICS 0
#endif


#ifdef CONCURRENCY_ENABLED
   #include <cstddef>
   #include <cstring>
   #include <vector>
   #include <memory>
   #include <thread>
   #include <mutex>
   #include <condition_variable>
   #include <future>
   #include <functional>
   #include <type_traits>
   #if __cplusplus >= 201703L
   #include <tuple>
   #endif
   #include <stdexcept>

   #ifdef __x86_64__
      #ifdef __clang__
          #define CPU_PAUSE() __builtin_ia32_pause()
      #elif __GNUC__
          #define CPU_PAUSE() __builtin_ia32_pause()
      #elif _MSC_VER
          #include <immintrin.h>
          #define CPU_PAUSE() _mm_pause()
      #else
         #define CPU_PAUSE() std::this_thread::yield()
      #endif
   #elif defined(__aarch64__) || defined(_M_ARM64)
      #ifdef _MSC_VER
          #include <intrin.h>
          #define CPU_PAUSE() __yield()
      #else
          #define CPU_PAUSE() __asm__ __volatile__("yield" ::: "memory")
      #endif
   #else
      #define CPU_PAUSE() std::this_thread::yield()
   #endif
#else
   #define CPU_PAUSE()
#endif


template <class T>
class Task {
    public:
        Task() {}
        Task(const Task&) {}
        Task& operator=(const Task&) { return *this; }
        virtual ~Task() {}
        virtual T run() = 0;
};


#ifdef CONCURRENCY_ENABLED
   namespace kanzi {
   class ThreadPool FINAL {
   public:
       explicit ThreadPool(int threads = 8);

       ThreadPool(const ThreadPool&) = delete;
       ThreadPool& operator=(const ThreadPool&) = delete;
       ThreadPool(ThreadPool&&) = delete;
       ThreadPool& operator=(ThreadPool&&) = delete;

       template<class F, class... Args>
#if __cplusplus >= 201703L // result_of deprecated from C++17
       std::future<std::invoke_result_t<F, Args...>> schedule(F&& f, Args&&... args);
#else
       std::future<typename std::result_of<F(Args...)>::type> schedule(F&& f, Args&&... args);
#endif

       ~ThreadPool() noexcept;

   private:
       // Lightweight move-only callable avoiding shared_ptr + std::function overhead.
       class MoveOnlyTask {
       public:
           MoveOnlyTask() noexcept : _ops(nullptr) {}

           template<class F, typename std::enable_if<!std::is_same<typename std::decay<F>::type, MoveOnlyTask>::value, int>::type = 0>
           explicit MoveOnlyTask(F&& f) : _ops(nullptr) {
               using Fn = typename std::decay<F>::type;
               init(std::forward<F>(f),
                   std::integral_constant<bool, (sizeof(Fn) <= STORAGE_SIZE) && (alignof(Fn) <= alignof(std::max_align_t))>());
           }

           MoveOnlyTask(MoveOnlyTask&& other) noexcept : _ops(other._ops) {
               if (_ops != nullptr) {
                   _ops->move(other._storage, _storage);
                   other._ops = nullptr;
               }
           }

           MoveOnlyTask& operator=(MoveOnlyTask&& other) noexcept {
               if (this != &other) {
                   reset();
                   _ops = other._ops;

                   if (_ops != nullptr) {
                       _ops->move(other._storage, _storage);
                       other._ops = nullptr;
                   }
               }

               return *this;
           }

           ~MoveOnlyTask() noexcept { reset(); }

           void operator()() {
               if (_ops != nullptr)
                   _ops->invoke(_storage);
           }

           MoveOnlyTask(const MoveOnlyTask&) = delete;
           MoveOnlyTask& operator=(const MoveOnlyTask&) = delete;

       private:
           struct Ops {
               void (*invoke)(void*);
               void (*move)(void*, void*) noexcept;
               void (*destroy)(void*) noexcept;
           };

           template<class Fn>
           static const Ops* inlineOps() noexcept {
               static const Ops ops = {
                   [](void* s) { (*static_cast<Fn*>(s))(); },
                   [](void* src, void* dst) noexcept {
                       Fn* p = static_cast<Fn*>(src);
                       ::new (dst) Fn(std::move(*p));
                       p->~Fn();
                   },
                   [](void* s) noexcept { static_cast<Fn*>(s)->~Fn(); }
               };
               return &ops;
           }

           template<class Fn>
           static const Ops* heapOps() noexcept {
               static const Ops ops = {
                   [](void* s) {
                       Fn* p;
                       std::memcpy(&p, s, sizeof(p));
                       (*p)();
                   },
                   [](void* src, void* dst) noexcept { std::memcpy(dst, src, sizeof(Fn*)); },
                   [](void* s) noexcept {
                       Fn* p;
                       std::memcpy(&p, s, sizeof(p));
                       delete p;
                   }
               };
               return &ops;
           }

           template<class F>
           void init(F&& f, std::true_type) {
               using Fn = typename std::decay<F>::type;
               ::new (_storage) Fn(std::forward<F>(f));
               _ops = inlineOps<Fn>();
           }

           template<class F>
           void init(F&& f, std::false_type) {
               using Fn = typename std::decay<F>::type;
               Fn* p = new Fn(std::forward<F>(f));
               std::memcpy(_storage, &p, sizeof(p));
               _ops = heapOps<Fn>();
           }

           void reset() noexcept {
               if (_ops != nullptr) {
                   _ops->destroy(_storage);
                   _ops = nullptr;
               }
           }

           static const size_t STORAGE_SIZE = sizeof(void*) * 4;
           alignas(std::max_align_t) unsigned char _storage[STORAGE_SIZE];
           const Ops* _ops;
       };

       void pushTask(MoveOnlyTask&& task);
       MoveOnlyTask popTask() noexcept;

       std::vector<std::thread> _workers;
       std::vector<MoveOnlyTask> _tasks;
       size_t _head;
       size_t _count;
       std::mutex _mutex;
       std::condition_variable _condition;
       bool _stop;
   };


   inline void ThreadPool::pushTask(MoveOnlyTask&& task)
   {
       if (_count == _tasks.size()) {
           const size_t oldCap = _tasks.size();
           const size_t newCap = (oldCap == 0) ? 64 : (oldCap << 1);
           std::vector<MoveOnlyTask> newTasks(newCap);

           if (oldCap > 0) {
               const size_t mask = oldCap - 1;

               for (size_t i = 0; i < _count; i++)
                   newTasks[i] = std::move(_tasks[(_head + i) & mask]);
           }

           _tasks.swap(newTasks);
           _head = 0;
       }

       _tasks[(_head + _count) & (_tasks.size() - 1)] = std::move(task);
       _count++;
   }


   inline ThreadPool::MoveOnlyTask ThreadPool::popTask() noexcept
   {
       MoveOnlyTask task = std::move(_tasks[_head]);
       _head = (_head + 1) & (_tasks.size() - 1);
       _count--;
       return task;
   }


   inline ThreadPool::ThreadPool(int threads)
       :   _tasks(64)
       ,   _head(0)
       ,   _count(0)
       ,   _stop(false)
   {
       if ((threads <= 0) || (threads > 1024))
           throw std::invalid_argument("The number of threads must be in [1..1024]");

       _workers.reserve(size_t(threads));

       // Start and run threads
       try {
           for (int i = 0; i < threads; i++)
               _workers.emplace_back(
                   [this]
                   {
                       for(;;)
                       {
                           MoveOnlyTask task;

                           {
                               std::unique_lock<std::mutex> lock(_mutex);
                               _condition.wait(lock,
                                   [this] { return _stop || (_count > 0); });

                               if (_stop && (_count == 0))
                                   return;

                               task = popTask();
                           }

                           task();
                       }
                   }
               );
       }
       catch (...) {
           {
               std::unique_lock<std::mutex> lock(_mutex);
               _stop = true;
           }

           _condition.notify_all();

           for (std::thread& w : _workers) {
               if (w.joinable())
                   w.join();
           }

           throw;
       }
   }


   template<class F, class... Args>
#if __cplusplus >= 201703L // result_of deprecated from C++17
   std::future<std::invoke_result_t<F, Args...>> ThreadPool::schedule(F&& f, Args&&... args)
   {
       using return_type = std::invoke_result_t<F, Args...>;
#else
   std::future<typename std::result_of<F(Args...)>::type> ThreadPool::schedule(F&& f, Args&&... args)
   {
       using return_type = typename std::result_of<F(Args...)>::type;
#endif

       #if __cplusplus >= 201703L
       std::packaged_task<return_type()> task(
           [fn = std::forward<F>(f), params = std::make_tuple(std::forward<Args>(args)...)]() mutable -> return_type {
               return std::apply(std::move(fn), std::move(params));
           }
       );
       #else
       std::packaged_task<return_type()> task(
           std::bind(std::forward<F>(f), std::forward<Args>(args)...)
       );
       #endif

       std::future<return_type> res = task.get_future();

       {
           std::unique_lock<std::mutex> lock(_mutex);

           if (_stop == true)
               throw std::runtime_error("ThreadPool stopped");

           pushTask(MoveOnlyTask(std::move(task)));
       }

       _condition.notify_one();
       return res;
   }


   // the destructor joins all threads
   inline ThreadPool::~ThreadPool() noexcept
   {
       try {
           {
               std::unique_lock<std::mutex> lock(_mutex);
               _stop = true;
           }

           _condition.notify_all();

           for (std::thread& w : _workers) {
               if (w.joinable())
                   w.join();
           }
       }
       catch (...) {
       }
   }
   } // namespace kanzi



    template<class T>
    class BoundedConcurrentQueue {
    public:
        BoundedConcurrentQueue(int nbItems, T* data) : _index(0), _size(nbItems), _data(data) {}

        ~BoundedConcurrentQueue() { }

        BoundedConcurrentQueue(const BoundedConcurrentQueue&) = delete;
        BoundedConcurrentQueue& operator=(const BoundedConcurrentQueue&) = delete;

        T* get() { int idx = _index.fetch_add(1, std::memory_order_relaxed); return (idx >= _size) ? nullptr : &_data[idx]; }

        void clear() { _index.store(_size, std::memory_order_relaxed); }

    private:
        std::atomic_int _index;
        int _size;
        T* _data;
    };

#endif


#if HAVE_STD_ATOMICS
    typedef std::atomic_int atomic_int_t;

    #define LOAD_ATOMIC(a)  ((a).load(std::memory_order_acquire))
    #define STORE_ATOMIC(a, v) ((a).store((v), std::memory_order_release))
    #define EXCHANGE_ATOMIC(a, v)  ((a).exchange((v), std::memory_order_acq_rel))
    #define FETCH_ADD_ATOMIC(a, v) ((a).fetch_add((v), std::memory_order_acq_rel))
    #define COMPARE_EXCHANGE_ATOMIC(obj, expected, desired) \
                                    ((obj).compare_exchange_strong((expected), (desired), \
                                    std::memory_order_acq_rel, std::memory_order_acquire))

#else

    typedef int atomic_int_t;
    #define LOAD_ATOMIC(a) (a)
    #define STORE_ATOMIC(a, v)  ((a) = (v))
    #define EXCHANGE_ATOMIC(a, v)  exchange_atomic_int((a), (v))
    #define FETCH_ADD_ATOMIC(a, v)  fetch_add_atomic_int((a), (v))
    #define COMPARE_EXCHANGE_ATOMIC(obj, expected, desired) \
                                    compare_exchange_fallback((obj), (expected), (desired))

    inline int exchange_atomic_int(int& a, int v)
    {
        int old = a;
        a = v;
        return old;
    }

    inline int fetch_add_atomic_int(int& a, int v)
    {
        int old = a;
        a += v;
        return old;
    }

    inline bool compare_exchange_fallback(int& obj, int& expected, int desired)
    {
        if (obj == expected) {
            obj = desired;
            return true;
        } else {
            expected = obj; // update expected on failure
            return false;
        }
    }

#endif


#endif
