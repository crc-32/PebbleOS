/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#ifdef CONFIG_APP_INDEX

#include "index_codec.h"

#include <pbl/util/math.h>

int32_t index_level_db10(uint32_t x) {
  uint64_t v = (uint64_t)x + 1;
  int32_t whole = 0;
  while (v >= 2u << whole) {
    whole++;
  }
  // The mantissa in [1, 2) as Q30, then its log2 a bit at a time by squaring.
  uint64_t m = (v << 30) >> whole;
  int32_t log2_q16 = whole << 16;
  for (int32_t bit = 1 << 15; bit; bit >>= 1) {
    m = (m * m) >> 30;
    if (m >= (2ull << 30)) {
      m >>= 1;
      log2_q16 |= bit;
    }
  }
  // 200 log10(2) = 60.206
  return (int32_t)(((int64_t)log2_q16 * 60206) / (65536 * 1000));
}

// Calibration: raise QUIET if room noise shows as bars; MIN_PEAK keeps quiet sound from filling
// the bar.
#define QUIET_DB10    300
#define MIN_PEAK_DB10 550
#define PEAK_FALL     3

uint8_t index_level_update(int32_t *peak_db10, uint32_t rms) {
  const int32_t db = index_level_db10(rms);
  *peak_db10 = PBL_MAX(PBL_MAX(MIN_PEAK_DB10, db), *peak_db10 - PEAK_FALL);
  return PBL_CLAMP((db - QUIET_DB10) * 255 / (*peak_db10 - QUIET_DB10), 0, 255);
}

// Calibration: SILENCE_MS is the pause that ends a question. Speech starts SPEECH_DB10 above the
// floor and lasts while it stays PAUSE_DB10 above it; nothing under the waveform's QUIET_DB10 is
// speech. Until the room is measured it is taken to be quiet, so talking at once counts. A frame
// or two can hold the mic's start-up.
#define EP_WARMUP_MS    210
#define EP_ONSET_MS     140
#define EP_SILENCE_MS   1200
#define EP_NO_SPEECH_MS 8000
#define EP_SPEECH_DB10  120
#define EP_PAUSE_DB10   60
#define EP_MIN_DB10     (QUIET_DB10 - EP_PAUSE_DB10)
// ponytail: noise that jumps SPEECH_DB10 reads as speech until it is the floor, about 8 s.
#define EP_BLOCK_MS  1300
#define EP_NO_FRAMES INT32_MAX

bool index_endpoint_update(IndexEndpoint *ep, uint32_t rms, int32_t ms) {
  const bool first = ep->elapsed_ms <= EP_WARMUP_MS;
  ep->elapsed_ms += ms;
  if (ep->elapsed_ms <= EP_WARMUP_MS) {
    return false;
  }
  if (first) {
    for (int i = 0; i < INDEX_ENDPOINT_BLOCKS; i++) {
      ep->block_min_db10[i] = EP_NO_FRAMES;
    }
  } else if (ep->block_ms >= EP_BLOCK_MS) {
    ep->block = (ep->block + 1) % INDEX_ENDPOINT_BLOCKS;
    ep->block_min_db10[ep->block] = EP_NO_FRAMES;
    ep->block_ms = 0;
  }
  ep->block_ms += ms;
  const int32_t db = PBL_MAX(index_level_db10(rms), EP_MIN_DB10);
  ep->block_min_db10[ep->block] = PBL_MIN(ep->block_min_db10[ep->block], db);
  int32_t floor_db10 = ep->elapsed_ms <= EP_WARMUP_MS + EP_BLOCK_MS ? EP_MIN_DB10 : EP_NO_FRAMES;
  for (int i = 0; i < INDEX_ENDPOINT_BLOCKS; i++) {
    floor_db10 = PBL_MIN(floor_db10, ep->block_min_db10[i]);
  }
  ep->loud_ms = db >= floor_db10 + EP_SPEECH_DB10 ? ep->loud_ms + ms : 0;
  ep->quiet_ms = db >= floor_db10 + EP_PAUSE_DB10 ? 0 : ep->quiet_ms + ms;
  ep->heard = ep->heard || ep->loud_ms >= EP_ONSET_MS;
  if (!ep->heard) {
    return ep->elapsed_ms >= EP_NO_SPEECH_MS;
  }
  return ep->quiet_ms >= EP_SILENCE_MS;
}

#endif
