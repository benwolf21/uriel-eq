//
//  UrielKernel.h
//  UrielJUCE
//
//  Thin include wrapper around the ported DSP kernel. The kernel headers are
//  kept byte-for-byte identical to the original AUv3 project (same audited
//  filter math, same numeric-tested behaviour), which means they index
//  std::array with plain int loop counters and mix int/double freely — clean
//  under Xcode's defaults, but noisy under JUCE's -Wsign-conversion /
//  -Wimplicit-int-float-conversion recommended flags. Rather than edit the
//  audited engine (and risk drift), silence just those diagnostics for the
//  engine translation unit here, while our own code (processor + editor) keeps
//  the strict flags on to catch real bugs.
//

#pragma once

#if defined(__clang__)
 #pragma clang diagnostic push
 #pragma clang diagnostic ignored "-Wsign-conversion"
 #pragma clang diagnostic ignored "-Wimplicit-int-float-conversion"
 #pragma clang diagnostic ignored "-Wshadow"
 #pragma clang diagnostic ignored "-Wshadow-field"
 #pragma clang diagnostic ignored "-Wconversion"
 #pragma clang diagnostic ignored "-Wfloat-conversion"
#elif defined(__GNUC__)
 #pragma GCC diagnostic push
 #pragma GCC diagnostic ignored "-Wsign-conversion"
 #pragma GCC diagnostic ignored "-Wconversion"
 #pragma GCC diagnostic ignored "-Wshadow"
#endif

#include "UrielAUDSPKernel.hpp"

#if defined(__clang__)
 #pragma clang diagnostic pop
#elif defined(__GNUC__)
 #pragma GCC diagnostic pop
#endif
