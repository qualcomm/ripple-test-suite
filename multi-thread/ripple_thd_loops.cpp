//===----------------------------------------------------------------------===//
//
// (c) 2025-2026 Qualcomm Technologies, Inc. All rights reserved.
//
// See https://spdx.org/licenses/BSD-3-Clause-Clear.html for license
// information. SPDX-License-Identifier: BSD-3-Clause-Clear
//
//===----------------------------------------------------------------------===//

#include "ripple-test-suite/ripple-test-suite.h"

/// @brief Tests for ripple thread loop annotations

// Multi-runtime environment support
#define N_THD 4
#include "ripple-test-suite/ripple-thd-env.h"

#include <ripple.h>
#include <ripple/thread.h>

#define N_ELS 1024
// 1048576
#define PERFECT_CHUNK_SIZE (VEC_WIDTH / 4)
#define SMALL_CHUNK_SIZE 8
#define IMPERFECT_CHUNK_SIZE 21

#define POISON 0xDEADBEEF

namespace ripple_test_suite {

static int outputs[N_ELS];

static void clear_outputs() {
  for (unsigned i = 0; i < N_ELS; ++i) {
    outputs[i] = -1;
  }
}

static void write_my_thid(size_t i, ripple_thd_block_t thdb) {
  if (i >= N_ELS)
    qurt_printf("[ERROR] Out of bounds mem access: %u\n", i);
  qurt_printf("outputs[%u] = %u\n", i, ripple_thd_id(thdb, 0));
  outputs[i] = ripple_thd_id(thdb, 0);
}

inline size_t nthd_sum() {
  size_t nthd_sum = 0;
  for (unsigned i = 0; i < N_THD; ++i) {
    nthd_sum += i;
  }
  return nthd_sum;
}

/// @brief Arguments passed to tests and their checker
typedef struct _iter_chunk_args {
  void *underlying_rt;
  int lb;
  int ub;
  int stride;
  unsigned chunk_size;
  bool bar1;
  bool bar2;
  void *data0;
  void *data1;
} iter_chunk_args_t;

// __________________________ Testing distribution + barrier ___________________
//
//

// Triangular (imbalanced) loop, barrier, followed by a balanced loop that
// If the barrier fails, writes from the first loop will still be going
// after writes (by other threads to the same chunk) from the second loop.
// If the barrier works or out of chance, the last write for each chunk will be
// done by the thread associated with it in the second loop.
__attribute__((noinline)) static void *thread_1d_static(void *vargs) {
  iter_chunk_args_t *args = (iter_chunk_args_t *)vargs;
  void *underlying_rt = args->underlying_rt;
  ripple_thd_block_t thdb =
      ripple_thd_set_block_shape(underlying_rt, 0, 1, RIPPLE_THD_DYNAMIC);
  int lb = args->lb;
  int ub = args->ub;
  int stride = args->stride;
  unsigned chunk_size = args->chunk_size;
  bool bar1 = args->bar1;
  bool bar2 = args->bar2;
#ifdef DEBUG
  printf(
      "Parms[%u]: lb = %u, ub = %u, chunk_size = %u, stride = %u, n_thd = %u\n",
      ripple_thd_id(thdb, 0), lb, ub, chunk_size, stride,
      ripple_thd_get_block_size(thdb, 0));
#endif
  // Imbalanced initialization loop
  ripple_thd_parallel(thdb, chunk_size, /*nowait=*/1, /*dims=*/0);
  for (unsigned i = lb; i < ub; i += stride) {
    for (unsigned j = 0; j < i; ++j)
      outputs[ub - i - 1] = POISON;
  }
  ripple_thd_barrier(thdb, 0b1);
  ripple_thd_parallel(thdb, chunk_size, /*nowait=*/1, /*dims=*/0);
  for (int i = lb; i < ub; i += stride) {
#ifdef DEBUG
    int old = outputs[i];
#endif
    outputs[i] = ripple_thd_id(thdb, 0);
#ifdef DEBUG
    printf("[%u] outputs[%u]: %u -> %u\n", ripple_thd_id(thdb, 0), i, old,
           outputs[i]);
#endif
  }

  return nullptr;
}

template <int32_t LB, int32_t UB, unsigned CHUNK_SIZE>
class Ripple1DStaticBarrierTest : public RippleThdTest<thread_1d_static> {
public:
  Ripple1DStaticBarrierTest(TestFramework &F) : RippleThdTest(F) {}

