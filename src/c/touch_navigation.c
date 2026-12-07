#include "touch_navigation.h"

int16_t wrist_touch_page_offset(int16_t current, int16_t viewport,
                               int16_t content, int16_t drag_y) {
  if (viewport <= 0 || content <= viewport) return 0;
  int32_t limit = (int32_t)content - viewport;
  int32_t position = -(int32_t)current;
  if (position < 0) position = 0;
  if (position > limit) position = limit;
  // Use a stable page grid so returning from a short last page is symmetric.
  if (drag_y <= -18) position = (position / viewport + 1) * viewport;
  else if (drag_y >= 18 && position > 0)
    position = ((position - 1) / viewport) * viewport;
  if (position > limit) position = limit;
  return (int16_t)-position;
}

int16_t wrist_touch_sheet_travel(int16_t delta, int16_t height) {
  if (delta <= 0 || height <= 0) return 0;
  // Direct tracking, then increasing resistance near the full-height stop.
  int32_t limit = height * 4 / 5;
  int32_t distance = delta;
  if (distance > limit) distance = limit + (distance - limit) / 3;
  return distance > height ? height : (int16_t)distance;
}

bool wrist_touch_sheet_commit(int16_t travel, int16_t velocity, int16_t height) {
  if (height <= 0 || velocity < -450) return false;
  return travel >= height / 4 || (travel >= 16 && velocity >= 450);
}

uint16_t wrist_touch_settle_progress(uint16_t progress) {
  // Monotonic quintic ease-out: fast continuation, quiet landing, no bounce.
  int64_t inverse = 65535 - progress;
  int64_t tail = inverse;
  for (int i = 1; i < 5; i++) tail = tail * inverse / 65535;
  return (uint16_t)(65535 - tail);
}

WristTouchAction wrist_touch_resolve_response_action(WristTouchAction action,
                                                     bool is_response) {
  // The reply shares Home's full-width swipe classifier, not its right destination.
  if (is_response && action == WRIST_TOUCH_HOME_NOTES)
    return WRIST_TOUCH_BACK;
  return action;
}

WristTouchBackRoute wrist_touch_back_route(WristTouchPage page) {
  switch (page) {
    case WRIST_TOUCH_PAGE_SECONDARY:
      return WRIST_TOUCH_BACK_POP;
    case WRIST_TOUCH_PAGE_ROOT_RESPONSE:
      return WRIST_TOUCH_BACK_RESPONSE_HOME;
    case WRIST_TOUCH_PAGE_ROOT_REVIEW:
      return WRIST_TOUCH_BACK_CANCEL_REVIEW;
    case WRIST_TOUCH_PAGE_ROOT_RECORDING:
      // Pebble's system Dictation UI owns the whole interaction while it is
      // active. Touch must never dismiss it through the watch app underneath.
      return WRIST_TOUCH_BACK_IGNORE;
    case WRIST_TOUCH_PAGE_ROOT_BUSY:
      return WRIST_TOUCH_BACK_REJECT_BUSY;
    default:
      return WRIST_TOUCH_BACK_IGNORE;
  }
}

bool wrist_touch_variable_row_at(int16_t content_y, uint16_t row_count,
                                 int compact_row, int16_t compact_height,
                                 int16_t regular_height, uint16_t *row) {
  if (!row || content_y < 0 || compact_height <= 0 ||
      regular_height <= 0) return false;
  int16_t y = 0;
  for (uint16_t candidate = 0; candidate < row_count; candidate++) {
    int16_t height =
      candidate == compact_row ? compact_height : regular_height;
    if (content_y >= y && content_y < y + height) {
      *row = candidate;
      return true;
    }
    y = (int16_t)(y + height);
  }
  return false;
}

bool wrist_touch_two_section_row_at(
  int16_t content_y,
  int16_t first_header_height, uint16_t first_rows,
  int16_t first_row_height,
  int16_t second_header_height, uint16_t second_rows,
  int16_t second_row_height,
  uint16_t *section, uint16_t *row) {
  if (!section || !row || content_y < 0 ||
      first_header_height < 0 || second_header_height < 0 ||
      first_row_height <= 0 || second_row_height <= 0) return false;

  if (content_y < first_header_height) return false;
  content_y = (int16_t)(content_y - first_header_height);
  int32_t first_height = (int32_t)first_rows * first_row_height;
  if (content_y < first_height) {
    *section = 0;
    *row = (uint16_t)(content_y / first_row_height);
    return true;
  }
  content_y = (int16_t)(content_y - first_height);
  if (content_y < second_header_height) return false;
  content_y = (int16_t)(content_y - second_header_height);
  int32_t second_height = (int32_t)second_rows * second_row_height;
  if (content_y < second_height) {
    *section = 1;
    *row = (uint16_t)(content_y / second_row_height);
    return true;
  }
  return false;
}
