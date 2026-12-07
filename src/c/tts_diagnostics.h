#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define TTS_DIAG_KEY 19
#define TTS_DIAG_MAGIC 0x54445331u
#define TTS_DIAG_EVENTS 6
enum { TD_PLAYING=1, TD_LOADING=2, TD_PAUSED=4, TD_SPEAKER=8,
       TD_ALL_SENT=16, TD_PUMP_ARMED=32, TD_STARTED=64, TD_CONNECTED=128 };
enum { TD_START=1, TD_TOUCH, TD_RX_GAP, TD_PUMP_GAP, TD_WRITE_GAP,
       TD_SLOW_DRAW, TD_LOW_HEAP, TD_RECOVER, TD_STOP,
       TD_COMPLETE=20, TD_USER, TD_NAVIGATION, TD_WATCHDOG,
       TD_PHONE_ERROR, TD_REQUEST_FAILED, TD_SPEAKER_FAILED,
       TD_BUFFER_ERROR, TD_CLOSE_TIMEOUT, TD_APP_EXIT, TD_RESTART, TD_OTHER };
typedef struct {
  uint32_t rx, played;
  uint16_t ring, pending;
  uint8_t flags;
} TtsDiagSnapshot;
typedef void (*TtsDiagSnapshotFn)(TtsDiagSnapshot *snapshot);
typedef struct {
  uint32_t at, rx_age, pump_age, write_age;
  uint16_t ring, pending, heap;
  uint8_t event, flags;
} TtsDiagEvent;
// Fixed wire layout; zero-initialized padding; never contains user content.
typedef struct {
  uint32_t magic, epoch, start_tick, elapsed, rx, played, min_heap;
  uint32_t max_rx_gap, max_pump_gap, max_write_gap, max_draw, max_store;
  uint32_t first_touch, event_seq, revision;
  uint16_t min_ring, touches;
  uint8_t stop_reason, reserved[3];
  TtsDiagEvent events[TTS_DIAG_EVENTS];
} TtsDiagReport;
void tts_diag_init(TtsDiagSnapshotFn snapshot);
void tts_diag_begin(void);
void tts_diag_finish(uint8_t reason);
void tts_diag_rx(void);
void tts_diag_pump(void);
void tts_diag_pump_armed(void);
void tts_diag_write(uint32_t accepted);
uint32_t tts_diag_draw_begin(void);
void tts_diag_draw_end(uint32_t started);
void tts_diag_touch(void);
// Returns a small numeric-only report at most every five seconds. force is
// used for terminal cancellation; normal audio flow/rates are never changed.
const TtsDiagReport *tts_diag_export(bool force);
void tts_diag_export_queued(void);
