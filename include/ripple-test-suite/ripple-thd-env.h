//===----------------------------------------------------------------------===//
//
// (c) 2025-2026 Qualcomm Technologies, Inc. All rights reserved.
//
// See https://spdx.org/licenses/BSD-3-Clause-Clear.html for license
// information. SPDX-License-Identifier: BSD-3-Clause-Clear
//
//===----------------------------------------------------------------------===//

#pragma once

/// @brief this header can be used to create an underlying runtime environment
/// for Ripple.
/// This is meant for standalone programs (like tests), not libraries.
/// Use -D to toggle among them when compiling your test
/// e.g. clang++ -DRIPPLE_USE_FAKE_QHPI ...

// ________________________ Multi-runtime support ______________________________

#include <ripple/thread.h>

#ifndef N_THD
#define N_THD 8
#endif

extern void *underlying_rt;

// _____________________________________________________________________________

#define RIPPLE_THD_TESTS_MAX_ARGS_SIZE 4096

namespace ripple_test_suite {

template <void *(*per_thread)(void *)>
class RippleThdTest : public ripple_test_suite::Test {
protected:
  char _args[RIPPLE_THD_TESTS_MAX_ARGS_SIZE];

public:
  RippleThdTest(TestFramework &F) : ripple_test_suite::Test(F) {}

  void run(unsigned) override {
    ripple_thd_call(underlying_rt, per_thread, &_args);
  }
};

}; // namespace ripple_test_suite

#undef RIPPLE_THD_TESTS_MAX_ARGS_SIZE
