// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Geelen Audio contributors
//
// Host-testable output-meter math. AudioEngine stores the same state in
// atomics and calls these helpers so native Unity can pin peak-hold, RMS
// EMA, idle decay, and the dB floor without linking I2S / FreeRTOS / HAL.

#ifndef GEELEN_AUDIO_METERS_H
#define GEELEN_AUDIO_METERS_H

#include <cstddef>
#include <cstdint>

namespace geelen {

/** Linear peak-hold + mean-square RMS state for one stereo pair. */
struct OutputMeterState {
  float peak_lin_l = 0.f;
  float peak_lin_r = 0.f;
  float rms_ms_l = 0.f;
  float rms_ms_r = 0.f;
};

/** Idle decay: peak *= 0.95, RMS mean-square *= (1 - 0.08). */
void decayOutputMeters(OutputMeterState& meters);

/**
 * Per-chunk update from interleaved stereo int16 PCM.
 * Peak hold is max(chunk_peak, prev * 0.95). RMS is an EMA with alpha 0.08.
 * Null buffer or zero frames is a no-op.
 */
void updateOutputMeters(OutputMeterState& meters, const int16_t* buf, size_t num_frames);

/** Convert linear peak / RMS to dB. Floor is 1e-8 so silence is finite. */
void readOutputMeters(const OutputMeterState& meters, float& peak_l_db, float& peak_r_db,
                      float& rms_l_db, float& rms_r_db);

}  // namespace geelen

#endif
