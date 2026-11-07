# SPDX-FileCopyrightText: 2026 Core Devices LLC
# SPDX-License-Identifier: Apache-2.0

pebble_unit_test(test_index
  SOURCES
    pebble/subsys/graphics/animation/timing.c
    pebble/apps/normal/system/index/index_codec.c
    pebble/apps/normal/system/index/index_history.c
    pebble/apps/normal/system/index/index_json.c
    pebble/apps/normal/system/index/index_layout.c
    pebble/apps/normal/system/index/index_motion.c
  DEFINES CONFIG_APP_INDEX=1
)
