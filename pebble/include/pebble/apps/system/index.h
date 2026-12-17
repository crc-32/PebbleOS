/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <pebble/process_management/pebble_process_md.h>
#include <pebble/services/audio_endpoint.h>

const PebbleProcessMd *index_app_get_info(void);

//! The phone's answer to the setup of an audio stream voice session. Called by the voice
//! endpoint for every such session; Index takes its own.
void index_app_handle_stream_setup_result(AudioEndpointSessionId session_id, uint8_t result);
