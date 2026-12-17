/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef enum {
  IndexWidgetNone, //!< A plain reply bubble
  IndexWidgetBeeper,
  IndexWidgetReminder,
} IndexWidget;

//! Keys of the Dictionary the phone sends a card as. Unknown keys are skipped.
enum {
  IndexCardKeyQuestion = 0, //!< cstring: a feed turn's question
  IndexCardKeyWidget = 1,   //!< uint8: an IndexWidget
  IndexCardKeyText = 2,     //!< cstring
  IndexCardKeyConfirm = 3,  //!< cstring: the tool call the card asks to allow
  IndexCardKeyRid = 4,      //!< int32: the recording that call belongs to
};

//! An answer card.
typedef struct {
  IndexWidget widget;
  char *text; //!< UTF-8, cut to text_size - 1 bytes on a character boundary
  size_t text_size;
  char *confirm; //!< The tool call to allow; empty if the card asks nothing
  size_t confirm_size;
  int32_t rid; //!< The recording the call belongs to
} IndexCard;

//! Drops a UTF-8 character cut short at the end of `s`.
void index_utf8_trim(char *s);

//! Parses a card. Fills `text` and `confirm`, which the caller points at its buffers.
//! @return false on a malformed Dictionary or a card without a string text.
bool index_card_parse(const uint8_t *dict, size_t size, IndexCard *card);

//! Parses a feed turn: a card and its question.
bool index_card_parse_turn(const uint8_t *dict, size_t size, char *question, size_t question_size,
                           IndexCard *card);
