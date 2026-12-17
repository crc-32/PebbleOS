/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#ifdef CONFIG_APP_INDEX

#include "index_private.h"

#include <stdlib.h>
#include <string.h>

#include <pbl/kernel/malloc.h>
#include <pbl/kernel/mutex.h>
#include <pbl/kernel/work.h>
#include <pbl/logging/logging.h>
#include <pbl/pp/endpoint.h>
#include <pbl/pp/send.h>
#include <pbl/pp/session.h>
#include <pbl/util/math.h>

#include <pebble/applib/app_light.h>
#include <pebble/applib/mic_capture.h>
#include <pebble/apps/system/index.h>
#include <pebble/core/pebble_tasks.h>
#include <pebble/process_management/app_manager.h>
#include <pebble/process_management/process_manager.h>
#include <pebble/services/audio_endpoint.h>
#include <pebble/services/voice/voice_speex.h>
#include <pebble/services/voice_endpoint.h>

// The Index endpoint, shared with libpebble3's IndexWatchPacket. Little endian; strings run
// to the end of the message, unterminated. Each message starts with the protocol version and its
// command, and all but the feed's go on with the request they belong to. A recording is an audio
// stream voice session, and its request that session's ID.
#define PROTOCOL_VERSION 1
enum {
  CMD_QUESTION = 1,   //!< phone: text
  CMD_ANSWER = 2,     //!< phone: a card's Dictionary
  CMD_ERROR = 3,      //!< phone: text
  CMD_SUBMIT = 7,     //!< watch: the ring button sequence the recording is routed as, if any
  CMD_FEED = 11,      //!< phone: index, count, then that turn's Dictionary
  CMD_FEED_PAGE = 12, //!< watch: the turns back from the latest, in place of a request
  CMD_CONFIRM = 13,   //!< watch: the recording (int32), then the tool call

  // Never on the wire: what the voice and audio endpoints tell of our stream.
  CMD_STREAM_SETUP = 0xF0,   //!< the voice endpoint's result
  CMD_STREAM_STOPPED = 0xF1, //!< the phone stopped it
};

#define HEADER_SIZE 4
#define GESTURE_MAX 32
#define INBOX_MAX   8
//! Zeroed bytes after a message: its text is terminated, and a Tuple cut short stays in it.
#define INBOX_SLACK 8
#define POLL_MS     70
// Past these the phone is taken as gone: until it has the whole recording, then per step.
#define SPOOL_MS      60000
#define REPLY_MS      35000
#define PAGE_MS       5000
#define FEED_RETRY_MS 3000
//! The voice session is asked for again until the phone answers.
#define SETUP_RETRY_MS 3000

// The inbox
////////////////////////////////////////////////////////////////////////////////

//! A message on its way from SysWorkq to the app, on the kernel heap.
typedef struct IndexMessage {
  struct IndexMessage *next;
  uint16_t length;
  uint8_t data[];
} IndexMessage;

static PBL_MUTEX_DEFINE(s_inbox_lock);
static IndexMessage *s_inbox;
static uint8_t s_inbox_count;
static bool s_inbox_open;   //!< Index runs and reads it
static bool s_inbox_posted; //!< a drain is on its way to the app

static void prv_received(IndexApp *app, const uint8_t *data, size_t length);

static bool prv_index_runs(void) {
  return app_manager_get_current_app_md() == index_app_get_info();
}

static IndexMessage *prv_inbox_take_locked(void) {
  IndexMessage *messages = s_inbox;
  s_inbox = nullptr;
  s_inbox_count = 0;
  s_inbox_posted = false;
  return messages;
}

static void prv_inbox_set_open(bool open) {
  pbl_mutex_lock(&s_inbox_lock, PBL_FOREVER);
  IndexMessage *messages = prv_inbox_take_locked();
  s_inbox_open = open;
  pbl_mutex_unlock(&s_inbox_lock);
  while (messages) {
    IndexMessage *next = messages->next;
    pbl_free(messages);
    messages = next;
  }
}

static void prv_inbox_drain(void *unused) {
  // An app killed leaves the inbox open: this may run in the next one.
  if (!prv_index_runs()) {
    return;
  }
  pbl_mutex_lock(&s_inbox_lock, PBL_FOREVER);
  IndexMessage *messages = s_inbox_open ? prv_inbox_take_locked() : nullptr;
  pbl_mutex_unlock(&s_inbox_lock);
  while (messages) {
    IndexMessage *next = messages->next;
    prv_received(index_app(), messages->data, messages->length);
    pbl_free(messages);
    messages = next;
  }
}

