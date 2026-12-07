#ifndef WRIST_AI_TOUCH_NAVIGATION_H
#define WRIST_AI_TOUCH_NAVIGATION_H

#include <stdbool.h>
#include <stdint.h>
#include "touch_gesture.h"

typedef enum {
  WRIST_TOUCH_PAGE_ROOT_IDLE = 0,
  WRIST_TOUCH_PAGE_ROOT_RESPONSE,
  WRIST_TOUCH_PAGE_ROOT_REVIEW,
  WRIST_TOUCH_PAGE_ROOT_RECORDING,
  WRIST_TOUCH_PAGE_ROOT_BUSY,
  WRIST_TOUCH_PAGE_SECONDARY
} WristTouchPage;

typedef enum {
  WRIST_TOUCH_BACK_IGNORE = 0,
  WRIST_TOUCH_BACK_POP,
  WRIST_TOUCH_BACK_RESPONSE_HOME,
  WRIST_TOUCH_BACK_CANCEL_REVIEW,
  WRIST_TOUCH_BACK_REJECT_BUSY
} WristTouchBackRoute;

WristTouchBackRoute wrist_touch_back_route(WristTouchPage page);

WristTouchAction wrist_touch_resolve_response_action(WristTouchAction action,
                                                     bool is_response);
int16_t wrist_touch_page_offset(int16_t current, int16_t viewport,
                               int16_t content, int16_t drag_y);
int16_t wrist_touch_sheet_travel(int16_t delta, int16_t height);
bool wrist_touch_sheet_commit(int16_t travel, int16_t velocity, int16_t height);
uint16_t wrist_touch_settle_progress(uint16_t progress);

bool wrist_touch_variable_row_at(int16_t content_y, uint16_t row_count,
                                 int compact_row, int16_t compact_height,
                                 int16_t regular_height, uint16_t *row);

bool wrist_touch_two_section_row_at(
  int16_t content_y,
  int16_t first_header_height, uint16_t first_rows,
  int16_t first_row_height,
  int16_t second_header_height, uint16_t second_rows,
  int16_t second_row_height,
  uint16_t *section, uint16_t *row);

#endif
