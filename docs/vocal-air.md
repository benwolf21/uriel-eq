# How much bass survives the Vocal Air low cut?

A producer wants to remove rumble below a vocal without thinning the voice. Vocal Air includes a 90 Hz low cut at 24 dB per octave. Does switching to LINEAR give the same attenuation?

**At 50 Hz, LINEAR left 2.89 dB more signal than normal mode.** Both modes agreed within 0.03 dB at 300 Hz. These measurements isolate the four static bands with Clarity and Resonance set to zero. They describe one setup at 48 kHz.

| Tone | Editor curve | Normal output | LINEAR output | LINEAR prediction |
| ---: | ---: | ---: | ---: | ---: |
| 50 Hz | −20.493 | −20.503 | −17.617 | −17.614 |
| 90 Hz | −3.155 | −3.154 | −3.602 | −3.594 |
| 300 Hz | −1.996 | −1.996 | −1.970 | −1.973 |
| 5 kHz | +1.452 | +1.452 | +1.451 | +1.452 |
| 15 kHz | +2.645 | +2.645 | +2.643 | +2.645 |

All values are gain in dB relative to each input tone. Negative values mean attenuation. The editor column uses the same response calculation as the graph.

## What to tell the producer

Loop the quietest phrase that still has rumble. Leave the low cut at 90 Hz, switch between modes and listen to the low end in the full mix. For this particular curve, normal mode cuts more at 50 Hz. Check that the voice still has enough weight before raising the cutoff. Restore Clarity and Resonance separately so you can hear what each adds.

## How the test separates the causes

1. Load Vocal Air and turn down the parallel air circuit and automatic resonance control. Leaving Clarity at its preset value changed the 15 kHz reading in normal mode from +2.645 to +5.189 dB in the initial run.
2. Feed identical synthetic signals to both channels in 256-frame blocks. The signal sums 11 sine waves from 50 Hz to 15 kHz, each with peak amplitude 0.005. Allow one second to settle.
3. Measure the left output over the following second. Project each frequency onto sine and cosine and combine their magnitudes. This captures the steady tone even when processing delays it.
4. Compare normal mode with the static curve. For LINEAR, calculate the expected contribution of neighboring frequency bins. At 48 kHz, the 2,048-point transform spaces bins 23.4375 Hz apart. A 50 Hz tone spans bins with very different gains on the steep slope. The test averages linear gains using squared Hann window magnitudes across the nearest bin and eight neighbors on each side.

**Regression rule** — Fail if any measured tone is nonfinite or differs from its mode’s prediction by more than 0.05 dB. The prediction uses the same band definitions as the editor and computes window weights separately from the processor. A pass still allows the visible difference between the static curve and LINEAR output.

## Reproduce

Follow the [macOS build setup](../.github/workflows/tests.yml), then run the [measurement](../Tools/UrielBandTests.cpp) from the repository root.

```sh
cmake --build build --target UrielBandTests
./build/UrielBandTests_artefacts/Release/UrielBandTests
```

Find the 22 lines beginning with `curve`. Each line includes the static curve, prediction, measured gain and difference from the prediction. The test uses the JUCE processor directly. It does not evaluate host compensation, subjective sound quality, phase or the accuracy of every frequency between the probes.
