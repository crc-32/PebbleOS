/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include "index_card.h"
#include "index_codec.h"
#include "index_layout.h"
#include "index_motion.h"

#include <stdbool.h>
#include <stdint.h>

#include <pebble/applib/app_malloc.h>
#include <pebble/applib/app_timer.h>
#include <pebble/applib/graphics/fonts.h>
#include <pebble/applib/graphics/gdraw_command_image.h>
#include <pebble/graphics/animation/animation.h>
#include <pebble/graphics/ui/layer.h>
#include <pebble/graphics/ui/window.h>
#include <pebble/services/voice_endpoint.h>

// Page entries kept: a turn adds two, the oldest go first.
#define INDEX_CAPACITY 9
// Feed turns the phone sends a page of.
#define INDEX_FEED_TURNS   4
#define INDEX_CONFIRM_SIZE 64
#define INDEX_NOTICE_SIZE  64
#define INDEX_WAVE_BARS    31

// Speex at 9.8 kbps is 1.3 KB/s with each frame's length byte. The spool holds the longest
// recording with two seconds to spare.
#define INDEX_MAX_RECORDING_MS (10 * 1000)
#define INDEX_SPOOL_SIZE       ((INDEX_MAX_RECORDING_MS / 1000 + 2) * 1600)
#define INDEX_FRAME_SAMPLES    320

typedef enum {
  IndexPhaseIdle,
  IndexPhaseListening, //!< The dock's pill: recording, or waiting for the question
  IndexPhaseLifting,   //!< The pill becomes the question's bubble
  IndexPhaseThinking,  //!< The cube turns until the answer is in
  IndexPhaseAnswering, //!< A card's icon unfolds and flies; the answer lands
  IndexPhaseRegrowing, //!< The mic unfolds back into its bubble
} IndexPhase;

typedef enum {
  IndexScrollEase,  //!< a ScrollLayer's animated offset
  IndexScrollMoook, //!< Up / Down: card icons stretch along
} IndexScrollKind;

//! Bulk state, on the app heap.
typedef struct {
  // A turn adds two entries to a page trimmed below INDEX_CAPACITY.
  IndexItem items[INDEX_CAPACITY + 1];
  int count;
  //! The answer waiting for the cube to close
  IndexItem answer;
  bool answer_ready;
  //! A feed page coming in a turn at a time: a question and its answer each
  IndexItem staged[2 * INDEX_FEED_TURNS];
  int staged_count;     //!< turns the phone said the page has (at most INDEX_FEED_TURNS kept)
  uint32_t staged_mask; //!< turns received
  bool staged_pending;  //!< complete, waiting for the turn to end
  bool staged_latest;   //!< rest on the latest, not at the end
  int16_t frame[INDEX_FRAME_SAMPLES]; //!< the mic frame being encoded
} IndexStore;

typedef struct {
  Window window;
  Layer layer;
  IndexStore *store;

  // Fonts and metrics
  GFont font;
  GFont clock_font;
  IndexMetrics metrics;
  int16_t content_height;

  // Art: one of each, kept while open
  GDrawCommandImage *tail;
  GDrawCommandImage *query_tail;
  GColor tail_color;
  GColor query_tail_color;
  GDrawCommandImage *mic;
  GDrawCommandImage *icons[3]; //!< by IndexWidget, 36 px
  GDrawCommandImage *docks[3]; //!< by IndexWidget, as they unfold in the dock
  GDrawCommandImage *scratch;  //!< a scaled copy of one of the above
  size_t scratch_size;

  // Scrolling
  int16_t offset;
  Animation *scroll;
  int16_t scroll_from;
  int16_t scroll_to;
  IndexScrollKind scroll_kind;
  bool stepping;         //!< an Up / Down step runs: card icons stretch
  int32_t step_progress; //!< its linear progress
  AppTimer *bar_timer;
  bool bar_visible;

  // The turn. Every animation runs off one frame timer, stopped when none is left.
  IndexPhase phase;
  uint64_t phase_start_ms;
  AppTimer *frame_timer;
  // Listening
  bool listen_recording; //!< the mic records
  bool open_done;
  int8_t wave_half; //!< bars revealed either side of the middle, -1 none
  uint8_t levels[INDEX_WAVE_BARS];
  // Lift
  IndexLift lift;
  IndexLiftFrame lift_frame;
  int16_t lift_scroll_from;
  int16_t lift_scroll_to;
  int lift_item;
  // The question's words fading in
  uint64_t fade_start_ms;
  int fade_item; //!< -1: none
  // Thinking cube
  uint8_t cube_stage;
  uint64_t cube_stage_ms;
  uint64_t think_start_ms;
  bool cube_stop;
  GBitmap *cube_frame;
  int cube_frame_index;
  // The answer rising into place
  uint64_t reveal_start_ms;
  int reveal_item; //!< -1: none
  // The icon transition: a card's icon unfolding and flying, or the mic unfolding back
  IndexUnfold unfold;
  GDrawCommandImage *unfold_image; //!< one of the art above; nullptr: none running
  uint64_t unfold_start_ms;
  bool unfold_only;
  bool unfold_flying;
  int landing_item; //!< -1: none; its icon is the one flying

  uint32_t history_crc; //!< of the turns last saved

  char notice[INDEX_NOTICE_SIZE];
  AppTimer *notice_timer;
  char clock[12];

  // Phone
  //! 0: none. A recording's is its audio endpoint session, a confirmation's has the top bit set.
  uint16_t request;
  uint16_t next_confirm;
  char confirm[INDEX_CONFIRM_SIZE];
  int32_t confirm_rid;
  int16_t feed_offset;
  int16_t page_wanted; //!< -1: none
  AppTimer *page_timer;
  AppTimer *feed_timer;
  AppTimer *reply_timer;
  bool reply_is_spool;

  // Recording: Speex frames, each after its length, spooled (app heap, while a request holds
  // it) and streamed to the phone as an audio stream voice session
  uint8_t *spool;
  int32_t spool_len;
  int32_t spool_sent;
  bool recording;
  bool encoding;    //!< holds the Speex encoder
  bool stream_open; //!< the audio endpoint session is ours to stop
  bool accepted;    //!< the phone took the voice session: frames may go
  AudioTransferInfoSpeex transfer_info;
  const char *gesture;
  AppTimer *record_timer;
  AppTimer *poll_timer;
  AppTimer *drain_timer;
  AppTimer *setup_timer;
  uint32_t loudest; //!< mean square of the loudest frame since the last poll
  int32_t peak_db10;
  IndexEndpoint endpoint;

  AppTimer *quick_timer;
} IndexApp;

