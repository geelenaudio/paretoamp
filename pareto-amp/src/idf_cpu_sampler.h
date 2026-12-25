// Lightweight per-core CPU load sampler.
//
// Preferred path (this firmware's sdkconfig): FreeRTOS runtime stats
// (`CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS`) plus
// `ulTaskGetIdleRunTimeCounterForCore()`. Once a second the sampler reads
// the idle-task runtime delta against the total runtime counter and reports
// `100 - idle%`. That path is O(1) per core and does not walk every TCB
// (unlike `uxTaskGetSystemState()`, which suspends scheduling for milliseconds
// and drops USB ISO frames on S3).
//
// Fallback when runtime stats or idle-task handles are unavailable: register
// a FreeRTOS idle hook on each core, count idle callbacks, and compare the
// per-second rate against the highest idle rate seen so far (0%-load
// calibration). Accuracy is ±a few percent, which is enough for a dashboard.
#pragma once

#include <cstdint>

namespace geelen_idf {

// Starts the 1 Hz sampler task. On the runtime-stats path this only creates
// the task. On the idle-hook fallback it also registers per-core idle hooks
// and returns false if any hook or the task cannot be started. Safe to call
// exactly once during boot.
bool cpuSamplerStart();

// Reads the latest per-core load in percent (0..100). Core 1 returns 0 on
// single-core targets. Non-blocking; cheap enough to call from HTTP handlers.
void cpuSamplerRead(uint8_t& core0_pct, uint8_t& core1_pct);

}  // namespace geelen_idf