  void prepare(unsigned) override {
    clear_outputs();
    *((iter_chunk_args_t *)this->_args) = {
        underlying_rt, LB, UB, 1, CHUNK_SIZE, 1, 1, nullptr, nullptr};
  }

  // Tests the invariants that:
  // - all elements of a chunk have the same value (thread_id) v, 0 <= v < N_THD
  // - all values 0 <= v <= N_THD are represented
  bool verify() const override {
    iter_chunk_args_t *args = (iter_chunk_args_t *)this->_args;
    int lb = args->lb;
    int ub = args->ub;
    int stride = args->stride;
    unsigned chunk_size = args->chunk_size;
#if RIPPLE_THD_LOOPS_DBG
    printf("Parms[verify]: lb = %u, ub = %u, chunk_size = %u, stride = %u\n",
           lb, ub, chunk_size, stride);
#endif

    unsigned vals_in_bits = 0;
    unsigned expected_thd_id = 0;
    for (unsigned chunk = lb; chunk < ub; chunk += chunk_size) {
      int cur_val = outputs[chunk];
      if (cur_val == POISON) {
        printf("Barrier failed. output[%u] is poison\n", chunk);
        return false;
      } else if (cur_val < 0 || cur_val >= N_THD) {
        printf("out-of-thread-bounds value found at %u: %i\n", chunk, cur_val);
        return false;
      } else if (cur_val != expected_thd_id) {
        printf("Loop did not respect cyclic-block distribution.\n");
        printf(" --> Found output[%u] = %i, expected %i\n", chunk, cur_val,
               expected_thd_id);
        return false;
      }
      vals_in_bits |= (int)1u << cur_val;
      for (unsigned i = 0; (i < chunk_size) && (chunk + i < ub); ++i) {
        if (outputs[chunk + i] != cur_val) {
          printf("output[%u] = %i, != %i\n", chunk + i, outputs[chunk + i],
                 cur_val);
          return false;
        }
      }
      // Testing cyclic block distribution
      expected_thd_id = (expected_thd_id + 1) % N_THD;
    }
    // Check that at least two threads have run.
    // There's no fundamental guarantee that it will happen,
    // but we chose the problem and chunk sizes for which we expect it to happen
    if (vals_in_bits != (1u << N_THD) - 1) {
      printf("Not all thread IDs were represented! \
                vals: %i, chunk_size: %i\n",
             vals_in_bits, chunk_size);
      return false;
    }
    return true;
  }
};

DefineTest<Ripple1DStaticBarrierTest<0, N_ELS, PERFECT_CHUNK_SIZE>>
    RippleLoopChunkTst0("ripple_thd_parallel + barrier - perfect chunk");
DefineTest<Ripple1DStaticBarrierTest<0, N_ELS, IMPERFECT_CHUNK_SIZE>>
    RippleLoopChunkTst1("ripple_thd_parallel + barrier - imperfect chunk");

// ______________________ Testing SIMD + multi-threading _______________________

// #define __decl_thd_simd(thd_sfx, simd_sfx)
template <unsigned V_WIDTH> static void *thread_1d_w_simd(void *vargs) {
  iter_chunk_args_t *args = (iter_chunk_args_t *)vargs;
  void *underlying_rt = args->underlying_rt;
  ripple_thd_block_t thdb =
      ripple_thd_set_block_shape(underlying_rt, 0, 1, RIPPLE_THD_DYNAMIC);
  ripple_block_t simdb = ripple_set_block_shape(0, V_WIDTH);
  int lb = args->lb;
  int ub = args->ub;
  unsigned chunk_size = args->chunk_size;
  bool bar1 = args->bar1;
  bool bar2 = args->bar2;
  int *in0 = (int *)args->data0;
  int *in1 = (int *)args->data1;
  unsigned thid = ripple_thd_id(thdb, 0);
  if (thid == 0) {

    printf("Parms[%u]: lb = %u, ub = %u, chunk_size = %u, stride = %u\n", thid,
           lb, ub, chunk_size, 1);
    ripple_thd_parallel(thdb, chunk_size, /*nowait=*/1, /*dims=*/0);
    ripple_parallel(simdb, 0);
    for (unsigned i = lb; i < ub; i++) {
      outputs[i] = in0[i] + in1[i];
    }
  }
  return nullptr;
}

} // namespace ripple_test_suite