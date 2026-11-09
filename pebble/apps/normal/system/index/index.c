/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

//! Index: ask by voice, see the answers. The mic records on the watch and streams to the phone
//! (CoreApp), which sends back the question and the answer. See DESIGN.md.

#ifdef CONFIG_APP_INDEX

#include "index_private.h"

#include <string.h>

#include <pbl/i18n/i18n.h>
#include <pbl/kernel/assert.h>
#include <pbl/kernel/time.h>
#include <pbl/util/math.h>

#include <pebble/applib/app.h>
#include <pebble/applib/app_launch_reason.h>
#include <pebble/applib/app_malloc.h>
#include <pebble/applib/tick_timer_service.h>
#include <pebble/apps/system/index.h>
#include <pebble/process_state/app_state/app_state.h>
#include <pebble/ui/app_window_stack.h>
#include <resource/resource_ids.auto.h>

#define SELECT_GESTURE_CLICK_HOLD "short long"
#define SCROLL_REPEAT_MS          180
#define QUICK_LAUNCH_DELAY_MS     300

IndexApp *index_app(void) {
  return app_state_get_user_data();
}

// Buttons
////////////////////////////////////////////////////////////////////////////////

static void prv_select(ClickRecognizerRef recognizer, void *context) {
  index_protocol_record(context, nullptr);
}

static void prv_select_double(ClickRecognizerRef recognizer, void *context) {
  index_protocol_record(context, SELECT_GESTURE_CLICK_HOLD);
}

static void prv_scroll(IndexApp *app, bool down) {
  if (index_feed_busy(app)) {
    return;
  }
  if (!index_feed_step(app, down)) {
    index_protocol_page(app, down);
  }
}

static void prv_up(ClickRecognizerRef recognizer, void *context) {
  prv_scroll(context, false);
}

static void prv_down(ClickRecognizerRef recognizer, void *context) {
  prv_scroll(context, true);
}

//! Back drops a recording and keeps Index open; otherwise it exits.
static void prv_back(ClickRecognizerRef recognizer, void *context) {
  IndexApp *app = context;
  if (app->recording) {
    index_protocol_cancel_recording(app);
  } else {
    app_window_stack_pop_all(true);
  }
}

static void prv_click_config(void *context) {
  window_single_click_subscribe(BUTTON_ID_BACK, prv_back);
  window_single_click_subscribe(BUTTON_ID_SELECT, prv_select);
  window_multi_click_subscribe(BUTTON_ID_SELECT, 2, 2, 0, true, prv_select_double);
  window_single_repeating_click_subscribe(BUTTON_ID_UP, SCROLL_REPEAT_MS, prv_up);
  window_single_repeating_click_subscribe(BUTTON_ID_DOWN, SCROLL_REPEAT_MS, prv_down);
}

// App
////////////////////////////////////////////////////////////////////////////////

static void prv_tick(struct pbl_tm *tick_time, TimeUnits units_changed) {
  index_feed_refresh_time(index_app());
}

static void prv_quick_launch(void *data) {
  IndexApp *app = data;
  app->quick_timer = nullptr;
  if (!app->recording) {
    index_protocol_record(app, nullptr);
  }
}

static void prv_init(void) {
  IndexApp *app = app_zalloc_check(sizeof(*app));
  app_state_set_user_data(app);
  // All bulk state is one block in the volatile heap, freed on exit.
  app->store = app_malloc(sizeof(*app->store));
  PBL_ASSERTN(app->store);
  memset(app->store, 0, sizeof(*app->store));

  window_init(&app->window, WINDOW_NAME("Index"));
  window_set_click_config_provider_with_context(&app->window, prv_click_config, app);
  index_feed_init(app);
  index_protocol_init(app);
  app_window_stack_push(&app->window, true);
  tick_timer_service_subscribe(MINUTE_UNIT, prv_tick);

  if (app_launch_reason() == APP_LAUNCH_QUICK_LAUNCH) {
    app->quick_timer = app_timer_register(QUICK_LAUNCH_DELAY_MS, prv_quick_launch, app);
  }
}

static void prv_deinit(void) {
  IndexApp *app = index_app();
  tick_timer_service_unsubscribe();
  app_timer_cancel(app->quick_timer);
  index_protocol_deinit(app);
  index_feed_deinit(app);
  app_free(app->store);
  app->store = nullptr;
}

static void prv_main(void) {
  prv_init();
  app_event_loop();
  prv_deinit();
}

const PebbleProcessMd *index_app_get_info(void) {
  static const PebbleProcessMdSystem s_index_app_info = {
    .common =
        {
          .main_func = prv_main,
          // The Alloy watchapp's: CoreApp talks to this one.
          .uuid =
              {0xf7, 0x7f, 0xce, 0x2d, 0x60, 0x16, 0x47, 0xd5, 0x84, 0xdb, 0x98, 0x43, 0x35, 0x03,
               0x96, 0x81},
        },
    .name = i18n_noop("Index"),
    .icon_resource_id = RESOURCE_ID_MIC_BANNER_ICON,
  };
  return (const PebbleProcessMd *)&s_index_app_info;
}

#endif
