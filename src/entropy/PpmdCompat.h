/* PpmdCompat.h -- Minimal 7zip compatibility layer for PPMd
 *
 * Provides only the types, macros, and interfaces that PPMd source files
 * require from the 7zip SDK. Extracted from 7zTypes.h, Compiler.h, CpuArch.h.
 *
 * Original 7zip code is Public domain by Igor Pavlov.
 * This compatibility layer is provided under Apache License 2.0.
 */

#ifndef KNZ_PPMD_COMPAT_H
#define KNZ_PPMD_COMPAT_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#ifdef __cplusplus
  #define EXTERN_C_BEGIN extern "C" {
  #define EXTERN_C_END }
#else
  #define EXTERN_C_BEGIN
  #define EXTERN_C_END
#endif

EXTERN_C_BEGIN

/* ---------- Basic types (from 7zTypes.h) ---------- */

typedef unsigned char  Byte;
typedef unsigned short UInt16;
typedef int            Int32;
typedef unsigned int   UInt32;
typedef int64_t        Int64;
typedef uint64_t       UInt64;
typedef int            BoolInt;

#ifndef True
  #define True 1
  #define False 0
#endif

/* ---------- Compiler macros (from 7zTypes.h / Compiler.h) ---------- */

#if defined(_MSC_VER)
  #define Z7_FORCE_INLINE __forceinline
  #define Z7_NO_INLINE __declspec(noinline)
#elif defined(__GNUC__) || defined(__clang__)
  #define Z7_FORCE_INLINE __attribute__((always_inline)) inline
  #define Z7_NO_INLINE __attribute__((noinline))
#else
  #define Z7_FORCE_INLINE inline
  #define Z7_NO_INLINE
#endif

#define Z7_C_IFACE_DECL(a) \
  typedef struct a a; \
  typedef const a * a##Ptr; \
  struct a

#define Z7_C_IFACE_CONST_DECL(a) \
  typedef struct a a; \
  typedef const a * a##Ptr; \
  struct a

/* ---------- CPU detection (from CpuArch.h) ---------- */

#if defined(__x86_64__) || defined(_M_X64) || defined(__amd64__)
  #define MY_CPU_AMD64
  #define MY_CPU_NAME "x64"
  #define MY_CPU_SIZEOF_POINTER 8
  #define MY_CPU_64BIT
  #define MY_CPU_LE_UNALIGN
  #define MY_CPU_LE
#elif defined(__i386__) || defined(_M_IX86)
  #define MY_CPU_X86
  #define MY_CPU_NAME "x86"
  #define MY_CPU_SIZEOF_POINTER 4
  #define MY_CPU_LE_UNALIGN
  #define MY_CPU_LE
#elif defined(__aarch64__) || defined(_M_ARM64)
  #define MY_CPU_ARM64
  #define MY_CPU_NAME "arm64"
  #define MY_CPU_SIZEOF_POINTER 8
  #define MY_CPU_64BIT
  #define MY_CPU_LE
  #if defined(__ARM_FEATURE_UNALIGNED)
    #define MY_CPU_LE_UNALIGN
  #endif
#elif defined(__arm__) || defined(_M_ARM)
  #define MY_CPU_ARM
  #define MY_CPU_NAME "arm"
  #define MY_CPU_SIZEOF_POINTER 4
  #define MY_CPU_LE
#else
  /* Unknown CPU: assume little-endian, aligned access only */
  #define MY_CPU_SIZEOF_POINTER ((int)sizeof(void *))
  #if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_BIG_ENDIAN__
    #define MY_CPU_BE
  #else
    #define MY_CPU_LE
  #endif
#endif

#if defined(_MSC_VER)
  #define MY_CPU_pragma_pack_push_1 __pragma(pack(push, 1))
  #define MY_CPU_pragma_pop         __pragma(pack(pop))
#elif defined(__GNUC__) || defined(__clang__)
  #define MY_CPU_pragma_pack_push_1 _Pragma("pack(push, 1)")
  #define MY_CPU_pragma_pop         _Pragma("pack(pop)")
#else
  #define MY_CPU_pragma_pack_push_1
  #define MY_CPU_pragma_pop
#endif

#if defined(_MSC_VER)
  #define MY_ALIGN(n) __declspec(align(n))
#elif defined(__GNUC__) || defined(__clang__)
  #define MY_ALIGN(n) __attribute__((aligned(n)))
#elif defined(__cplusplus) && __cplusplus >= 201103L
  #define MY_ALIGN(n) alignas(n)
#else
  #define MY_ALIGN(n)
#endif

/* ---------- I/O interfaces (from 7zTypes.h) ---------- */

Z7_C_IFACE_DECL (IByteIn)
{
  Byte (*Read)(IByteInPtr p); /* reads one byte, returns 0 in case of EOF or error */
};
#define IByteIn_Read(p) (p)->Read(p)

Z7_C_IFACE_DECL (IByteOut)
{
  void (*Write)(IByteOutPtr p, Byte b);
};
#define IByteOut_Write(p, b) (p)->Write(p, b)

/* ---------- Memory allocator (from 7zTypes.h) ---------- */

typedef struct ISzAlloc ISzAlloc;
typedef const ISzAlloc * ISzAllocPtr;

struct ISzAlloc
{
  void *(*Alloc)(ISzAllocPtr p, size_t size);
  void (*Free)(ISzAllocPtr p, void *address); /* address can be 0 */
};

#define ISzAlloc_Alloc(p, size) (p)->Alloc(p, size)
#define ISzAlloc_Free(p, a)     (p)->Free(p, a)

EXTERN_C_END

#endif /* KNZ_PPMD_COMPAT_H */
