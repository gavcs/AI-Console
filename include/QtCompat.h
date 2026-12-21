#pragma once
// Included ahead of every source file (see CXXFLAGS in the Makefile).
//
// Qt 6.8's qyieldcpu.h calls __yield() when the compiler reports it as a
// builtin, but newer Apple clang only declares it in <arm_acle.h>, so the
// official Qt 6.8 build used for releases fails to compile without this.
#if defined(__aarch64__) || defined(__arm64__)
#  include <arm_acle.h>
#endif
