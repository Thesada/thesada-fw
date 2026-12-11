// thesada-fw - lora_units_policy.h
// Config MHz/kHz floats to the whole Hz RadioLib 8 takes, rounded to nearest.
// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <stdint.h>

namespace lora {

// Rounds through double: a float multiply turns 906.875 MHz into 906875008 Hz.
// in: value, unit scale. out: Hz, or 0 for NaN, <= 0 or past uint32 (RadioLib refuses 0).
inline uint32_t toHz(float value, double scale) {
  double hz = (double)value * scale + 0.5;
  if (!(hz >= 1.0) || hz >= 4294967296.0) return 0;
  return (uint32_t)hz;
}

inline uint32_t mhzToHz(float mhz) { return toHz(mhz, 1e6); }
inline uint32_t khzToHz(float khz) { return toHz(khz, 1e3); }

}  // namespace lora
