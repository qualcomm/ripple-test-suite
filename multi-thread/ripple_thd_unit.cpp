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
#define N_THD 4
#include "ripple-test-suite/ripple-thd-env.h"
#include <ripple.h>

// This object is shared across multi-thread tests
qthd_runtime_t *underlying_rt;

void init_extra() {
  underlying_rt = qthd_runtime_init(N_THD);
  ripple_thd_init(RIPPLE_THD, (void *)underlying_rt, /*n_blocks*/ 1,
                  RIPPLE_THD_DFT,
                  /*max_dims*/ 3);
}

void exit_extra() {
  ripple_thd_exit(underlying_rt);
  qthd_runtime_exit(underlying_rt);
}

// ___________________________ Iteration servers testing _______________________

#ifdef __hexagon__
// This size is calibrated to feed all threads in RippleFixedDynamicTest
// on the simulator without being too big
#define N_ELS 2048
#else
#define N_ELS 1048576
#endif
#define PERFECT_CHUNK_SIZE 32
#define SMALL_CHUNK_SIZE 8
#define IMPERFECT_CHUNK_SIZE 21

namespace ripple_test_suite {

static int output[N_ELS];

static void clear_outputs() {
  for (unsigned i = 0; i < N_ELS; ++i) {
    output[i] = -1;
  }
}

static void write_my_thid(size_t i, ripple_thd_block_t thdb) {
  if (i < 0 || i >= N_ELS)
    printf("[ERROR] Out of bounds mem access: %u\n", i);
  output[i] = ripple_thd_id(thdb, 0);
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
  int step;
  unsigned chunk_size;
  bool bar1;
  bool bar2;
  void *data0;
} iter_chunk_args_t;

// ______________________ Basic multi-threading test ___________________________

static size_t atomic_res;

static void *atomic_thread(void *args) {
  void *underlying_rt = ((iter_chunk_args_t *)(args))->underlying_rt;
  ripple_thd_block_t thdb =
      ripple_thd_set_block_shape(underlying_rt, 0, 1, RIPPLE_THD_DYNAMIC);
  size_t thid = ripple_thd_id(thdb, 0);
  size_t n_thd = ripple_thd_get_block_size(thdb, 0);
  fflush(stdout);
  __atomic_fetch_add(&atomic_res, thid, __ATOMIC_SEQ_CST);
  size_t local_res = __atomic_load_n(&atomic_res, __ATOMIC_SEQ_CST);
  return nullptr;
}

class RippleAtomicTest : public RippleThdTest<atomic_thread> {

public:
  RippleAtomicTest(TestFramework &F) : RippleThdTest(F) {}

  void prepare(unsigned) override {
    ((iter_chunk_args_t *)_args)->underlying_rt = underlying_rt;
    atomic_res = 0;
    clear_outputs();
  }

  bool verify() const override {
    size_t res = atomic_res; // atomic read
    bool success = res == nthd_sum();
    if (!success)
      printf("atomic_res=%zu ", res);
    return success;
  }
};

// Explicit definition for this static field
DefineTest<RippleAtomicTest> RippleAtomicTst("RippleThdAtomic");

// ___________________________ Barrier tests ___________________________________

static size_t local_barrier_res[N_THD];

// Simple map reduce pattern, with a barrier and a critical section
static void *barrier_thread(void *vargs) {
  iter_chunk_args_t *args = (iter_chunk_args_t *)vargs;
  void *underlying_rt = args->underlying_rt;
  ripple_thd_block_t thdb =
      ripple_thd_set_block_shape(underlying_rt, 0, 1, RIPPLE_THD_DYNAMIC);
  int *barrier_res = &(args->lb);
  int *junk = &(args->ub);
  size_t thid = ripple_thd_id(thdb, 0);
  size_t n_thd = ripple_thd_get_block_size(thdb, 0);
  // parallel ("map")
  // Here we introduce a different delay to be sure that
  // all threads aren't ready simultaneously on accident.
  for (int i = 0; i < 30 * thid; ++i) {
    *junk += thid * i;
  }

  local_barrier_res[thid] = thid;

  // reduce
  ripple_thd_barrier(thdb, 1u);
  if (ripple_thd_is_main(thdb, 1u)) {
    for (unsigned i = 0; i < n_thd; ++i) {
      *barrier_res += local_barrier_res[i];
    }
  }
  // the "join" calling us creates an implicit barrier

  return nullptr;
}

class RippleBarrierTest : public RippleThdTest<barrier_thread> {

public:
  RippleBarrierTest(TestFramework &F) : RippleThdTest(F) {}

  void prepare(unsigned) override {
    iter_chunk_args_t *args = (iter_chunk_args_t *)_args;
    args->underlying_rt = underlying_rt;
    int *barrier_res = (int *)&(args->lb);
    // _args is a larger buffer. barrier_thread also accesses _args[1].
    *barrier_res = 0;
    for (unsigned i = 0; i < N_THD; ++i) {
      local_barrier_res[i] = 0;
    }
    clear_outputs();
  }

