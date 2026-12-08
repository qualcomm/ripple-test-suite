//===----------------------------------------------------------------------===//
//
// (c) 2025-2026 Qualcomm Technologies, Inc. All rights reserved.
//
// See https://spdx.org/licenses/BSD-3-Clause-Clear.html for license
// information. SPDX-License-Identifier: BSD-3-Clause-Clear
//
//===----------------------------------------------------------------------===//

#include "ripple-test-suite/ripple-test-suite.h"
#include <inttypes.h>

/// @brief a multi-backend tests for basic ripple_thd runtime API

// Multi-runtime environment support
#define N_THD 6
#include "ripple-test-suite/ripple-thd-env.h"
#include <ripple.h>

#define CHUNK_SIZE 8
#define N 48

using namespace ripple_test_suite;
int arrA[N][N];
int arrB[N];
int arrScratch[N_THD * N];
bool A_filled = 0;

typedef struct bar2d_args {
  void *rt;
  int *A;
  int *B;
  int *scratch;
} bar2d_args_t;

void fillA() {
  for (unsigned i = 0; i < N; ++i) {
    for (unsigned j = 0; j < N; ++j) {
      arrA[i][j] = 1;
    }
  }
}

// ______________________________ 1-d reduction ________________________________
//
//

/// @brief 1-d barrier in a static 2-d thread environment
/// using a atomic-less reduction along dim 0
static void *bar1_0(void *vargs) {
  constexpr size_t nt0 = 2;
  constexpr unsigned along_t0 = 0b01;
  bar2d_args_t *args = (bar2d_args_t *)vargs;
  int(*A)[N] = (int(*)[N])args->A;
  int *B = args->B;
  int(*scratch)[nt0] = (int(*)[nt0])args->scratch;
  ripple_thd_block_t thdb = ripple_thd_set_block_shape(args->rt, /*block*/ 0, 2,
                                                       nt0, RIPPLE_THD_DYNAMIC);
  size_t t0 = ripple_thd_id(thdb, 0);

  ripple_thd_parallel(thdb, CHUNK_SIZE, RIPPLE_THD_FLAG_DFT, 1);
  for (unsigned i = 0; i < N; ++i) {
    scratch[i][t0] = 0;
    // First, do a data-parallel accumulation along j for each thread.
    ripple_thd_parallel(thdb, CHUNK_SIZE, RIPPLE_THD_FLAG_DFT, 0);
    for (unsigned j = 0; j < i; ++j) {
      scratch[i][t0] += A[i][j];
    }
    ripple_thd_barrier(thdb, along_t0); // Barrier along dimension 0
    // Now for the sequential glue code, done by threads (0, t1)
    if (ripple_thd_is_main(thdb, along_t0)) {
      B[i] = 0;
      for (unsigned j = 0; j < nt0; ++j) {
        B[i] += scratch[i][j];
      }
    }
  }
  return nullptr;
}

void prep_bar1(bar2d_args *args, void *rt) {
  if (!A_filled)
    fillA();
  A_filled = true;
  args->rt = rt;
  args->A = (int *)arrA;
  args->B = arrB;
  args->scratch = arrScratch;
}

bool verify_bar1(bar2d_args *args) {
  int *B = args->B;
  for (unsigned i = 0; i < N; ++i) {
    if (B[i] != i) {
      printf("Unexpected reduction value: B[%u] = %u, != %u\n", i, B[i], i);
      return false;
    }
  }
  return true;
}

class RippleBar10Test : public RippleThdTest<bar1_0> {
public:
  RippleBar10Test(TestFramework &F) : RippleThdTest(F) {}

  void prepare(unsigned) override {
    prep_bar1((bar2d_args *)this->_args, underlying_rt);
  }

  bool verify() const override {
    return verify_bar1((bar2d_args *)this->_args);
  }
};

DefineTest<RippleBar10Test> RippleBar10("Ripple barrier along dim 0 (2d)");

// _ _ _ _ _ _ _ _ _ _ _ _ _ _ _ _ _ _ _ _ _ _ _ _ _ _ _ _ _ _ _ _ _ _ _ _ _ _ _