//! SysWorkq. Dropped unless Index runs and keeps up.
static void prv_inbox_put(const uint8_t *data, size_t length) {
  if (length == 0 || length > UINT16_MAX || !prv_index_runs()) {
    return;
  }
  IndexMessage *message = pbl_zalloc(sizeof(*message) + length + INBOX_SLACK);
  if (!message) {
    return;
  }
  message->length = length;
  memcpy(message->data, data, length);

  pbl_mutex_lock(&s_inbox_lock, PBL_FOREVER);
  const bool kept = s_inbox_open && s_inbox_count < INBOX_MAX;
  bool post = false;
  if (kept) {
    IndexMessage **tail = &s_inbox;
    while (*tail) {
      tail = &(*tail)->next;
    }
    *tail = message;
    s_inbox_count++;
    post = !s_inbox_posted;
    s_inbox_posted = true;
  }
  pbl_mutex_unlock(&s_inbox_lock);
  if (!kept) {
    PBL_LOG_WRN("Message %d dropped", data[1]);
    pbl_free(message);
  } else if (post) {
    process_manager_call(PebbleTask_App, prv_inbox_drain, nullptr);
  }
}

static void prv_endpoint_handler(struct pbl_pp_session *session, const uint8_t *data,
                                 size_t length) {
  if (length < 2 || data[1] >= CMD_STREAM_SETUP) {
    return;
  }
  if (data[0] != PROTOCOL_VERSION) {
    PBL_LOG_WRN("Phone speaks version %d, not %d", data[0], PROTOCOL_VERSION);
    return;
  }
  prv_inbox_put(data, length);
}

PBL_PP_ENDPOINT_DEFINE(PBL_PP_ENDPOINT_INDEX, prv_endpoint_handler);

static void prv_put_stream_news(uint8_t cmd, AudioEndpointSessionId session_id, uint8_t value) {
  const uint8_t message[] = {PROTOCOL_VERSION, cmd, session_id & 0xFF, session_id >> 8, value};
  prv_inbox_put(message, sizeof(message));
}

void index_app_handle_stream_setup_result(AudioEndpointSessionId session_id, uint8_t result) {
  prv_put_stream_news(CMD_STREAM_SETUP, session_id, result);
}

static void prv_stream_stopped_bg(void *data) {
  prv_put_stream_news(CMD_STREAM_STOPPED, (uintptr_t)data, 0);
}

//! Called by the audio endpoint with its lock held, which a stop on the app task waits on.
static void prv_stream_stopped(AudioEndpointSessionId session_id) {
  pbl_sys_work_call(prv_stream_stopped_bg, (void *)(uintptr_t)session_id);
}

// Writing
////////////////////////////////////////////////////////////////////////////////

static size_t prv_header(uint8_t *message, uint8_t cmd, uint16_t value) {
  message[0] = PROTOCOL_VERSION;
  message[1] = cmd;
  message[2] = value & 0xFF;
  message[3] = value >> 8;
  return HEADER_SIZE;
}

static bool prv_send(const uint8_t *message, size_t length) {
  struct pbl_pp_session *session = pbl_pp_session_get_system();
  return session && pbl_pp_send(session, PBL_PP_ENDPOINT_INDEX, message, length,
                                PBL_PP_DEFAULT_TIMEOUT_MS) == 0;
}

// The request
////////////////////////////////////////////////////////////////////////////////

static void prv_cancel(AppTimer **timer) {
  app_timer_cancel(*timer);
  *timer = nullptr;
}

//! Nothing of the request is left running. A stream stopped before its submit is dropped by the
//! phone.
static void prv_end_request(IndexApp *app) {
  app->recording = false;
  prv_cancel(&app->record_timer);
  prv_cancel(&app->poll_timer);
  prv_cancel(&app->reply_timer);
  prv_cancel(&app->drain_timer);
  prv_cancel(&app->setup_timer);
  index_audio_free(app);
  if (app->stream_open) {
    app->stream_open = false;
    audio_endpoint_stop_transfer(app->request);
  }
  app->accepted = false;
  app->request = 0;
}

static void prv_reply_timeout(void *data) {
  IndexApp *app = data;
  app->reply_timer = nullptr;
  const bool spool = app->reply_is_spool;
  prv_end_request(app);
  index_feed_failed(app, spool ? "I can't reach your phone" : "your phone didn't answer");
}

//! One reply timer at a time: a stale one would fail a later request.
static void prv_await_reply(IndexApp *app, uint32_t ms) {
  prv_cancel(&app->reply_timer);
  app->reply_is_spool = ms == SPOOL_MS;
  app->reply_timer = app_timer_register(ms, prv_reply_timeout, app);
}