  bool verify() const override {
    iter_chunk_args_t *args = (iter_chunk_args_t *)_args;
    int barrier_res = args->lb;
    bool success = (barrier_res == nthd_sum());
    if (!success)
      printf("barrier_res=%u\n", barrier_res);
    return success;
  }
};

// Explicit definition for this static field
DefineTest<RippleBarrierTest> RippleBarrierTst("RippleThdBarrier");

// __________________ Dynamic distribution tests _______________________________
//
//

#define POISON 0xDEADBEEF
#define RIPPLE_THD_UNIT_DBG 0

static unsigned thread_ids[N_ELS];
static int in0[N_ELS];

void prepare_parallel_dyn(iter_chunk_args_t *args, void *underlying_rt,
                          int n_els, int lb, int step, unsigned chunk_size) {
  for (unsigned i = 0; i < n_els; ++i) {
    if (i >= lb && (i - lb) % step == 0)
      output[i] = n_els - i;
    else
      output[i] = POISON;
  }
  *args = {underlying_rt, lb, n_els, step, chunk_size, 0, 0, (void *)in0};
  for (unsigned i = 0; i < n_els; ++i) {
    in0[i] = i;
    thread_ids[i] = POISON;
  }
}

/// \brief Reusable verification routine for dynamic parallelism. Checks that:
// - all and only the elements that are supposed to be modified are so,
//   and modified only once.
// - if all_in is true, also checks that all the threads have done something.
bool verify_parallel_dyn(iter_chunk_args_t *args, int n_thd, bool all_in) {
  int lb = args->lb;
  int ub = args->ub;
  int step = args->step;
  unsigned chunk_size = args->chunk_size;
#if RIPPLE_THD_UNIT_DBG
  printf("Parms[verify]: lb = %u, ub = %u, chunk_size = %u, step = %u\n", lb,
         ub, chunk_size, step);
#endif

  unsigned vals_in_bits = 0;
  for (unsigned i = 0; i < lb; ++i) {
    if (thread_ids[i] != POISON || output[i] != POISON) {
      printf("Values were updated < lb (%i)!\n", i);
      return false;
    }
  }
  for (unsigned chunk = lb; chunk < ub; chunk += chunk_size * step) {
    int cur_val = output[chunk];
    int cur_thid = thread_ids[chunk];
    if (cur_thid == POISON) {
      printf("thread_ids[%u] is poison - no thread accessed it.\n", chunk);
      return false;
    }
    if (cur_thid < 0 || cur_thid >= n_thd) {
      printf("out-of-thread-bounds value found at %u: %i\n", chunk, cur_thid);
      return false;
    }
    vals_in_bits |= (int)1u << cur_thid;
    for (unsigned i = 0; (i < chunk_size * step) && (chunk + i < N_ELS); i++) {
      if (i % step == 0) { // we're on the step
        if (thread_ids[chunk + i] != cur_thid) {
          printf("thread_ids[%u] = %i, != %i\n", chunk + i,
                 thread_ids[chunk + i], cur_thid);
          return false;
        }
        if (output[chunk + i] != N_ELS) {
          printf("output[%u] = %u. It was not updated exactly once\n",
                 chunk + i, output[chunk + i]);
          return false;
        }
      } else { // we're out of the step
        if (thread_ids[chunk + i] != POISON || output[chunk + i] != POISON) {
          printf("Out-of-step update at [%i]\n", chunk + i);
          return false;
        }
      }
    }
  }
  // Check that at least two threads have run.
  // There's no fundamental guarantee that it will happen,
  // but we chose the problem and chunk sizes for which we expect it to happen
  if (all_in && (vals_in_bits != (1u << n_thd) - 1)) {
    printf("Not all thread IDs were represented! \
                vals: %i, chunk_size: %i\n",
           vals_in_bits, chunk_size);
    return false;
  }
  return true;
}

/// This test uses a naive implementation of a parallel chunked loop.
/// The goal here is to test the runtime.
__attribute__((noinline)) static void *thread_fixed_dyn(void *vargs) {
  iter_chunk_args_t *args = (iter_chunk_args_t *)vargs;
  void *underlying_rt = args->underlying_rt;
  int lb = (int)args->lb;
  int step = (int)args->step;
  unsigned chunk_size = args->chunk_size;
  int *data0 = (int *)args->data0;
  ripple_thd_block_t thdb =
      ripple_thd_set_block_shape(underlying_rt, 0, 1, RIPPLE_THD_DYNAMIC);
#if RIPPLE_THD_UNIT_DBG
  printf(
      "Parms[%u]: lb = %u, ub = %u, chunk_size = %u, step = %u, n_thd = %u\n",
      ripple_thd_id(thdb, 0), lb, N_ELS, chunk_size, step,
      ripple_thd_get_block_size(thdb, 0));
#endif
  int cs = chunk_size * step;
  ripple_it_serv_init(thdb, 0, 0, (N_ELS + cs - 1) / cs, 1);
  for (ripple_opt_it opt = ripple_it_serv_next(thdb, 0); opt.has_value;
       opt = ripple_it_serv_next(thdb, 0)) {
    for (int in = 0; in < chunk_size; ++in) {
      int i = lb + cs * opt.value + in * step;
      if (i >= N_ELS)
        break;
#if RIPPLE_THD_UNIT_DBG
      int old = output[i];
#endif
      output[i] += data0[i];
      thread_ids[i] = ripple_thd_id(thdb, 0);
#if RIPPLE_THD_UNIT_DBG
      printf("[%u] output[%u]: %u -> %u\n", ripple_thd_id(thdb, 0), i, old,
             output[i]);
#endif
    }
  }
  ripple_it_serv_exit(thdb, /*dim*/ 0, /*barrier*/ 0);
  return nullptr;
}

template <int LB, int STEP, unsigned CHUNK_SIZE, bool ALL_IN>
class RippleFixedDynamicTest : public RippleThdTest<thread_fixed_dyn> {

public:
  RippleFixedDynamicTest(TestFramework &F) : RippleThdTest(F) {}

  void prepare(unsigned) override {
    iter_chunk_args_t *args = (iter_chunk_args_t *)this->_args;
    prepare_parallel_dyn(args, underlying_rt, N_ELS, LB, STEP, CHUNK_SIZE);
  }

  // Tests the invariants that:
  // - Each data element is calculated exactly once
  // - all elements of a chunk have the same value (thread_id) v, 0 <= v < N_THD
  // - all values 0 <= v <= N_THD are represented
  bool verify() const override {
    iter_chunk_args_t *args = (iter_chunk_args_t *)this->_args;
    return verify_parallel_dyn(args, N_THD, ALL_IN);
  }
};

DefineTest<RippleFixedDynamicTest<0, 1, PERFECT_CHUNK_SIZE, true>>
    RippleFixDynTst0("fixed dyn rt- perfect chunk");
DefineTest<RippleFixedDynamicTest<0, 1, IMPERFECT_CHUNK_SIZE, true>>
    RippleFixDynTst1("fixed dyn rt- imperfect chunk");
DefineTest<RippleFixedDynamicTest<3, 1, IMPERFECT_CHUNK_SIZE, true>>
    RippleFixDynTst2("fixed dyn rt- imperfect chunk, lb=3");
DefineTest<RippleFixedDynamicTest<3, 5, 9, false>>
    RippleFixDynTst3("fixed dyn rt- chunk=9, lb=3, step=5, partial thread use");

// _ _ _ _ _ _ _ _ _ _ _ _ _ _ _ _ _ _ _ _ _ _ _ _ _ _ _ _ _ _ _ _ _ _ _
// _ _ _ _

/// \brief Test that uses the actual ripple dynamic parallelism
/// annotations, with the same expected behavior as thread_fixed_dyn
__attribute__((noinline)) static void *thread_annot_dyn(void *vargs) {
  iter_chunk_args_t *args = (iter_chunk_args_t *)vargs;
  void *underlying_rt = args->underlying_rt;
  int lb = (int)args->lb;
  int step = (int)args->step;
  unsigned chunk_size = args->chunk_size;
  int *data0 = (int *)args->data0;
  ripple_thd_block_t thdb =
      ripple_thd_set_block_shape(underlying_rt, 0, 1, RIPPLE_THD_DYNAMIC);
#if RIPPLE_THD_UNIT_DBG
  printf("Parms[%u]: lb = %u, ub = %u, chunk_size = %u, step = %u, "
         "n_thd = %u\n",
         ripple_thd_id(thdb, 0), lb, N_ELS, chunk_size, step,
         ripple_thd_get_block_size(thdb, 0));
#endif
  ripple_thd_parallel_dyn(thdb, chunk_size, /*nowait*/ 1, /*dims*/ 0);
  for (int i = lb; i < N_ELS; i += step) {
#if RIPPLE_THD_UNIT_DBG
    int old = output[i];
#endif
    output[i] += data0[i];
    thread_ids[i] = ripple_thd_id(thdb, 0);
#if RIPPLE_THD_UNIT_DBG
    printf("[%u] output[%u]: %u -> %u\n", ripple_thd_id(thdb, 0), i, old,
           output[i]);
#endif
  }
  return nullptr;
}

// Same tests, but using the ripple annotations.
template <int LB, int STEP, unsigned CHUNK_SIZE, bool ALL_IN>
class RippleAnnotDynamicTest : public RippleThdTest<thread_annot_dyn> {

public:
  RippleAnnotDynamicTest(TestFramework &F) : RippleThdTest(F) {}

