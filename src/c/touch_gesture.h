#ifndef WRIST_AI_TOUCH_GESTURE_H
#define WRIST_AI_TOUCH_GESTURE_H

#include <stdbool.h>
#include <stdint.h>
#include "inertia.h"

typedef enum {
  WRIST_TOUCH_AXIS_NONE = 0,
  WRIST_TOUCH_AXIS_HORIZONTAL,
  WRIST_TOUCH_AXIS_VERTICAL
} WristTouchAxis;

typedef enum {
  WRIST_TOUCH_NONE = 0,
  WRIST_TOUCH_TAP,
  WRIST_TOUCH_BACK,
  WRIST_TOUCH_HOME_MENU,
  WRIST_TOUCH_HOME_NOTES
} WristTouchAction;

typedef struct {
  bool active;
  int16_t start_x;
  int16_t start_y;
  int16_t last_x;
  int16_t last_y;
  int16_t previous_y;
  uint32_t start_ms;
  uint32_t last_ms;
  uint32_t previous_ms;
  int16_t max_abs_dx;
  int16_t max_abs_dy;
  WristTouchAxis axis;
  Inertia sampled_velocity;
} WristTouchGesture;

void wrist_touch_begin(WristTouchGesture *gesture, int16_t x, int16_t y,
                       uint32_t now_ms);
void wrist_touch_update(WristTouchGesture *gesture, int16_t x, int16_t y,
                        uint32_t now_ms);
WristTouchAction wrist_touch_finish(WristTouchGesture *gesture,
                                    int16_t x, int16_t y,
                                    uint32_t now_ms,
                                    int16_t screen_width,
                                    int16_t screen_height,
                                    bool is_home);
int16_t wrist_touch_velocity_y(const WristTouchGesture *gesture);
WristTouchAction wrist_touch_finish_vertical_home(WristTouchGesture *gesture,
  int16_t x, int16_t y, uint32_t now_ms, int16_t width, int16_t height);
bool wrist_touch_is_double_tap(uint32_t previous_tap_ms,
                               uint32_t current_tap_ms);
bool wrist_touch_is_sheet_return(const WristTouchGesture *gesture,
  int16_t y, uint32_t now_ms, int16_t height, bool swipe_down);
bool wrist_touch_is_card_return(const WristTouchGesture *gesture,
                                int16_t x, uint32_t now_ms,
                                int16_t screen_width,
                                bool swipe_right);
bool wrist_touch_is_response_history_pull(const WristTouchGesture *gesture,
                                          int16_t x, int16_t y,
                                          uint32_t now_ms,
                                          int16_t screen_height,
                                          bool previous);

#endif
