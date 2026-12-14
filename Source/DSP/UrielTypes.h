//
//  UrielTypes.h
//  UrielJUCE
//
//  Minimal shim replacing the three AudioToolbox typedefs the ported Uriel
//  DSP kernel refers to, so the entire engine (UrielAUDSPKernel.hpp and the
//  headers it pulls in) compiles byte-for-byte unchanged outside an Apple
//  AUv3 host — i.e. under JUCE, for VST3 / AU / Standalone, on any platform.
//
//  These are exactly the underlying primitive types Apple's AudioToolbox
//  uses for each of these aliases, so the ported kernel's arithmetic and
//  overload resolution behave identically to the original build.
//

#pragma once

#include <cstdint>

using AUValue            = float;
using AUParameterAddress = std::uint64_t;
using AUAudioFrameCount  = std::uint32_t;