  void prepare(unsigned) override {
    iter_chunk_args_t *args = (iter_chunk_args_t *)this->_args;
    prepare_parallel_dyn(args, underlying_rt, N_ELS, LB, STEP, CHUNK_SIZE);
  }

  // Tests the invariants that:
  // - Each data element is calculated exactly once
  // - all elements of a chunk have the same value (thread_id) v, 0 <= v
  // < N_THD
  // - all values 0 <= v <= N_THD are represented
  bool verify() const override {
    iter_chunk_args_t *args = (iter_chunk_args_t *)this->_args;
    return verify_parallel_dyn(args, N_THD, ALL_IN);
  }
};

DefineTest<RippleAnnotDynamicTest<0, 1, PERFECT_CHUNK_SIZE, true>>
    RippleAnnotDynTst0("annot ripple_thd_parallel_dyn - perfect chunk");
DefineTest<RippleAnnotDynamicTest<0, 1, IMPERFECT_CHUNK_SIZE, true>>
    RippleAnnotDynTst1("annot ripple_thd_parallel_dyn - imperfect chunk");
DefineTest<RippleAnnotDynamicTest<3, 1, IMPERFECT_CHUNK_SIZE, true>>
    RippleAnnotDynTst2("annot ripple_thd_parallel_dyn - imperfect chunk, lb=3");
DefineTest<RippleAnnotDynamicTest<3, 5, 9, false>>
    RippleAnnotDynTst3("annot ripple_thd_parallel_dyn - chunk=9, lb=3, step=5, "
                       "partial thread use");

// ________________________ Multi-thread + SIMD ________________________________
//
//

/// \brief Test that uses the actual ripple dynamic parallelism annotations,
/// with the same expected behavior as thread_fixed_dyn
__attribute__((noinline)) static void *thread_annot_simd(void *vargs) {
  iter_chunk_args_t *args = (iter_chunk_args_t *)vargs;
  void *underlying_rt = args->underlying_rt;
  int lb = (int)args->lb;
  int step = (int)args->step;
  unsigned chunk_size = args->chunk_size;
  int *data0 = (int *)args->data0;
  ripple_thd_block_t thdb =
      ripple_thd_set_block_shape(underlying_rt, 0, 1, RIPPLE_THD_DYNAMIC);

  ripple_block_t simdb = ripple_set_block_shape(0, PERFECT_CHUNK_SIZE);
#if RIPPLE_THD_UNIT_DBG
  printf("Parms[%u]: lb = %u, ub = %u, chunk_size = %u, step = %u, "
         "n_thd = %u\n",
         ripple_thd_id(thdb, 0), lb, N_ELS, chunk_size, step,
         ripple_thd_get_block_size(thdb, 0));
#endif
  ripple_thd_parallel(thdb, chunk_size, /*nowait*/ 1, /*dims*/ 0);
  ripple_parallel(simdb, 0);
  for (int i = lb; i < N_ELS; i += step) {
#if RIPPLE_THD_UNIT_DBG
    int old = output[i];
#endif
    output[i] += data0[i];
    thread_ids[i] = ripple_thd_id(thdb, 0);
#if RIPPLE_THD_UNIT_DBG
    printf("[%u] output[%u]: %u -> %u\n", ripple_thd_id(thdb, 0), i, old,
           output[i]);
#endif
  }
  return nullptr;
}

// Same tests, but combining ripple_thd_parallel with ripple_parallel.
template <int LB, int STEP, unsigned CHUNK_SIZE, bool ALL_IN>
class RippleAnnotPSimdTest : public RippleThdTest<thread_annot_simd> {

public:
  RippleAnnotPSimdTest(TestFramework &F) : RippleThdTest(F) {}

  void prepare(unsigned) override {
    iter_chunk_args_t *args = (iter_chunk_args_t *)this->_args;
    prepare_parallel_dyn(args, underlying_rt, N_ELS, LB, STEP, CHUNK_SIZE);
  }

  // Tests the invariants that:
  // - Each data element is calculated exactly once
  // - all elements of a chunk have the same value (thread_id) v, 0 <= v
  // < N_THD
  // - all values 0 <= v <= N_THD are represented
  bool verify() const override {
    iter_chunk_args_t *args = (iter_chunk_args_t *)this->_args;
    return verify_parallel_dyn(args, N_THD, ALL_IN);
  }
};

DefineTest<RippleAnnotPSimdTest<0, 1, PERFECT_CHUNK_SIZE, true>>
    RippleAnnotPSimdTst0(
        "annot ripple_thd_parallel+ripple_parallel - perfect chunk");
DefineTest<RippleAnnotPSimdTest<0, 1, IMPERFECT_CHUNK_SIZE, true>>
    RippleAnnotPSimdTst1(
        "annot ripple_thd_parallel+ripple_parallel - imperfect chunk");
DefineTest<RippleAnnotPSimdTest<3, 1, IMPERFECT_CHUNK_SIZE, true>>
    RippleAnnotPSimdTst2("annot ripple_thd_parallel+ripple_parallel - "
                         "imperfect chunk, lb=3");
DefineTest<RippleAnnotPSimdTest<3, 5, 9, false>> RippleAnnotPSimdTst3(
    "annot ripple_thd_parallel+ripple_parallel - chunk=9, lb=3, "
    "step=5, "
    "partial thread use");

// ______________________ Dyn multi-thread + SIMD
// ______________________________
//
//

/// \brief Test that uses the actual ripple dynamic parallelism
/// annotations, with the same expected behavior as thread_fixed_dyn
__attribute__((noinline)) static void *thread_annot_dyn_simd(void *vargs) {
  iter_chunk_args_t *args = (iter_chunk_args_t *)vargs;
  void *underlying_rt = args->underlying_rt;
  int lb = (int)args->lb;
  int step = (int)args->step;
  unsigned chunk_size = args->chunk_size;
  int *data0 = (int *)args->data0;
  ripple_thd_block_t thdb =
      ripple_thd_set_block_shape(underlying_rt, 0, 1, RIPPLE_THD_DYNAMIC);

  ripple_block_t simdb = ripple_set_block_shape(0, PERFECT_CHUNK_SIZE);
#if RIPPLE_THD_UNIT_DBG
  printf("Parms[%u]: lb = %u, ub = %u, chunk_size = %u, step = %u, "
         "n_thd = %u\n",
         ripple_thd_id(thdb, 0), lb, N_ELS, chunk_size, step,
         ripple_thd_get_block_size(thdb, 0));
#endif
  ripple_thd_parallel_dyn(thdb, chunk_size, /*nowait*/ 1, /*dims*/ 0);
  ripple_parallel(simdb, 0);
  for (int i = lb; i < N_ELS; i += step) {
#if RIPPLE_THD_UNIT_DBG
    int old = output[i];
#endif
    output[i] += data0[i];
    thread_ids[i] = ripple_thd_id(thdb, 0);
#if RIPPLE_THD_UNIT_DBG
    printf("[%u] output[%u]: %u -> %u\n", ripple_thd_id(thdb, 0), i, old,
           output[i]);
#endif
  }
  return nullptr;
}

// Same tests, but combining ripple_thd_parallel with ripple_parallel.
template <int LB, int STEP, unsigned CHUNK_SIZE, bool ALL_IN>
class RippleAnnotDSimdTest : public RippleThdTest<thread_annot_dyn_simd> {

public:
  RippleAnnotDSimdTest(TestFramework &F) : RippleThdTest(F) {}

