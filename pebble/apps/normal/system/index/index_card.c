/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#ifdef CONFIG_APP_INDEX

#include "index_card.h"

#include <string.h>

#include <pbl/util/math.h>

#include <pebble/applib/dict.h>

static size_t prv_utf8_length(uint8_t lead) {
  return lead < 0xC0 ? 1 : lead < 0xE0 ? 2 : lead < 0xF0 ? 3 : 4;
}

void index_utf8_trim(char *s) {
  size_t len = strlen(s);
  size_t lead = len;
  while (lead > 0 && ((uint8_t)s[lead - 1] & 0xC0) == 0x80) {
    lead--;
  }
  if (lead > 0 && (uint8_t)s[lead - 1] >= 0xC0 &&
      len - (lead - 1) < prv_utf8_length((uint8_t)s[lead - 1])) {
    s[lead - 1] = '\0';
  }
}

//! A string tuple into `out`, which stays empty if there is none.
//! @return false unless it is a string terminated within the tuple.
static bool prv_string(const Tuple *tuple, char *out, size_t size) {
  if (size) {
    out[0] = '\0';
  }
  if (!tuple || tuple->type != TUPLE_CSTRING) {
    return false;
  }
  const size_t len = strnlen(tuple->value->cstring, tuple->length);
  if (len == tuple->length) {
    return false;
  }
  if (size) {
    const size_t kept = PBL_MIN(len, size - 1);
    memcpy(out, tuple->value->cstring, kept);
    out[kept] = '\0';
    if (kept < len) {
      index_utf8_trim(out);
    }
  }
  return true;
}

static bool prv_card(const DictionaryIterator *iter, IndexCard *card) {
  card->widget = IndexWidgetNone;
  card->rid = 0;
  prv_string(dict_find(iter, IndexCardKeyConfirm), card->confirm, card->confirm_size);
  const Tuple *widget = dict_find(iter, IndexCardKeyWidget);
  if (widget && widget->type == TUPLE_UINT && widget->length == 1 &&
      widget->value->uint8 <= IndexWidgetReminder) {
    card->widget = widget->value->uint8;
  }
  const Tuple *rid = dict_find(iter, IndexCardKeyRid);
  if (rid && rid->type == TUPLE_INT && rid->length == sizeof(int32_t)) {
    card->rid = rid->value->int32;
  }
  return prv_string(dict_find(iter, IndexCardKeyText), card->text, card->text_size);
}

bool index_card_parse(const uint8_t *dict, size_t size, IndexCard *card) {
  DictionaryIterator iter = {};
  dict_read_begin_from_buffer(&iter, dict, size);
  return prv_card(&iter, card);
}

bool index_card_parse_turn(const uint8_t *dict, size_t size, char *question, size_t question_size,
                           IndexCard *card) {
  DictionaryIterator iter = {};
  dict_read_begin_from_buffer(&iter, dict, size);
  const bool has_card = prv_card(&iter, card);
  return prv_string(dict_find(&iter, IndexCardKeyQuestion), question, question_size) && has_card;
}

#endif
