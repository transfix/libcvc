/*
  Copyright 2026 The University of Texas at Austin

  This file is part of libcvc.

  libcvc is free software; you can redistribute it and/or
  modify it under the terms of the GNU Lesser General Public
  License version 2.1 as published by the Free Software Foundation.
*/

// cvc::algo::rounded(): a product that no compiler fuses with the add it feeds, so an inline header
// helper that multiplies and adds gives the same bits in every translation unit, whatever that TU's
// -ffp-contract or /fp.
//
// A compiler may fuse a product and the sum it feeds into one fused multiply-add (an FMA), which
// rounds once where the source rounds twice: clang by default, within one expression
// (-ffp-contract=on), where the target has an FMA (aarch64; x86-64 with -mfma); gcc across
// statements (-ffp-contract=fast, its C++ default); MSVC under /fp:contract and /fp:fast. libcvc's
// deterministic sources are built without contraction (src/cvc/CMakeLists.txt), and the
// cross-platform goldens are their results. An inline function is compiled again in each caller's
// TU with that TU's flags, and in a shared Debug build on macOS dyld binds libcvc's own calls to
// the first copy it loads, which can be a test executable's contracted one (libcvc#1606). So such a
// helper rounds each product before anything is added to it, and is defined outside its class
// (for MSVC, below):
//
//   inline double grid::x_of(int i) const noexcept { return origin_x + algo::rounded(i * dx); }
//
// - gcc and clang on aarch64 and x86-64: rounded()'s empty asm takes the product, and no add can be
//   fused with a value the optimizer cannot see (glibc's math_opt_barrier is the same asm). It
//   emits no instruction and stays inline. The pragmas are not enough: clang disregards
//   `#pragma clang fp contract(off)` and `#pragma STDC FP_CONTRACT OFF` under -ffp-contract=fast,
//   and gcc ignores both. Named temporaries stop only -ffp-contract=on. gcc's
//   __builtin_assoc_barrier works, but clang has no such builtin.
// - MSVC has no inline asm on x64 or arm64: put the helper's definition inside
//     #if defined(_MSC_VER) && !defined(__clang__)
//     #pragma float_control(push)
//     #pragma fp_contract(off)
//     #endif
//   ... and `#pragma float_control(pop)` after it, at namespace scope. A member defined inside its
//   class body keeps contracting under /fp:contract and /fp:fast even with the pragmas around it
//   there (MSVC 19.44), so it is declared in the class and defined after it. Under /fp:precise
//   and /fp:strict (libcvc's default) MSVC never contracts.
// - Other targets get no barrier. wasm32 has no scalar FMA; a target with one (32-bit Arm, RISC-V,
//   POWER) needs its register constraint added here.
//
// cvc/physics/types.h keeps a copy of its own (physics::detail::rounded), because the physics
// headers include only the standard library; change the two together. This header includes
// nothing, so any libcvc header may use it (cvc::ocean may include only cvc::algo).
// Checked (libcvc#1635, and the ocean and height_field helpers after it) in the generated code of
// clang 20 and 22 for arm64 macOS, and in result bits over random inputs on an x86-64 with FMA
// (gcc 16, clang 20, MSVC 19.44, clang-cl 22): out of line at -O0, inlined at -O2, under every
// contraction mode.

#ifndef CVC_ALGO_ROUNDED_H
#define CVC_ALGO_ROUNDED_H

namespace cvc {
namespace algo {

// x, rounded to a double where the caller computed it: a product passed through here is never
// fused with a later add.
inline double rounded(double x) noexcept {
#if (defined(__GNUC__) || defined(__clang__)) && defined(__aarch64__)
  __asm__("" : "+w"(x));
#elif (defined(__GNUC__) || defined(__clang__)) && defined(__x86_64__)
  __asm__("" : "+x"(x));
#endif
  return x;
}

} // namespace algo
} // namespace cvc

#endif