  void prepare(unsigned) override {
    iter_chunk_args_t *args = (iter_chunk_args_t *)this->_args;
    prepare_parallel_dyn(args, underlying_rt, N_ELS, LB, STEP, CHUNK_SIZE);
  }

  // Tests the invariants that:
  // - Each data element is calculated exactly once
  // - all elements of a chunk have the same value (thread_id) v, 0 <= v
  // < N_THD
  // - all values 0 <= v <= N_THD are represented
  bool verify() const override {
    iter_chunk_args_t *args = (iter_chunk_args_t *)this->_args;
    return verify_parallel_dyn(args, N_THD, ALL_IN);
  }
};

DefineTest<RippleAnnotDSimdTest<0, 1, PERFECT_CHUNK_SIZE, true>>
    RippleAnnotDSimdTst0(
        "annot ripple_thd_parallel_dyn+ripple_parallel - perfect "
        "chunk");
DefineTest<RippleAnnotDSimdTest<0, 1, IMPERFECT_CHUNK_SIZE, true>>
    RippleAnnotDSimdTst1(
        "annot ripple_thd_parallel_dyn+ripple_parallel - imperfect "
        "chunk");
DefineTest<RippleAnnotDSimdTest<3, 1, IMPERFECT_CHUNK_SIZE, true>>
    RippleAnnotDSimdTst2("annot ripple_thd_parallel_dyn+ripple_parallel - "
                         "imperfect chunk, lb=3");
DefineTest<RippleAnnotDSimdTest<3, 5, 9, false>> RippleAnnotDSimdTst3(
    "annot ripple_thd_parallel_dyn+ripple_parallel - chunk=9, lb=3, "
    "step=5, "
    "partial thread use");

// ___________________ flat 2-dimensional static multi-thread __________________
//
//
#if 0
/// \brief Test that uses the actual ripple dynamic parallelism annotations,
/// with the same expected behavior as thread_fixed_dyn
__attribute__((noinline)) static void *thread_2dflat_static(void *vargs) {
  iter_chunk_args_t *args = (iter_chunk_args_t *)vargs;
  void *underlying_rt = args->underlying_rt;
  int lb = (int)args->lb;
  int step = (int)args->step;
  unsigned chunk_size = args->chunk_size;
  int *data0 = (int *)args->data0;
  ripple_thd_block_t thdb =
      ripple_thd_set_block_shape(underlying_rt, 0, 2, 2, RIPPLE_THD_DYNAMIC);
  unsigned nt0 = ripple_thd_get_block_size(thdb, 0);

  ripple_block_t simdb = ripple_set_block_shape(0, PERFECT_CHUNK_SIZE);
#if RIPPLE_THD_UNIT_DBG
  printf("Parms[%u][%u]: lb = %u, ub = %u, chunk_size = %u, step = %u, n_thd = "
         "%u\n",
         ripple_thd_id(thdb, 0), ripple_thd_id(thdb, 1), lb, N_ELS, chunk_size,
         step, ripple_thd_get_block_size(thdb, 0));
#endif
  ripple_thd_parallel(thdb, chunk_size, /*nowait*/ 1, /*dims*/ 0, 1);
  ripple_parallel(simdb, 0);
  for (int i = lb; i < N_ELS; i += step) {
#if RIPPLE_THD_UNIT_DBG
    int old = output[i];
#endif
    output[i] += data0[i];
    thread_ids[i] =
        nt0 * ripple_thd_id(thdb, 1) * nt0 + ripple_thd_id(thdb, 0);
#if RIPPLE_THD_UNIT_DBG
    printf("[%u] output[%u]: %u -> %u\n", ripple_thd_id(thdb, 0), i, old,
           output[i]);
#endif
  }
  return nullptr;
}

// Same tests, but combining ripple_thd_parallel with ripple_parallel.
template <int LB, int STEP, unsigned CHUNK_SIZE, bool ALL_IN>
class RippleAnnotFSSimdTest : public RippleThdTest<thread_2dflat_static> {

public:
  RippleAnnotFSSimdTest(TestFramework &F) : RippleThdTest(F) {}

  void prepare(unsigned) override {
    iter_chunk_args_t *args = (iter_chunk_args_t *)this->_args;
    prepare_parallel_dyn(args, underlying_rt, N_ELS, LB, STEP,
                         CHUNK_SIZE);
  }

