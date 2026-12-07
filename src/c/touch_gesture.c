#include "touch_gesture.h"

#define TOUCH_TAP_SLOP_PX 10
#define TOUCH_TAP_MAX_MS 250
#define TOUCH_AXIS_LOCK_PX 8
#define TOUCH_AXIS_RATIO_PERCENT 135
#define TOUCH_SWIPE_MAX_MS 700
#define TOUCH_DOUBLE_TAP_MAX_MS 350

static int16_t abs16(int16_t value) {
  return value < 0 ? (int16_t)-value : value;
}

static int16_t min16(int16_t a, int16_t b) {
  return a < b ? a : b;
}

void wrist_touch_begin(WristTouchGesture *gesture, int16_t x, int16_t y,
                       uint32_t now_ms) {
  if (!gesture) return;
  gesture->active = true;
  gesture->start_x = x;
  gesture->start_y = y;
  gesture->last_x = x;
  gesture->last_y = y;
  gesture->previous_y = y;
  gesture->start_ms = now_ms;
  gesture->last_ms = now_ms;
  gesture->previous_ms = now_ms;
  gesture->max_abs_dx = 0;
  gesture->max_abs_dy = 0;
  gesture->axis = WRIST_TOUCH_AXIS_NONE;
  inertia_reset(&gesture->sampled_velocity);
}

void wrist_touch_update(WristTouchGesture *gesture, int16_t x, int16_t y,
                        uint32_t now_ms) {
  if (!gesture || !gesture->active) return;
  int16_t dx = (int16_t)(x - gesture->start_x);
  int16_t dy = (int16_t)(y - gesture->start_y);
  int16_t abs_dx = abs16(dx);
  int16_t abs_dy = abs16(dy);
  if (abs_dx > gesture->max_abs_dx) gesture->max_abs_dx = abs_dx;
  if (abs_dy > gesture->max_abs_dy) gesture->max_abs_dy = abs_dy;

  if (gesture->axis == WRIST_TOUCH_AXIS_NONE &&
      (abs_dx >= TOUCH_AXIS_LOCK_PX || abs_dy >= TOUCH_AXIS_LOCK_PX)) {
    if ((int32_t)abs_dx * 100 >=
        (int32_t)abs_dy * TOUCH_AXIS_RATIO_PERCENT) {
      gesture->axis = WRIST_TOUCH_AXIS_HORIZONTAL;
    } else if ((int32_t)abs_dy * 100 >=
               (int32_t)abs_dx * TOUCH_AXIS_RATIO_PERCENT) {
      gesture->axis = WRIST_TOUCH_AXIS_VERTICAL;
    }
  }

  inertia_sample(&gesture->sampled_velocity, y - gesture->last_y,
                 now_ms - gesture->last_ms);
  gesture->previous_y = gesture->last_y;
  gesture->previous_ms = gesture->last_ms;
  gesture->last_x = x;
  gesture->last_y = y;
  gesture->last_ms = now_ms;
}

WristTouchAction wrist_touch_finish(WristTouchGesture *gesture,
                                    int16_t x, int16_t y,
                                    uint32_t now_ms,
                                    int16_t screen_width,
                                    int16_t screen_height,
                                    bool is_home) {
  if (!gesture || !gesture->active ||
      screen_width <= 0 || screen_height <= 0) {
    return WRIST_TOUCH_NONE;
  }
  wrist_touch_update(gesture, x, y, now_ms);
  gesture->active = false;

  uint32_t duration = now_ms - gesture->start_ms;
  int16_t dx = (int16_t)(x - gesture->start_x);
  int16_t horizontal_distance = (int16_t)(screen_width * 30 / 100);
  int16_t back_edge = min16((int16_t)(screen_width * 12 / 100), 24);

  if (duration <= TOUCH_TAP_MAX_MS &&
      gesture->max_abs_dx <= TOUCH_TAP_SLOP_PX &&
      gesture->max_abs_dy <= TOUCH_TAP_SLOP_PX) {
    return WRIST_TOUCH_TAP;
  }
  if (duration > TOUCH_SWIPE_MAX_MS) return WRIST_TOUCH_NONE;

  if (is_home && gesture->axis == WRIST_TOUCH_AXIS_HORIZONTAL) {
    if (dx <= -horizontal_distance) return WRIST_TOUCH_HOME_MENU;
    if (dx >= horizontal_distance) return WRIST_TOUCH_HOME_NOTES;
  }
  if (!is_home && gesture->axis == WRIST_TOUCH_AXIS_HORIZONTAL &&
      gesture->start_x <= back_edge &&
      dx >= horizontal_distance) {
    return WRIST_TOUCH_BACK;
  }
  return WRIST_TOUCH_NONE;
}

