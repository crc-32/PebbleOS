/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#ifdef CONFIG_APP_INDEX

#include "index_private.h"

#include <string.h>

#include <pbl/util/math.h>

#include <pebble/applib/mic_capture.h>
#include <pebble/services/mic_capture.h>
#include <pebble/services/voice/voice_speex.h>

//! A frame's length byte holds no more.
#define FRAME_MAX 255

_Static_assert(INDEX_FRAME_SAMPLES == MIC_CAPTURE_FRAME_SAMPLES, "A mic frame is a Speex frame");

static void prv_release_encoder(IndexApp *app) {
  if (app->encoding) {
    app->encoding = false;
    voice_speex_deinit();
  }
}

static void prv_data(const int16_t *samples, size_t count, void *context) {
  IndexApp *app = context;
  if (!app->recording || !app->spool || count != MIC_CAPTURE_FRAME_SAMPLES) {
    return;
  }
  uint64_t energy = 0;
  for (size_t i = 0; i < count; i++) {
    energy += samples[i] * samples[i];
  }
  app->loudest = PBL_MAX(app->loudest, (uint32_t)(energy / count));
  if (app->spool_len + 1 + FRAME_MAX > INDEX_SPOOL_SIZE) {
    // Full: the poll sees the mic stopped and sends what there is.
    mic_capture_stop();
    return;
  }
  // The encoder boosts the samples in place.
  memcpy(app->store->frame, samples, sizeof(app->store->frame));
  const int len =
      voice_speex_encode_frame(app->store->frame, app->spool + app->spool_len + 1, FRAME_MAX);
  if (len > 0) {
    app->spool[app->spool_len] = len;
    app->spool_len += 1 + len;
  }
}

static void prv_stopped(MicCaptureStopReason reason, void *context) {
  // The poll ends the recording.
}

int index_audio_start(IndexApp *app) {
  if (!app->encoding) {
    if (!voice_speex_init()) {
      return MicCaptureStartErrNoMemory;
    }
    app->encoding = true;
  }
  if (voice_speex_get_frame_size() != MIC_CAPTURE_FRAME_SAMPLES) {
    prv_release_encoder(app);
    return MicCaptureStartErrUnavailable;
  }
  if (!app->spool) {
    app->spool = app_malloc(INDEX_SPOOL_SIZE);
    if (!app->spool) {
      prv_release_encoder(app);
      return MicCaptureStartErrNoMemory;
    }
  }
  app->spool_len = 0;
  app->spool_sent = 0;
  app->loudest = 0;
  app->peak_db10 = INDEX_LEVEL_PEAK_START;
  app->endpoint = (IndexEndpoint){};
  const int result =
      mic_capture_start((MicCaptureHandlers){.data = prv_data, .stopped = prv_stopped}, app);
  if (result != MicCaptureStartOk) {
    prv_release_encoder(app);
  }
  return result;
}

void index_audio_stop(IndexApp *app) {
  mic_capture_stop();
  prv_release_encoder(app);
}

void index_audio_free(IndexApp *app) {
  index_audio_stop(app);
  app_free(app->spool);
  app->spool = nullptr;
  app->spool_len = 0;
  app->spool_sent = 0;
}

uint32_t index_audio_take_rms(IndexApp *app) {
  const uint32_t rms = integer_sqrt(app->loudest);
  app->loudest = 0;
  return rms;
}

#endif