  // Tests the invariants that:
  // - Each data element is calculated exactly once
  // - all elements of a chunk have the same value (thread_id) v, 0 <= v < N_THD
  // - all values 0 <= v <= N_THD are represented
  bool verify() const override {
    iter_chunk_args_t *args = (iter_chunk_args_t *)this->_args;
    return verify_parallel_dyn(args, N_THD, ALL_IN);
  }
};

DefineTest<RippleAnnotFSSimdTest<0, 1, PERFECT_CHUNK_SIZE, true>>
    RippleAnnotFSSimdTst0(
        "annot flat ripple_thd_parallel 2d + ripple_parallel - perfect chunk");
DefineTest<RippleAnnotFSSimdTest<0, 1, IMPERFECT_CHUNK_SIZE, true>>
    RippleAnnotFSSimdTst1(
        "annot flat ripple_thd_parallel 2d + ripple_parallel - imperfect chunk");
DefineTest<RippleAnnotFSSimdTest<3, 1, IMPERFECT_CHUNK_SIZE, true>>
    RippleAnnotFSSimdTst2("annot flat ripple_thd_parallel 2d + ripple_parallel - "
                         "imperfect chunk, lb=3");
DefineTest<RippleAnnotFSSimdTest<3, 5, 9, false>> RippleAnnotFSSimdTst3(
    "annot flat ripple_thd_parallel 2d + ripple_parallel - chunk=9, lb=3, step=5, "
    "partial thread use");
#endif
// ______________________________ 2-d loop annotations
// _________________________
//
//

#define N_ROWS 8
#define N_COLS (N_ELS / 8)
int output_2d[N_ROWS][N_COLS];
int in_2d[N_ROWS][N_COLS];
unsigned thread_ids_2d[N_ROWS][N_COLS];

#undef RIPPLE_THD_UNIT_DBG
#define RIPPLE_THD_UNIT_DBG 0
// @brief Arguments passed to tests and their checker
typedef struct _iter_2d_args {
  void *underlying_rt;
  int lb;
  int ub;
  int step;
  unsigned chunk_size;
  int lb1;
  int ub1;
  int step1;
  unsigned chunk_size1;
  bool bar1;
  bool bar2;
  void *data0;
} iter_2d_args_t;

void prepare_parallel_2d(iter_2d_args_t *args, void *underlying_rt, int n_cols,
                         int lb, int step, unsigned chunk_size, int lb1,
                         int step1, unsigned chunk_size1) {

#if RIPPLE_THD_UNIT_DBG
  printf("Parms[prepare]: lb = %u, ub = %u, chunk_size = %u, step = %u\n"
         "lb = %u, ub = %u, chunk_size = %u, step = %u\n",
         lb, n_cols, chunk_size, step, lb1, N_ROWS, chunk_size1, step1);
#endif
  for (unsigned r = 0; r < N_ROWS; ++r) {
    for (unsigned i = 0; i < n_cols; ++i) {
      if (i >= lb && (i - lb) % step == 0 && (r >= lb1) &&
          (r - lb1) % step1 == 0)
        output_2d[r][i] = n_cols - i;
      else
        output_2d[r][i] = POISON;
    }
  }
  *args = {underlying_rt, lb,    n_cols,      step, chunk_size, lb1,
           N_ROWS,        step1, chunk_size1, 0,    0,          (void *)in_2d};
  for (unsigned r = 0; r < N_ROWS; ++r) {
    for (unsigned i = 0; i < n_cols; ++i) {
      in_2d[r][i] = i;
      thread_ids_2d[r][i] = POISON;
    }
  }
}

/// \brief Reusable verification routine for dynamic parallelism. Checks
/// that:
// - all and only the elements that are supposed to be modified are so,
//   and modified only once.
// - if all_in is true, also checks that all the threads have done
// something.
bool verify_parallel_2d(iter_2d_args_t *args, int n_thd, bool all_in) {
  int lb = args->lb;
  int ub = args->ub;
  int step = args->step;
  unsigned chunk_size = args->chunk_size;
  int lb1 = args->lb1;
  int ub1 = args->ub1;
  int step1 = args->step1;
  unsigned chunk_size1 = args->chunk_size1;

#if RIPPLE_THD_UNIT_DBG
  printf("Parms[verify]: lb = %u, ub = %u, chunk_size = %u, step = %u\n"
         "lb1 = %u, ub1 = %u, chunk_size1 = %u, step1 = %u\n",
         lb, ub, chunk_size, step, lb1, ub1, chunk_size1, step1);
#endif

  unsigned vals_in_bits = 0;
  for (unsigned row = 0; row < lb1; ++row) {
    for (unsigned i = 0; i < N_COLS; ++i) {
      if (thread_ids_2d[row][i] != POISON || output_2d[row][i] != POISON) {
        printf("Values were updated for row < lb1 (%u, %u)!\n", row, i);
        return false;
      }
    }
  }
  for (unsigned rchunk = lb1; rchunk < ub1; rchunk += chunk_size1 * step1) {
    for (unsigned i = 0; i < lb; ++i) {
      if (thread_ids_2d[rchunk][i] != POISON ||
          output_2d[rchunk][i] != POISON) {
        printf("Values were updated < lb (%u)!\n", i);
        return false;
      }
    }
    for (unsigned chunk = lb; chunk < ub; chunk += chunk_size * step) {
      int cur_val = output_2d[rchunk][chunk];
      unsigned cur_thid = thread_ids_2d[rchunk][chunk];
      if (cur_thid == POISON) {
        printf("thread_ids_2d[%u][%u] is poison - no thread accessed "
               "it.\n",
               rchunk, chunk);
        return false;
      }
      if (cur_thid < 0 || cur_thid >= n_thd) {
        printf("out-of-thread-bounds value found at (%u, %u): %u\n", rchunk,
               chunk, cur_thid);
        return false;
      }
      vals_in_bits |= 1u << cur_thid;
      for (unsigned r = 0; (r < chunk_size1 * step1) && (rchunk + r < N_ROWS);
           r++) {
        for (unsigned i = 0; (i < chunk_size * step) && (chunk + i < N_COLS);
             i++) {
          if (i % step == 0 && r % step1 == 0) { // we're on the step
            if (thread_ids_2d[rchunk + r][chunk + i] != cur_thid) {
              printf("thread_ids_2d[%u][%u] = %i, != %i\n", rchunk + r,
                     chunk + i, thread_ids_2d[rchunk + r][chunk + i], cur_thid);
              return false;
            }
            if (output_2d[rchunk + r][chunk + i] != N_COLS) {
              printf("output_2d[%u][%u] = %u. It was not updated "
                     "exactly once\n",
                     rchunk + r, chunk + i, output_2d[rchunk + r][chunk + i]);
              return false;
            }
          } else { // we're out of the step
            if (thread_ids_2d[rchunk + r][chunk + i] != POISON ||
                output_2d[rchunk + r][chunk + i] != POISON) {
              printf("Out-of-step update at [%u][%u]\n", rchunk + r, chunk + i);
              return false;
            }
          }
        }
      }
    }
  }
  // Check that at least two threads have run.
  // There's no fundamental guarantee that it will happen,
  // but we chose the problem and chunk sizes for which we expect it to
  // happen
  if (all_in && (vals_in_bits != (1u << n_thd) - 1)) {
    printf("Not all thread IDs were represented! \
                  vals: %i, chunk_size: %i\n",
           vals_in_bits, chunk_size);
    return false;
  }
  return true;
}

// _ _ _ _ _ _ _ _ _ _ _ _ _ _ static 2-d threads + simd _ _ _ _ _ _ _ _ _ _ _ _

/// \brief 2-d hybrid dynamic-in-static + simd
__attribute__((noinline)) static void *thread_2d_static_simd(void *vargs) {
  iter_2d_args_t *args = (iter_2d_args_t *)vargs;
  void *underlying_rt = args->underlying_rt;
  int lb = (int)args->lb;
  int step = (int)args->step;
  unsigned chunk_size = args->chunk_size;
  int(*data0)[N_COLS] = (int(*)[N_COLS])args->data0;
  int lb1 = (int)args->lb1;
  int step1 = (int)args->step1;
  unsigned chunk_size1 = args->chunk_size1;

  ripple_thd_block_t thdb =
      ripple_thd_set_block_shape(underlying_rt, 0, 2, 2, RIPPLE_THD_DYNAMIC);
  unsigned nt0 = ripple_thd_get_block_size(thdb, 0);

  ripple_block_t simdb = ripple_set_block_shape(0, PERFECT_CHUNK_SIZE);
#if RIPPLE_THD_UNIT_DBG
  printf("Parms[%u][%u]: lb = %u, ub = %u, chunk_size = %u, step = %u,"
         "lb1 = %u, ub1 = %u, chunk_size1 = %u, step1 = %u,"
         " n_thd0 = %u, n_thd1 = %u\n",
         ripple_thd_id(thdb, 0), ripple_thd_id(thdb, 1), lb, N_COLS, chunk_size,
         step, lb1, N_ROWS, chunk_size1, step1,
         ripple_thd_get_block_size(thdb, 0),
         ripple_thd_get_block_size(thdb, 1));
#endif
  ripple_thd_parallel(thdb, chunk_size1, /*nowait*/ 1, /*dims*/ 1);
  for (unsigned r = lb1; r < N_ROWS; r += step1) {
    ripple_thd_parallel(thdb, chunk_size, /*nowait*/ 1, /*dims*/ 0);
    ripple_parallel(simdb, 0);
    for (int i = lb; i < N_COLS; i += step) {
#if RIPPLE_THD_UNIT_DBG
      int old = output_2d[r][i];
#endif
      output_2d[r][i] += data0[r][i];
      thread_ids_2d[r][i] =
          ripple_thd_id(thdb, 1) * nt0 + ripple_thd_id(thdb, 0);
#if RIPPLE_THD_UNIT_DBG
      printf("[%u][%u] output_2d[%u][%u]: %u -> %u, %u\n",
             ripple_thd_id(thdb, 0), ripple_thd_id(thdb, 1), r, i, old,
             output_2d[r][i], thread_ids_2d[r][i]);
#endif
    }
  }
  return nullptr;
}

// Same tests, but combining ripple_thd_parallel with ripple_parallel.
template <int LB, int STEP, unsigned CHUNK_SIZE, int LB1, int STEP1,
          unsigned CHUNK_SIZE1, bool ALL_IN>
class RippleAnnot2DSSimdTest : public RippleThdTest<thread_2d_static_simd> {

public:
  RippleAnnot2DSSimdTest(TestFramework &F) : RippleThdTest(F) {}

