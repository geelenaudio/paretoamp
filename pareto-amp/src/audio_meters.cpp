// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Geelen Audio contributors

#include "audio_meters.h"

#include <cmath>

namespace geelen {

namespace {
constexpr float kEma = 0.08f;
constexpr float kPkDecay = 0.95f;
constexpr float kDbFloor = 1e-8f;

float toDb(float lin) {
  lin = fmaxf(lin, kDbFloor);
  return 20.f * log10f(lin);
}
}  // namespace

void decayOutputMeters(OutputMeterState& meters) {
  meters.rms_ms_l *= (1.f - kEma);
  meters.rms_ms_r *= (1.f - kEma);
  meters.peak_lin_l *= kPkDecay;
  meters.peak_lin_r *= kPkDecay;
}

void updateOutputMeters(OutputMeterState& meters, const int16_t* buf, size_t num_frames) {
  if (!buf || num_frames == 0) return;
  float cPkL = 0.f, cPkR = 0.f;
  double sL = 0.0, sR = 0.0;
  for (size_t f = 0; f < num_frames; ++f) {
    const float x = (float)buf[f * 2] * (1.f / 32767.f);
    const float y = (float)buf[f * 2 + 1] * (1.f / 32767.f);
    const float ax = fabsf(x);
    const float ay = fabsf(y);
    if (ax > cPkL) cPkL = ax;
    if (ay > cPkR) cPkR = ay;
    sL += (double)x * (double)x;
    sR += (double)y * (double)y;
  }
  const float invn = 1.f / (float)num_frames;
  const float msL = (float)(sL * (double)invn);
  const float msR = (float)(sR * (double)invn);
  meters.rms_ms_l = meters.rms_ms_l * (1.f - kEma) + msL * kEma;
  meters.rms_ms_r = meters.rms_ms_r * (1.f - kEma) + msR * kEma;
  meters.peak_lin_l = fmaxf(cPkL, meters.peak_lin_l * kPkDecay);
  meters.peak_lin_r = fmaxf(cPkR, meters.peak_lin_r * kPkDecay);
}

void readOutputMeters(const OutputMeterState& meters, float& peak_l_db, float& peak_r_db,
                      float& rms_l_db, float& rms_r_db) {
  const float rl = sqrtf(fmaxf(meters.rms_ms_l, 0.f));
  const float rr = sqrtf(fmaxf(meters.rms_ms_r, 0.f));
  peak_l_db = toDb(meters.peak_lin_l);
  peak_r_db = toDb(meters.peak_lin_r);
  rms_l_db = toDb(rl);
  rms_r_db = toDb(rr);
}

}  // namespace geelen