//! Asks the phone for the voice session the recording streams in, until it answers.
static void prv_setup_stream(void *data) {
  IndexApp *app = data;
  app->setup_timer = nullptr;
  if (!app->stream_open || app->accepted) {
    return;
  }
  if (pbl_pp_session_get_system()) {
    AudioTransferInfoSpeex info = app->transfer_info;
    Uuid uuid = index_app_get_info()->uuid;
    voice_endpoint_setup_session(VoiceEndpointSessionTypeAudioStream, app->request, &info, &uuid);
  }
  app->setup_timer = app_timer_register(SETUP_RETRY_MS, prv_setup_stream, app);
}

//! As much of the spool as the link takes; then, the recording over, its submit and the stop.
void index_protocol_pump(IndexApp *app) {
  if (!app->spool || !app->stream_open || !app->accepted || !pbl_pp_session_get_system()) {
    return;
  }
  while (app->spool_sent < app->spool_len) {
    uint8_t *frame = app->spool + app->spool_sent;
    if (!audio_endpoint_add_frame(app->request, frame + 1, frame[0])) {
      return;
    }
    app->spool_sent += 1 + frame[0];
  }
  if (app->recording) {
    return;
  }
  uint8_t message[HEADER_SIZE + GESTURE_MAX];
  size_t length = prv_header(message, CMD_SUBMIT, app->request);
  if (app->gesture) {
    const size_t gesture_length = PBL_MIN(strlen(app->gesture), (size_t)GESTURE_MAX);
    memcpy(message + length, app->gesture, gesture_length);
    length += gesture_length;
  }
  if (!prv_send(message, length)) {
    return;
  }
  app->stream_open = false;
  audio_endpoint_stop_transfer(app->request);
  index_audio_free(app);
  prv_cancel(&app->drain_timer);
  prv_await_reply(app, REPLY_MS);
}

//! After the recording, until the phone has all of it.
static void prv_drain(void *data) {
  IndexApp *app = data;
  app->drain_timer = nullptr;
  index_protocol_pump(app);
  if (app->spool && app->stream_open && !app->recording) {
    app->drain_timer = app_timer_register(POLL_MS, prv_drain, app);
  }
}

// Recording
////////////////////////////////////////////////////////////////////////////////

void index_protocol_end_recording(IndexApp *app) {
  if (!app->recording) {
    return;
  }
  app->recording = false;
  prv_cancel(&app->record_timer);
  prv_cancel(&app->poll_timer);
  index_audio_stop(app);
  index_feed_recording_stopped(app);
  prv_await_reply(app, SPOOL_MS);
  prv_drain(app);
}

static void prv_record_timeout(void *data) {
  IndexApp *app = data;
  app->record_timer = nullptr;
  index_protocol_end_recording(app);
}

//! Every POLL_MS while recording: a waveform bar, more to stream, and listening for the end.
static void prv_poll(void *data) {
  IndexApp *app = data;
  app->poll_timer = nullptr;
  if (!app->recording) {
    return;
  }
  const uint32_t rms = index_audio_take_rms(app);
  index_feed_push_level(app, index_level_update(&app->peak_db10, rms));
  // Stopped by the system, a full spool or a pause after speaking: what was recorded still goes.
  if (!mic_capture_is_active() || index_endpoint_update(&app->endpoint, rms, POLL_MS)) {
    index_protocol_end_recording(app);
    return;
  }
  index_protocol_pump(app);
  app->poll_timer = app_timer_register(POLL_MS, prv_poll, app);
}

//! Allows the call the last answer asked about; the phone answers with what the agent did.
static void prv_confirm(IndexApp *app) {
  uint8_t message[HEADER_SIZE + sizeof(int32_t) + INDEX_CONFIRM_SIZE];
  const size_t call_length = strnlen(app->confirm, INDEX_CONFIRM_SIZE);
  const int32_t rid = app->confirm_rid;
  prv_end_request(app);
  app->request = 0x8000 | app->next_confirm;
  app->next_confirm = (app->next_confirm + 1) & 0x7FFF;
  size_t length = prv_header(message, CMD_CONFIRM, app->request);
  for (unsigned i = 0; i < sizeof(rid); i++) {
    message[length++] = (uint32_t)rid >> (8 * i);
  }
  memcpy(message + length, app->confirm, call_length);
  length += call_length;
  app->confirm[0] = '\0';
  index_feed_listen(app, false);
  if (!prv_send(message, length)) {
    prv_end_request(app);
    index_feed_failed(app, "I can't reach your phone");
    return;
  }
  prv_await_reply(app, REPLY_MS);
}