  void prepare(unsigned) override {
    assert(underlying_rt != null);
    iter_2d_args_t *args = (iter_2d_args_t *)this->_args;
    prepare_parallel_2d(args, underlying_rt, N_COLS, LB, STEP, CHUNK_SIZE, LB1,
                        STEP1, CHUNK_SIZE1);
  }

  // Tests the invariants that:
  // - Each data element is calculated exactly once
  // - all elements of a chunk have the same value (thread_id) v, 0 <= v
  // < N_THD
  // - all values 0 <= v <= N_THD are represented
  bool verify() const override {
    iter_2d_args_t *args = (iter_2d_args_t *)this->_args;
    return verify_parallel_2d(args, N_THD, ALL_IN);
  }
};

DefineTest<RippleAnnot2DSSimdTest<0, 1, PERFECT_CHUNK_SIZE, 0, 1, 2, true>>
    RippleAnnot2DSSimdTst0("annot static 2d thread + simd - perfect chunk");
DefineTest<RippleAnnot2DSSimdTest<0, 1, IMPERFECT_CHUNK_SIZE, 0, 1, 3, true>>
    RippleAnnot2DSSimdTst1("annot static 2d thread + simd - imperfect chunk");
DefineTest<RippleAnnot2DSSimdTest<3, 1, IMPERFECT_CHUNK_SIZE, 3, 1, 2, true>>
    RippleAnnot2DSSimdTst2("annot static 2d thread + simd - "
                           "imperfect chunk, lb=3");
DefineTest<RippleAnnot2DSSimdTest<3, 5, 9, 0, 1, 2, false>>
    RippleAnnot2DSSimdTst3("annot static 2d thread + simd - "
                           "chunk=9, lb=3, step=5, "
                           "partial thread use");

// _ _ _ _ _ _ _ _ _ _ _ _ _ _ 2-d static-dynamic + simd _ _ _ _ _ _ _ _
// _ _ _ _

#undef RIPPLE_THD_UNIT_DBG
#define RIPPLE_THD_UNIT_DBG 0
int thread_id0[N_ROWS][N_COLS];
int thread_id1[N_ROWS][N_COLS];
#define NT0 2

void prepare_static_dyn_2d(iter_2d_args_t *args, void *underlying_rt,
                           int n_cols, int lb, int step, unsigned chunk_size,
                           int lb1, int step1, unsigned chunk_size1) {

#if RIPPLE_THD_UNIT_DBG
  printf("Parms[prepare]: lb = %u, ub = %u, chunk_size = %u, step = %u\n"
         "lb = %u, ub = %u, chunk_size = %u, step = %u\n",
         lb, n_cols, chunk_size, step, lb1, N_ROWS, chunk_size1, step1);
#endif
  for (unsigned r = 0; r < N_ROWS; ++r) {
    for (unsigned i = 0; i < n_cols; ++i) {
      if (i >= lb && (i - lb) % step == 0 && (r >= lb1) &&
          (r - lb1) % step1 == 0)
        output_2d[r][i] = n_cols - i;
      else
        output_2d[r][i] = POISON;
    }
  }
  *args = {underlying_rt, lb,    n_cols,      step, chunk_size, lb1,
           N_ROWS,        step1, chunk_size1, 0,    0,          (void *)in_2d};
  for (unsigned r = 0; r < N_ROWS; ++r) {
    for (unsigned i = 0; i < n_cols; ++i) {
      in_2d[r][i] = i;
      thread_id0[r][i] = POISON;
      thread_id1[r][i] = POISON;
    }
  }
}

/// \brief Reusable verification routine for dynamic parallelism. Checks
/// that:
// - all and only the elements that are supposed to be modified are so,
//   and modified only once.
// - if all_in is true, also checks that all the threads have done
// something.
bool verify_static_dyn_2d(iter_2d_args_t *args, int n_thd, bool all_in) {
  int lb = args->lb;
  int ub = args->ub;
  int step = args->step;
  unsigned chunk_size = args->chunk_size;
  int lb1 = args->lb1;
  int ub1 = args->ub1;
  int step1 = args->step1;
  unsigned chunk_size1 = args->chunk_size1;

  constexpr size_t nt0 = NT0;
  size_t nt1 = n_thd / NT0;

#if RIPPLE_THD_UNIT_DBG
  printf("Parms[verify]: lb = %u, ub = %u, chunk_size = %u, step = %u\n"
         "lb1 = %u, ub1 = %u, chunk_size1 = %u, step1 = %u\n",
         lb, ub, chunk_size, step, lb1, ub1, chunk_size1, step1);
#endif

  unsigned vals_in_bits = 0;
  for (unsigned row = 0; row < lb1; ++row) {
    for (unsigned i = 0; i < N_COLS; ++i) {
      if (thread_id0[row][i] != POISON || thread_id1[row][i] != POISON ||
          output_2d[row][i] != POISON) {
        printf("Values were updated for row < lb1 (%u, %u)!\n", row, i);
        return false;
      }
    }
  }
  for (unsigned rchunk = lb1; rchunk < ub1; rchunk += chunk_size1 * step1) {
    for (unsigned i = 0; i < lb; ++i) {
      if (thread_id0[rchunk][i] != POISON || thread_id1[rchunk][i] != POISON ||
          output_2d[rchunk][i] != POISON) {
        printf("Values were updated < lb (%u)!\n", i);
        return false;
      }
    }
    for (unsigned chunk = lb; chunk < ub; chunk += chunk_size * step) {
      int cur_val = output_2d[rchunk][chunk];
      // dim1 | external loop | static
      // dim0 | inner loop    | dynamic
      // --> dim1 will remain the same within a chunk
      // --> but dim0 will only remain the same within a dim-0 chunk
      //     for a fixed value of dim1.
      unsigned cur_thid1 = thread_id1[rchunk][chunk];
      if (cur_thid1 == POISON) {
        printf("thread_ids[%u][%u] is poison - no thread accessed it.\n",
               rchunk, chunk);
        return false;
      }
      if (cur_thid1 < 0 || cur_thid1 >= nt1) {
        printf("Dim 1 out-of-thread-bounds value found at (%u, %u): %u\n",
               rchunk, chunk, cur_thid1);
        return false;
      }
      for (unsigned r = 0; (r < chunk_size1 * step1) && (rchunk + r < N_ROWS);
           r++) {
        unsigned cur_thid0 = thread_id0[rchunk + r][chunk];
        if (cur_thid0 == POISON) {
          printf("thread_ids[%u][%u] is poison - no thread accessed it.\n",
                 rchunk + r, chunk);
          return false;
        }
        if (cur_thid0 < 0 || cur_thid0 >= nt0) {
          printf("Dim 0 out-of-thread-bounds value found at (%u, %u): "
                 "%u\n",
                 rchunk + r, chunk, cur_thid0);
          return false;
        }
        unsigned cur_thid = cur_thid0 + nt0 * cur_thid1;
        vals_in_bits |= 1u << cur_thid;

        for (unsigned i = 0; (i < chunk_size * step) && (chunk + i < N_COLS);
             i++) {
          if (i % step == 0 && r % step1 == 0) { // we're on the step
            if (thread_id0[rchunk + r][chunk + i] != cur_thid0) {
              printf("thread_id0[%u][%u] = %i, != %i\n", rchunk + r, chunk + i,
                     thread_id0[rchunk + r][chunk + i], cur_thid);
              return false;
            }
            if (thread_id1[rchunk + r][chunk + i] != cur_thid1) {
              printf("thread_id1[%u][%u] = %i, != %i\n", rchunk + r, chunk + i,
                     thread_id0[rchunk + r][chunk + i], cur_thid);
              return false;
            }
            if (output_2d[rchunk + r][chunk + i] != N_COLS) {
              printf("output_2d[%u][%u] = %u. It was not updated "
                     "exactly once\n",
                     rchunk + r, chunk + i, output_2d[rchunk + r][chunk + i]);
              return false;
            }
          } else { // we're out of the step
            if (thread_id0[rchunk + r][chunk + i] != POISON ||
                thread_id1[rchunk + r][chunk + i] != POISON ||
                output_2d[rchunk + r][chunk + i] != POISON) {
              printf("Out-of-step update at [%u][%u]\n", rchunk + r, chunk + i);
              return false;
            }
          }
        }
      }
    }
  }
  // Check that at least two threads have run.
  // There's no fundamental guarantee that it will happen,
  // but we chose the problem and chunk sizes for which we expect it to
  // happen
  if (all_in && (vals_in_bits != (1u << n_thd) - 1)) {
    printf("Not all thread IDs were represented! \
                  vals: %i, chunk_size: %i\n",
           vals_in_bits, chunk_size);
    return false;
  }
  return true;
}

/// \brief 2-dimensional hybrid static-in-dynamic + simd test.
__attribute__((noinline)) static void *thread_static_dyn_2d_simd(void *vargs) {
  iter_2d_args_t *args = (iter_2d_args_t *)vargs;
  void *underlying_rt = args->underlying_rt;
  int lb = (int)args->lb;
  int step = (int)args->step;
  unsigned chunk_size = args->chunk_size;
  int(*data0)[N_COLS] = (int(*)[N_COLS])args->data0;
  int lb1 = (int)args->lb1;
  int step1 = (int)args->step1;
  unsigned chunk_size1 = args->chunk_size1;

  ripple_thd_block_t thdb =
      ripple_thd_set_block_shape(underlying_rt, 0, 2, NT0, RIPPLE_THD_DYNAMIC);
  unsigned nt0 = ripple_thd_get_block_size(thdb, 0);

  ripple_block_t simdb = ripple_set_block_shape(0, PERFECT_CHUNK_SIZE);
#if RIPPLE_THD_UNIT_DBG
  printf("Parms[%u][%u]: lb = %u, ub = %u, chunk_size = %u, step = %u,"
         "lb1 = %u, ub1 = %u, chunk_size1 = %u, step1 = %u,"
         " n_thd0 = %u, n_thd1 = %u\n",
         ripple_thd_id(thdb, 0), ripple_thd_id(thdb, 1), lb, N_COLS, chunk_size,
         step, lb1, N_ROWS, chunk_size1, step1,
         ripple_thd_get_block_size(thdb, 0),
         ripple_thd_get_block_size(thdb, 1));
#endif
  ripple_thd_parallel(thdb, chunk_size1, /*nowait*/ 1, /*dims*/ 1);
  for (unsigned r = lb1; r < N_ROWS; r += step1) {
    ripple_thd_parallel_dyn(thdb, chunk_size, /*nowait*/ 1, /*dims*/ 0);
    ripple_parallel(simdb, 0);
    for (int i = lb; i < N_COLS; i += step) {
#if RIPPLE_THD_UNIT_DBG
      int old = output_2d[r][i];
#endif
      output_2d[r][i] += data0[r][i];
      thread_id0[r][i] = ripple_thd_id(thdb, 0);
      thread_id1[r][i] = ripple_thd_id(thdb, 1);
#if RIPPLE_THD_UNIT_DBG
      printf("[%u][%u] output_2d[%u][%u]: %u -> %u, %u\n",
             ripple_thd_id(thdb, 0), ripple_thd_id(thdb, 1), r, i, old,
             output_2d[r][i], thread_id0[r][i] + nt0 * thread_id1[r][i]);
#endif
    }
  }
  return nullptr;
}

// Same tests, but combining ripple_thd_parallel with ripple_parallel.
template <int LB, int STEP, unsigned CHUNK_SIZE, int LB1, int STEP1,
          unsigned CHUNK_SIZE1, bool ALL_IN>
class RippleAnnot2DMSimdTest : public RippleThdTest<thread_static_dyn_2d_simd> {

public:
  RippleAnnot2DMSimdTest(TestFramework &F) : RippleThdTest(F) {}