WristTouchAction wrist_touch_finish_vertical_home(WristTouchGesture *gesture,
  int16_t x, int16_t y, uint32_t now_ms, int16_t width, int16_t height) {
  if (!gesture || !gesture->active) return WRIST_TOUCH_NONE;
  WristTouchAction action = wrist_touch_finish(gesture, x, y, now_ms,
                                               width, height, false);
  if (action == WRIST_TOUCH_TAP) return action;
  if (width <= 0 || height <= 0 || now_ms - gesture->start_ms > TOUCH_SWIPE_MAX_MS ||
      gesture->axis != WRIST_TOUCH_AXIS_VERTICAL) return WRIST_TOUCH_NONE;
  int16_t dy = y - gesture->start_y;
  int16_t distance = height / 4;
  if (dy >= distance) return WRIST_TOUCH_HOME_NOTES;
  if (dy <= -distance) return WRIST_TOUCH_HOME_MENU;
  return WRIST_TOUCH_NONE;
}

int16_t wrist_touch_velocity_y(const WristTouchGesture *gesture) {
  return gesture ? (int16_t)gesture->sampled_velocity.velocity : 0;
}

bool wrist_touch_is_double_tap(uint32_t previous_tap_ms,
                               uint32_t current_tap_ms) {
  return previous_tap_ms != 0 &&
    current_tap_ms - previous_tap_ms <= TOUCH_DOUBLE_TAP_MAX_MS;
}

bool wrist_touch_is_sheet_return(const WristTouchGesture *gesture,
  int16_t y, uint32_t now_ms, int16_t height, bool swipe_down) {
  if (!gesture || !gesture->active || height <= 0 ||
      gesture->axis != WRIST_TOUCH_AXIS_VERTICAL ||
      now_ms - gesture->start_ms > TOUCH_SWIPE_MAX_MS) return false;
  int distance = height / 4;
  int delta = y - gesture->start_y;
  return swipe_down ? delta >= distance : delta <= -distance;
}

bool wrist_touch_is_card_return(const WristTouchGesture *gesture,
                                int16_t x, uint32_t now_ms,
                                int16_t screen_width,
                                bool swipe_right) {
  if (!gesture || !gesture->active || screen_width <= 0 ||
      gesture->axis != WRIST_TOUCH_AXIS_HORIZONTAL ||
      now_ms - gesture->start_ms > TOUCH_SWIPE_MAX_MS) {
    return false;
  }
  int16_t dx = (int16_t)(x - gesture->start_x);
  int16_t distance = (int16_t)(screen_width * 30 / 100);
  return swipe_right ? dx >= distance : dx <= -distance;
}

// A transcript turn is reached only by deliberately pulling beyond an already
// exhausted reply boundary. Keeping this separate from generic vertical
// scrolling prevents an ordinary long-response read from changing turns.
bool wrist_touch_is_response_history_pull(const WristTouchGesture *gesture,
                                          int16_t x, int16_t y,
                                          uint32_t now_ms,
                                          int16_t screen_height,
                                          bool previous) {
  if (!gesture || !gesture->active || screen_height <= 0 ||
      gesture->axis != WRIST_TOUCH_AXIS_VERTICAL ||
      now_ms - gesture->start_ms > TOUCH_SWIPE_MAX_MS) {
    return false;
  }
  int16_t dy = (int16_t)(y - gesture->start_y);
  int16_t distance = (int16_t)(screen_height * 28 / 100);
  int16_t edge_band = (int16_t)(screen_height / 3);
  (void)x;
  if (previous) {
    return gesture->start_y <= edge_band && dy >= distance;
  }
  return gesture->start_y >= screen_height - edge_band && dy <= -distance;
}