/// @brief 1-d barrier in a static 2-d thread environment,
/// using a atomic-less reduction along dim 1
static void *bar1_1(void *vargs) {
  constexpr size_t nt1 = 2;
  constexpr unsigned along_t1 = 0b10;
  bar2d_args_t *args = (bar2d_args_t *)vargs;
  int(*A)[N] = (int(*)[N])args->A;
  int *B = args->B;
  int(*scratch)[nt1] = (int(*)[nt1])args->scratch;
  ripple_thd_block_t thdb = ripple_thd_set_block_shape(args->rt, /*block*/ 0, 2,
                                                       RIPPLE_THD_DYNAMIC, nt1);
  size_t t1 = ripple_thd_id(thdb, 1);

  ripple_thd_parallel(thdb, CHUNK_SIZE, RIPPLE_THD_FLAG_DFT, 0);
  for (unsigned i = 0; i < N; ++i) {
    scratch[i][t1] = 0;
    ripple_thd_parallel(thdb, CHUNK_SIZE, RIPPLE_THD_FLAG_DFT, 1);
    // First, do a data-parallel accumulation along j for each thread.
    for (unsigned j = 0; j < i; ++j) {
      scratch[i][t1] += A[i][j];
    }
    ripple_thd_barrier(thdb, along_t1); // Barrier along dimension 1
    // Now for the sequential glue code, done by threads (t0, 0)
    if (ripple_thd_is_main(thdb, along_t1)) {
      B[i] = 0;
      for (unsigned j = 0; j < nt1; ++j) {
        B[i] += scratch[i][j];
      }
    }
  }

  return nullptr;
}

class RippleBar11Test : public RippleThdTest<bar1_1> {
public:
  RippleBar11Test(TestFramework &F) : RippleThdTest(F) {}

  void prepare(unsigned) override {
    prep_bar1((bar2d_args *)this->_args, underlying_rt);
  }

  bool verify() const override {
    return verify_bar1((bar2d_args *)this->_args);
  }
};

DefineTest<RippleBar11Test>
    RippleBar11("Ripple reduction barrier along dim 1 (2d)");

// ______________________________ 2-d reduction ________________________________
//
//

#define MAX_N_THD 16

/// @brief 2-d barrier in a static 2-d thread environment,
/// using a atomic-less reduction along all dims
template <unsigned along_all> static void *bar2(void *vargs) {
  constexpr size_t nt0 = 2;
  bar2d_args_t *args = (bar2d_args_t *)vargs;
  int(*A)[N] = (int(*)[N])args->A;
  int *B = args->B;
  int *scratch = args->scratch;
  ripple_thd_block_t thdb = ripple_thd_set_block_shape(args->rt, /*block*/ 0, 2,
                                                       nt0, RIPPLE_THD_DYNAMIC);
  size_t t0 = ripple_thd_id(thdb, 0);
  size_t t1 = ripple_thd_id(thdb, 1);
  size_t nt1 = ripple_thd_get_block_size(thdb, 1);

  scratch[t0 * nt1 + t1] = 0;
  ripple_thd_parallel(thdb, CHUNK_SIZE, RIPPLE_THD_FLAG_DFT, 0);
  for (unsigned i = 0; i < N; ++i) {
    ripple_thd_parallel(thdb, CHUNK_SIZE, RIPPLE_THD_FLAG_DFT, 1);
    // First, do a data-parallel accumulation along j for each thread.
    for (unsigned j = 0; j < N; ++j) {
      scratch[t0 * nt1 + t1] += A[i][j];
    }
  }
  ripple_thd_barrier(thdb, along_all); // Barrier along dimension 1
  // Now for the sequential glue code, done by threads (i, 0)
  if (ripple_thd_is_main(thdb, along_all)) {
    B[0] = 0;
    for (unsigned i = 0; i < nt0; ++i) {
      for (unsigned j = 0; j < nt1; ++j) {
        B[0] += scratch[i * nt1 + j];
      }
    }
  }
  return nullptr;
}

template <unsigned along_all>
class RippleBar2Test : public RippleThdTest<bar2<along_all>> {
public:
  RippleBar2Test(TestFramework &F) : RippleThdTest<bar2<along_all>>(F) {}

  void prepare(unsigned) override {
    prep_bar1((bar2d_args *)this->_args, underlying_rt);
  }

  bool verify() const override {
    bar2d_args *args = ((bar2d_args *)this->_args);
    return args->B[0] == N * N;
  }
};

DefineTest<RippleBar2Test<0b11>> RippleBar2(
    "Ripple reduction barrier along all dims (2d) - exact barrier dims");
DefineTest<RippleBar2Test<(unsigned)-1>> RippleBar2_1(
    "Ripple reduction barrier along all dims (2d) - -1 as 'all barrier dims'");