  void prepare(unsigned) override {
    assert(underlying_rt != null);
    iter_2d_args_t *args = (iter_2d_args_t *)this->_args;
    prepare_static_dyn_2d(args, underlying_rt, N_COLS, LB, STEP, CHUNK_SIZE,
                          LB1, STEP1, CHUNK_SIZE1);
  }

  // Tests the invariants that:
  // - Each data element is calculated exactly once
  // - all elements of a chunk have the same value (thread_id) v, 0 <= v
  // < N_THD
  // - all values 0 <= v <= N_THD are represented
  bool verify() const override {
    iter_2d_args_t *args = (iter_2d_args_t *)this->_args;
    return verify_static_dyn_2d(args, N_THD, ALL_IN);
  }
};

DefineTest<RippleAnnot2DMSimdTest<0, 1, PERFECT_CHUNK_SIZE, 0, 1, 2, true>>
    RippleAnnot2DMSimdTst0(
        "annot static-dynamic 2d thread + simd - perfect chunk");
DefineTest<RippleAnnot2DMSimdTest<0, 1, IMPERFECT_CHUNK_SIZE, 0, 1, 3, true>>
    RippleAnnot2DMSimdTst1(
        "annot static-dynamic 2d thread + simd - imperfect chunk");
DefineTest<RippleAnnot2DMSimdTest<3, 1, IMPERFECT_CHUNK_SIZE, 3, 1, 2, true>>
    RippleAnnot2DMSimdTst2("annot static-dynamic 2d thread + simd - "
                           "imperfect chunk, lb=3");
DefineTest<RippleAnnot2DMSimdTest<3, 5, 9, 0, 1, 2, false>>
    RippleAnnot2DMSimdTst3("annot static-dynamic 2d thread + simd - "
                           "chunk=9, lb=3, step=5, "
                           "partial thread use");

// _ _ _ _ _ _ _ _ _ _ _ _ _ _ 2-d static-dynamic + simd _ _ _ _ _ _ _ _
// _ _ _ _

#undef RIPPLE_THD_UNIT_DBG
#define RIPPLE_THD_UNIT_DBG 0

/// \brief 2-dimensional hybrid static-in-dynamic + simd test.
__attribute__((noinline)) static void *thread_dyn_static_2d_simd(void *vargs) {
  iter_2d_args_t *args = (iter_2d_args_t *)vargs;
  void *underlying_rt = args->underlying_rt;
  int lb = (int)args->lb;
  int step = (int)args->step;
  unsigned chunk_size = args->chunk_size;
  int(*data0)[N_COLS] = (int(*)[N_COLS])args->data0;
  int lb1 = (int)args->lb1;
  int step1 = (int)args->step1;
  unsigned chunk_size1 = args->chunk_size1;

  ripple_thd_block_t thdb =
      ripple_thd_set_block_shape(underlying_rt, 0, 2, NT0, RIPPLE_THD_DYNAMIC);
  unsigned nt0 = ripple_thd_get_block_size(thdb, 0);

  ripple_block_t simdb = ripple_set_block_shape(0, PERFECT_CHUNK_SIZE);
#if RIPPLE_THD_UNIT_DBG
  printf("Parms[%u][%u]: lb = %u, ub = %u, chunk_size = %u, step = %u,"
         "lb1 = %u, ub1 = %u, chunk_size1 = %u, step1 = %u,"
         " n_thd0 = %u, n_thd1 = %u\n",
         ripple_thd_id(thdb, 0), ripple_thd_id(thdb, 1), lb, N_COLS, chunk_size,
         step, lb1, N_ROWS, chunk_size1, step1,
         ripple_thd_get_block_size(thdb, 0),
         ripple_thd_get_block_size(thdb, 1));
#endif
  ripple_thd_parallel_dyn(thdb, chunk_size1, /*nowait*/ 1, /*dims*/ 0);
  for (unsigned r = lb1; r < N_ROWS; r += step1) {
    ripple_thd_parallel(thdb, chunk_size, /*nowait*/ 1, /*dims*/ 1);
    ripple_parallel(simdb, 0);
    for (int i = lb; i < N_COLS; i += step) {
#if RIPPLE_THD_UNIT_DBG
      int old = output_2d[r][i];
#endif
      output_2d[r][i] += data0[r][i];
      thread_id0[r][i] = ripple_thd_id(thdb, 0);
      thread_id1[r][i] = ripple_thd_id(thdb, 1);
#if RIPPLE_THD_UNIT_DBG
      printf("[%u][%u] output_2d[%u][%u]: %u -> %u, %u\n",
             ripple_thd_id(thdb, 0), ripple_thd_id(thdb, 1), r, i, old,
             output_2d[r][i], thread_id0[r][i] + nt0 * thread_id1[r][i]);
#endif
    }
  }
  return nullptr;
}

// Same tests, but combining ripple_thd_parallel with ripple_parallel.
template <int LB, int STEP, unsigned CHUNK_SIZE, int LB1, int STEP1,
          unsigned CHUNK_SIZE1, bool ALL_IN>
class RippleAnnot2DDSSimdTest
    : public RippleThdTest<thread_dyn_static_2d_simd> {

public:
  RippleAnnot2DDSSimdTest(TestFramework &F) : RippleThdTest(F) {}

  void prepare(unsigned) override {
    assert(underlying_rt != null);
    iter_2d_args_t *args = (iter_2d_args_t *)this->_args;
    prepare_static_dyn_2d(args, underlying_rt, N_COLS, LB, STEP, CHUNK_SIZE,
                          LB1, STEP1, CHUNK_SIZE1);
  }

  // Tests the invariants that:
  // - Each data element is calculated exactly once
  // - all elements of a chunk have the same value (thread_id) v, 0 <= v
  // < N_THD
  // - all values 0 <= v <= N_THD are represented
  bool verify() const override {
    iter_2d_args_t *args = (iter_2d_args_t *)this->_args;
    // outer dynamic and inner static has the same invariants as fully
    // static as far as the chunks are concerned.
    return verify_static_dyn_2d(args, N_THD, ALL_IN);
  }
};

DefineTest<RippleAnnot2DDSSimdTest<0, 1, PERFECT_CHUNK_SIZE, 0, 1, 2, true>>
    RippleAnnot2DDSSimdTst0(
        "annot dynamic-static 2d thread + simd - perfect chunk");
DefineTest<RippleAnnot2DDSSimdTest<0, 1, IMPERFECT_CHUNK_SIZE, 0, 1, 3, true>>
    RippleAnnot2DDSSimdTst1(
        "annot dynamic-static 2d thread + simd - imperfect chunk");
DefineTest<RippleAnnot2DDSSimdTest<3, 1, IMPERFECT_CHUNK_SIZE, 3, 1, 2, true>>
    RippleAnnot2DDSSimdTst2("annot dynamic-static 2d thread + simd - "
                            "imperfect chunk, lb=3");
DefineTest<RippleAnnot2DDSSimdTest<3, 5, 9, 0, 1, 2, false>>
    RippleAnnot2DDSSimdTst3("annot dynamic-static 2d thread + simd - "
                            "chunk=9, lb=3, step=5, "
                            "partial thread use");

} // namespace ripple_test_suite
