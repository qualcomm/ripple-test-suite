//===----------------------------------------------------------------------===//
//
// (c) 2025-2026 Qualcomm Technologies, Inc. All rights reserved.
//
// See https://spdx.org/licenses/BSD-3-Clause-Clear.html for license
// information. SPDX-License-Identifier: BSD-3-Clause-Clear
//
//===----------------------------------------------------------------------===//
// QURT-specific Ripple runtime initialization
//===----------------------------------------------------------------------===//

#include "ripple/ripple_thd_qurt.h"

// This object is shared across multi-thread tests
void *underlying_rt;

// These functions plug into main.sample.cpp
extern void init_extra() {
  underlying_rt = (void *)qthd_runtime_init(N_THD);
  ripple_thd_init(RIPPLE_THD, underlying_rt, /*n_blocks*/ 1, RIPPLE_THD_DFT,
                  /*max_dims*/ 3);
}

extern void exit_extra() {
  ripple_thd_exit(underlying_rt);
  qthd_runtime_exit(underlying_rt);
}
