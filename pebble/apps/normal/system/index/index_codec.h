/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

//! The waveform's level for a frame's RMS (0..32767), 0..255. `peak_db10` follows the loudest
//! recent sound up at once and eases back down; start it at INDEX_LEVEL_PEAK_START.
uint8_t index_level_update(int32_t *peak_db10, uint32_t rms);

#define INDEX_LEVEL_PEAK_START 550

//! 200 log10(x + 1): dB in tenths.
int32_t index_level_db10(uint32_t x);

#define INDEX_ENDPOINT_BLOCKS 6

//! Finds the end of a spoken question from each frame's RMS. The room's noise floor is the
//! quietest frame of the last several seconds; speech is well above it.
typedef struct {
  int32_t elapsed_ms;
  int32_t block_min_db10[INDEX_ENDPOINT_BLOCKS];
  int32_t block_ms;
  uint8_t block;
  int32_t loud_ms;  //!< loud for this long in a row
  int32_t quiet_ms; //!< quiet for this long in a row
  bool heard;
} IndexEndpoint;

//! @return true once speech has been followed by a pause, or nothing was said for a while.
bool index_endpoint_update(IndexEndpoint *ep, uint32_t rms, int32_t ms);