void index_protocol_record(IndexApp *app, const char *gesture) {
  if (app->recording) {
    index_protocol_end_recording(app);
    return;
  }
  if (index_feed_busy(app)) {
    return;
  }
  if (app->confirm[0]) {
    prv_confirm(app);
    return;
  }
  prv_end_request(app);
  app->feed_offset = 0; // the phone's next feed is the latest again
  app->gesture = gesture;
  app->recording = true;
  int result = index_audio_start(app);
  if (result == MicCaptureStartOk) {
    app->request = audio_endpoint_setup_transfer(prv_stream_stopped);
    if (app->request == AUDIO_ENDPOINT_SESSION_INVALID_ID) {
      result = MicCaptureStartErrBusy;
    }
  }
  if (result != MicCaptureStartOk) {
    PBL_LOG_WRN("Mic capture failed: %d", result);
    prv_end_request(app);
    index_feed_show_notice(app, result == MicCaptureStartErrUnavailable
                                    ? "This watch has no microphone."
                                : result == MicCaptureStartErrPermissionDenied
                                    ? "Allow Index to use the microphone in the Pebble app."
                                    : "I can't listen right now.");
    return;
  }
  app->stream_open = true;
  voice_speex_get_transfer_info(&app->transfer_info);
  prv_setup_stream(app);
  index_feed_listen(app, true);
  app->record_timer = app_timer_register(INDEX_MAX_RECORDING_MS, prv_record_timeout, app);
  app->poll_timer = app_timer_register(POLL_MS, prv_poll, app);
}

void index_protocol_cancel_recording(IndexApp *app) {
  if (!app->recording) {
    return;
  }
  prv_end_request(app);
  index_feed_cancel_listening(app, nullptr);
}

// The feed
////////////////////////////////////////////////////////////////////////////////

static bool prv_send_page(int16_t offset) {
  uint8_t message[HEADER_SIZE];
  return prv_send(message, prv_header(message, CMD_FEED_PAGE, offset));
}

static void prv_page_timeout(void *data) {
  IndexApp *app = data;
  app->page_timer = nullptr;
  app->page_wanted = -1;
}

void index_protocol_page(IndexApp *app, bool down) {
  const int16_t want = app->feed_offset + (down ? -INDEX_FEED_TURNS : INDEX_FEED_TURNS);
  if (want < 0 || app->page_wanted >= 0 || index_feed_busy(app)) {
    return;
  }
  if (!prv_send_page(want)) {
    index_feed_show_notice(app, "Connect your phone for more.");
    return;
  }
  app->page_wanted = want;
  prv_cancel(&app->page_timer);
  app->page_timer = app_timer_register(PAGE_MS, prv_page_timeout, app);
}

void index_protocol_turn_idle(IndexApp *app) {
  IndexStore *store = app->store;
  if (store->staged_pending) {
    store->staged_pending = false;
    index_feed_set_turns(app, store->staged_latest);
  }
}

static void prv_feed_turn(IndexApp *app, int32_t index, int32_t count, const uint8_t *dict,
                          size_t size) {
  IndexStore *store = app->store;
  if (count <= 0) {
    store->staged_count = 0;
    store->staged_mask = 0;
    if (app->page_wanted >= 0) {
      index_feed_show_notice(
          app, app->page_wanted > app->feed_offset ? "Nothing earlier." : "Nothing newer.");
    } else if (index_feed_busy(app)) {
      store->staged_pending = true;
      store->staged_latest = true;
    } else {
      index_feed_set_turns(app, true); // the phone has no feed at all
    }
    app->page_wanted = -1;
    prv_cancel(&app->page_timer);
    return;
  }
  if (index == 0 || count != store->staged_count) {
    store->staged_count = count;
    store->staged_mask = 0;
    store->staged_pending = false;
  }
  // Oldest first: the page keeps the latest INDEX_FEED_TURNS.
  if (index < 0 || index >= count) {
    return;
  }
  const int32_t keep = PBL_MIN(count, INDEX_FEED_TURNS);
  const int32_t slot = index - (count - keep);
  if (slot < 0 || slot >= INDEX_FEED_TURNS) {
    return;
  }
  IndexItem *question = &store->staged[2 * slot];
  IndexItem *answer = &store->staged[2 * slot + 1];
  char confirm[INDEX_CONFIRM_SIZE];
  IndexCard card = {
    .text = answer->text,
    .text_size = sizeof(answer->text),
    .confirm = confirm,
    .confirm_size = sizeof(confirm),
  };
  if (!index_card_parse_turn(dict, size, question->text, sizeof(question->text), &card)) {
    PBL_LOG_WRN("Bad feed turn %d", (int)index);
    return;
  }
  question->type = IndexItemQuery;
  question->widget = IndexWidgetNone;
  index_layout_collapse_newlines(question->text);
  answer->type = card.widget == IndexWidgetNone ? IndexItemReply : IndexItemCard;
  answer->widget = card.widget;
  index_layout_collapse_newlines(answer->text);
  store->staged_mask |= 1u << slot;
  if (store->staged_mask != (1u << keep) - 1) {
    return;
  }
  const bool paged = app->page_wanted >= 0;
  if (paged) {
    app->feed_offset = app->page_wanted;
  }
  app->page_wanted = -1;
  prv_cancel(&app->page_timer);
  store->staged_mask = 0;
  if (index_feed_busy(app)) {
    store->staged_pending = true;
    store->staged_latest = !paged;
  } else {
    index_feed_set_turns(app, !paged);
  }
}