IndexApp *index_app(void);

// index_protocol.c
void index_protocol_init(IndexApp *app);
void index_protocol_deinit(IndexApp *app);
//! Select or a tap on the dock. `gesture`: the ring button sequence it is routed as.
void index_protocol_record(IndexApp *app, const char *gesture);
void index_protocol_end_recording(IndexApp *app);
void index_protocol_cancel_recording(IndexApp *app);
void index_protocol_page(IndexApp *app, bool down);
void index_protocol_pump(IndexApp *app);
//! A turn ended: a deferred feed page lands now.
void index_protocol_turn_idle(IndexApp *app);

// index_audio.c
//! @return a MicCaptureStartResult
int index_audio_start(IndexApp *app);
void index_audio_stop(IndexApp *app);
void index_audio_free(IndexApp *app);
//! RMS of the loudest frame since the last call.
uint32_t index_audio_take_rms(IndexApp *app);

// index_feed_layer.c
void index_feed_init(IndexApp *app);
void index_feed_deinit(IndexApp *app);
//! Sizes an item for the page from its text (type and widget set).
void index_feed_size_item(IndexApp *app, IndexItem *item);
void index_feed_set_text(IndexItem *item, const char *text);
void index_feed_relayout(IndexApp *app);
void index_feed_scroll_to(IndexApp *app, int16_t offset, bool animated);
//! Up / Down to the next stop; false at the end of the page.
bool index_feed_step(IndexApp *app, bool down);
void index_feed_show_notice(IndexApp *app, const char *text);
void index_feed_refresh_time(IndexApp *app);
//! Opens the dock's pill; `recording` when the mic records.
void index_feed_listen(IndexApp *app, bool recording);
void index_feed_push_level(IndexApp *app, uint8_t level);
void index_feed_recording_stopped(IndexApp *app);
//! The pill closes back into the mic, with an optional notice.
void index_feed_cancel_listening(IndexApp *app, const char *notice);
//! The question came: it goes on the page and the cube turns.
void index_feed_heard(IndexApp *app, const char *question);
//! The answer is in `store->answer`: it lands once the cube closes.
void index_feed_answered(IndexApp *app);
//! A failure: a notice while listening, else a "Sorry" reply.
void index_feed_failed(IndexApp *app, const char *message);
//! Replaces the page with the staged feed.
void index_feed_set_turns(IndexApp *app, bool latest);
bool index_feed_busy(IndexApp *app);
void index_feed_stop_scroll(IndexApp *app);

// index_dock.c
void index_dock_init(IndexApp *app);
void index_dock_deinit(IndexApp *app);
//! The pill `open` (0..1024+) of the way from the mic's bubble to the divider: left, width, radius.
void index_dock_pill(int32_t open, int16_t out[3]);
//! The dock: the divider and on it the pill, the cube, or the mic in its bubble.
void index_dock_draw(IndexApp *app, GContext *ctx);
//! What rises over the page: the lift's bubble and the flying icon.
void index_dock_draw_over(IndexApp *app, GContext *ctx);
//! A PDC scaled into `box`; `unfold_ms` >= 0 sets its strokes as the icon transition's at then.
void index_dock_draw_pdc(IndexApp *app, GContext *ctx, GDrawCommandImage *image, GRect box,
                         int32_t unfold_ms);
