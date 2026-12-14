//
//  UrielParameterAddresses.h
//  UrielJUCE
//
//  Plain-C++ port of the original AUv3 UrielAUParameterAddresses.h. The
//  original used Apple's NS_ENUM(AUParameterAddress, ...); this is the exact
//  same enumeration with the exact same numeric addresses, expressed as an
//  ordinary unscoped C++ enum so the ported DSP kernel keeps using
//  UrielAUParameterAddress::mix (etc.) with no change to its switch bodies.
//
//  Addresses stay permanently stable once shipped — the same rule as the
//  original (a saved project references these by number). If a parameter is
//  ever removed, retire its number rather than reusing it.
//

#pragma once

#include "UrielTypes.h"

enum UrielAUParameterAddress : AUParameterAddress {
    mix          = 0, // 0...100 %.   Dry/wet blend of the EQ'd signal against the original.
    outputGainDB = 1, // -24...+24 dB. Makeup/trim gain applied after the EQ.
    clarity      = 2, // 0...100 %.   Intensity of the permanent air circuit (0 = off, 100 = full designed amount).
    drive        = 3, // 0...100 %.   Amount of the oversampled asymmetric saturation stage (0 = fully bypassed, exactly transparent).
    resonance    = 4, // 0...100 %.   Auto Resonance sensitivity/strength (0 = fully inert).
    oversampling = 5, // 0...4 indexed (Off/2x/4x/8x/16x). Oversampling depth for the Drive saturator.
    unmask       = 6, // 0...100 %.   Cross-track unmask depth: duck this track where the sidechain is present (0 = off).
    resSharpness = 7, // 0...100 %.   Auto Resonance sharpness: correction bell Q (0 = broad, 100 = surgical).
    autoGain     = 8  // 0/1.         Auto-gain: compensate the EQ's own loudness change so bypass A/B is level-matched.
};