//! Asks for the latest feed, again until it could be sent.
static void prv_request_feed(void *data) {
  IndexApp *app = data;
  app->feed_timer = nullptr;
  if (!prv_send_page(0)) {
    app->feed_timer = app_timer_register(FEED_RETRY_MS, prv_request_feed, app);
  }
}

// Receiving
////////////////////////////////////////////////////////////////////////////////

static void prv_answered(IndexApp *app) {
  prv_end_request(app);
  app_light_enable_interaction();
}

//! `data` is followed by INBOX_SLACK zeroed bytes.
static void prv_received(IndexApp *app, const uint8_t *data, size_t length) {
  if (length < HEADER_SIZE) {
    return;
  }
  const uint8_t cmd = data[1];
  const uint8_t *body = data + HEADER_SIZE;
  const size_t body_size = length - HEADER_SIZE;
  if (cmd == CMD_FEED) {
    prv_feed_turn(app, data[2], data[3], body, body_size);
    return;
  }
  const uint16_t id = data[2] | (data[3] << 8);
  if (!app->request || id != app->request) {
    return; // a late reply
  }
  const char *text = (const char *)body;
  IndexStore *store = app->store;
  switch (cmd) {
    case CMD_STREAM_SETUP:
      if (!app->stream_open || app->accepted || body_size < 1) {
        break;
      }
      if (body[0] == VoiceEndpointResultSuccess) {
        app->accepted = true;
        prv_cancel(&app->setup_timer);
        index_protocol_pump(app);
      } else {
        PBL_LOG_WRN("Phone refused the recording (%d)", body[0]);
        app->stream_open = false;
        audio_endpoint_cancel_transfer(app->request);
        prv_end_request(app);
        index_feed_failed(app, "I can't reach your phone");
      }
      break;
    case CMD_STREAM_STOPPED:
      if (app->stream_open) {
        app->stream_open = false; // the endpoint closed it already
        prv_end_request(app);
        index_feed_failed(app, "I can't reach your phone");
      }
      break;
    case CMD_QUESTION: {
      // Nothing heard: no answer follows. Otherwise the answer gets its own REPLY_MS.
      bool blank = true;
      for (const char *p = text; *p && blank; p++) {
        blank = *p == ' ' || *p == '\n' || *p == '\t' || *p == '\r';
      }
      if (blank) {
        prv_end_request(app);
      } else {
        prv_await_reply(app, REPLY_MS);
      }
      index_feed_heard(app, text);
      break;
    }
    case CMD_ANSWER: {
      IndexItem *item = &store->answer;
      IndexCard card = {
        .text = item->text,
        .text_size = sizeof(item->text),
        .confirm = app->confirm,
        .confirm_size = sizeof(app->confirm),
      };
      const bool parsed = index_card_parse(body, body_size, &card);
      prv_answered(app);
      if (!parsed) {
        PBL_LOG_WRN("Bad answer");
        app->confirm[0] = '\0';
        index_feed_failed(app, "your phone didn't answer");
        break;
      }
      item->type = card.widget == IndexWidgetNone ? IndexItemReply : IndexItemCard;
      item->widget = card.widget;
      app->confirm_rid = card.rid;
      index_layout_collapse_newlines(item->text);
      index_feed_answered(app);
      break;
    }
    case CMD_ERROR:
      prv_answered(app);
      index_feed_failed(app, text);
      break;
    default:
      break;
  }
}

void index_protocol_init(IndexApp *app) {
  app->next_confirm = rand() & 0x7FFF;
  app->page_wanted = -1;
  prv_inbox_set_open(true);
  prv_request_feed(app);
}

void index_protocol_deinit(IndexApp *app) {
  prv_end_request(app);
  prv_cancel(&app->page_timer);
  prv_cancel(&app->feed_timer);
  prv_inbox_set_open(false);
}

#endif
