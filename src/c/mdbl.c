// ═══════════════════════════════════════════════════════════════════════════════
// Wrist AI — 手表端 C 代码
//
// 架构概览：
//   单文件实现，包含主界面、对话列表菜单、模型选择菜单、
//   动画系统、AppMessage 通讯、状态机管理。
//
// 状态机流转：
//   IDLE_NO_KEY → (收到 API Key) → IDLE_READY
//   IDLE_READY  → (按 SELECT)    → 语音输入 → SENDING → THINKING → SHRINKING → RESPONSE
//   RESPONSE    → (按 SELECT)    → EXPANDING → IDLE_READY (继续追问)
//   任何状态    → (长按 SELECT) → 新建对话 → IDLE_READY
//
// 内存：列表按实际条数分配；Emery 字宽缓存按正文长度分配。
// 音频缓冲按需申请，终止朗读后释放。编译器报告不等于运行时空闲堆，
// 还需计入窗口、AppMessage、音频及分配器开销，不能用静态数组之和估算。
// ═══════════════════════════════════════════════════════════════════════════════
#include <pebble.h>
#include "text_layout.h"
#include "tts_diagnostics.h"
#include "touch_gesture.h"
#include "touch_navigation.h"

// ── 状态机 ───────────────────────────────────────────────────────────────────
typedef enum {
  STATE_IDLE_NO_KEY,   // 未配置 API Key，圆圈灰色，提示用户去设置
  STATE_IDLE_READY,    // 已就绪，显示 Wi logo + 当前对话标题
  STATE_RECORDING,     // 语音输入中（3点跳动动画）
  STATE_REVIEW,        // 显示识别结果：SELECT 发送，DOWN 重录，BACK 取消
  STATE_SENDING,       // 正在发送问题到手机（箭头动画）
  STATE_THINKING,      // 等待 AI 回复（呼吸圆 + 旋转小点）
  STATE_SHRINKING,     // 大圆缩小动画（过渡到回复显示）
  STATE_EXPANDING,     // 小圆放大动画（从回复回到大圆继续追问）
  STATE_RESPONSE       // 显示 AI 回复文本（可滚动）
} AppState;

static AppState s_state = STATE_IDLE_NO_KEY;

// ── 配色方案 ──────────────────────────────────────────────────────────────────
#define C_TEXT_LIGHT  GColorBlack       // 白底上的文字
static GColor s_paper_accent;
#define C_ACCENT      PBL_IF_COLOR_ELSE(s_paper_accent, GColorBlack)
#define C_SHADOW      GColorDarkGray    // logo 阴影色

// 菜单窗口仍使用白底
#define C_BG          GColorWhite
#define C_DOT_ON      C_ACCENT
#define C_DOT_OFF     GColorLightGray
// Color watches reuse the random Home theme. Monochrome watches use black so
// the forced white selection text always keeps maximum contrast.
#define C_MENU_HIGHLIGHT C_ACCENT
#define THEME_HEADER_HEIGHT PBL_IF_ROUND_ELSE(40, 28)
#define WRIST_AI_TEST_BUILD ""

// ── 背景 ─────────────────────────────────────────────────────────────────────
// 每次启动随机纯色底 + 5 层色彩条纹（回复页/菜单页顶部装饰用）
#define WAVE_LAYERS 5
static GColor s_wave_colors[WAVE_LAYERS];
static GColor s_bg_color;

// 主状态页背景：只使用能与白色 Wi Logo 保持清晰对比的饱和颜色。
// 保留原本最搭配 Logo 的橙色和紫色；蓝色/红色选用更深的色阶。
// 注意：回答页和菜单页不使用这组背景色，保持原有白底设计。
#define FILL_PALETTE_SIZE 7
static int s_theme_color = -1;  // -1=random, otherwise s_fill_palette index
static const GColor s_fill_palette[] = {
  { .argb = GColorSunsetOrangeARGB8 },
  { .argb = GColorVividVioletARGB8 },
  { .argb = GColorLavenderIndigoARGB8 },
  { .argb = GColorCobaltBlueARGB8 },
  { .argb = GColorOxfordBlueARGB8 },
  { .argb = GColorDarkCandyAppleRedARGB8 },
  { .argb = GColorDarkGrayARGB8 },
};
static int s_paper_random_theme;
static bool s_paper_receiving;
static bool s_paper_request_failed;
static bool s_paper_can_review_question;
static Window *s_paper_notice_window;
static MenuLayer *s_paper_notice_menu;
static Layer *s_paper_notice_layer;
static int s_paper_notice_kind; // 1=delete, 2=request, 3=voice, 4=sync
static char s_paper_notice_text[96];
static char s_paper_notice_note_id[48];
static char s_paper_read_note_id[48];
static char s_paper_selected_note_id[48];
static AppTimer *s_paper_notice_timer;
static AppTimer *s_paper_notice_action_timer;
static int s_paper_notice_selected_row;

// 回答页顶部彩条继续使用原来的完整柔和彩色调色板。
static const GColor s_stripe_palette[] = {
  { .argb = GColorSunsetOrangeARGB8 },
  { .argb = GColorMelonARGB8 },
  { .argb = GColorRajahARGB8 },
  { .argb = GColorIcterineARGB8 },
  { .argb = GColorMintGreenARGB8 },
  { .argb = GColorCelesteARGB8 },
  { .argb = GColorPictonBlueARGB8 },
  { .argb = GColorVividVioletARGB8 },
  { .argb = GColorLavenderIndigoARGB8 },
  { .argb = GColorBabyBlueEyesARGB8 },
  { .argb = GColorInchwormARGB8 },
  { .argb = GColorSpringBudARGB8 },
};
#define STRIPE_PALETTE_SIZE 12

// ── 布局常量 ─────────────────────────────────────────────────────────────────
#define CIRCLE_R_SMALL  14
#define CIRCLE_Y_SMALL  PBL_IF_ROUND_ELSE(28, 20)
#define READING_SIDE_INSET 10
#define TOUCH_EDGE_BACK_TAP 12
#define SIDE_TRANSITION_MS 260
#define SIDE_PARALLAX_DIVISOR 1
#define REVIEW_BUTTON_HEIGHT       40
#define REVIEW_BUTTON_BOTTOM_INSET 8
#define REVIEW_BUTTON_SIDE_INSET   6
#define REVIEW_BUTTON_GAP          4
#define REVIEW_BUTTON_Y \
  (s_height - REVIEW_BUTTON_BOTTOM_INSET - \
   REVIEW_BUTTON_HEIGHT)
#define REVIEW_BUTTON_HIT_TOP    (REVIEW_BUTTON_Y - 2)
#define REVIEW_BUTTON_HIT_BOTTOM (REVIEW_BUTTON_Y + REVIEW_BUTTON_HEIGHT + 2)
#define REVIEW_SCROLL_RESERVE \
  (REVIEW_BUTTON_HEIGHT + REVIEW_BUTTON_BOTTOM_INSET + 4)

// Emery / Flint 扬声器平台在回复标题下显示 TTS 操作提示。
#if defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_FLINT)
  #define TTS_HINT_OFFSET   20   // 提示下方额外留 6px，避免与正文粘连
#else
  #define TTS_HINT_OFFSET   0
#endif

// 动态布局（从屏幕尺寸计算）
static int s_circle_r_big;
static int s_circle_y_big;
static int s_subtitle_y;

// ── 动画 ─────────────────────────────────────────────────────────────────────
static int s_anim_frame = 0;
static AppTimer *s_anim_timer = NULL;

static int s_circle_x;       // 当前中心X
static int s_circle_r;       // 当前半径（动画中）
static int s_circle_y;       // 当前中心Y
static int s_circle_target_x;// 收缩动画的目标 X
static int s_morph_step;     // 缩放动画步数
// EXPANDING is shared by "continue talking" and "Back to Home". Only the
// former may start Dictation when the transition finishes.
static bool s_expand_starts_dictation;
#define MORPH_TOTAL 18       // 动画总帧数

static int s_arc_angle = 0;          // thinking 旋转弧线角度
static int s_logo_morph = 0;         // Wi→圆 变形进度 (0=Wi logo, 16=完整圆环)
#define LOGO_MORPH_TOTAL 16
static int s_heartbeat = 0;          // 脉冲偏移 (±px)
static int s_home_grip_float = 0;
static int s_home_pull = 0;
static int s_paper_headline = -1;

// 偶发脉冲动效（代替持续心跳）
static AppTimer *s_pulse_timer = NULL;
static int s_pulse_frame = 0;
#define PULSE_INTERVAL_MS 4000       // 静止 4 秒后触发一次脉冲
#define PULSE_FIRST_MS    1500       // 首次脉冲更快（1.5 秒后）

static bool s_user_scrolled = false;  // 用户手动滚动过则停止自动滚动到顶部

static AppTimer *s_thinking_timeout = NULL;
#define THINKING_TIMEOUT_MS 90000    // THINKING 状态超时 90 秒（从 SENDING 开始算）


// ── UI 元素 ──────────────────────────────────────────────────────────────────
static Window      *s_window;
static Layer       *s_canvas_layer;
static ScrollLayer *s_scroll_layer;
static TextLayer   *s_reply_layer;
static TextLayer   *s_question_display_layer;  // 回复区顶部的问题
#if defined(PBL_PLATFORM_EMERY)
// Pebble Reader's cached continuous layout replaces byte-sliced TextLayers.
#define RESPONSE_SEGMENT_BOTTOM_PAD 22 // single-layer non-touch fallback only
static Layer *s_reply_layout_layer;
// Reader width table: allocate only the current reply's UTF-8 byte length + 1.
// Release outside the response state; continuous layout itself is unchanged.
static uint8_t *s_reply_glyph_widths;
static size_t s_reply_glyph_capacity;
#else
#define RESPONSE_SEGMENT_BOTTOM_PAD 0
#endif
#if PBL_API_EXISTS(touch_service_subscribe)
static Layer       *s_menu_stage_layer;
static Layer       *s_menu_content_layer;
#endif
#if defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_FLINT)
static Layer       *s_tts_control_layer;
#endif

#if PBL_API_EXISTS(touch_service_subscribe)
typedef enum {
  TOUCH_DEFER_NONE = 0,
  TOUCH_DEFER_MENU,
  TOUCH_DEFER_SETTINGS,
  TOUCH_DEFER_CONTROLS,
  TOUCH_DEFER_MODEL,
  TOUCH_DEFER_NOTES,
  TOUCH_DEFER_ARCHIVE,
  TOUCH_DEFER_NOTE_ACTION,
  TOUCH_DEFER_VOLUME,
  TOUCH_DEFER_PAPER_NOTICE
} TouchDeferredKind;

static WristTouchGesture s_touch_gesture;
static ScrollLayer *s_touch_scroll_target;
static GPoint s_touch_scroll_start_offset;
static AppTimer *s_touch_inertia_timer;
static AppTimer *s_touch_action_timer;
static AppTimer *s_touch_press_timer;
static int16_t s_touch_inertia_velocity;
static Inertia s_touch_inertia_motion;
static uint16_t s_touch_inertia_elapsed;
static TouchDeferredKind s_touch_deferred_kind;
static MenuIndex s_touch_deferred_index;
static uint32_t s_last_logo_tap_ms;
static int16_t s_last_content_tap_x;
static int16_t s_last_content_tap_y;
static bool s_touch_enabled;
static bool s_touch_pressed_review_left;
static bool s_touch_pressed_review_right;
static bool s_touch_pressed_tts;
static int s_touch_hint_launches;
static MenuLayer *s_touch_pressed_menu;
static MenuIndex s_touch_previous_menu_index;
static bool s_touch_menu_press_active;
static TouchDeferredKind s_touch_pressed_kind;
static MenuIndex s_touch_pressed_index;
// Long reply redraws can starve the 100ms speaker pump. While TTS owns the
// speaker, frame-limit visual tracking and apply the exact offset on liftoff.
static bool s_touch_defer_scroll_until_liftoff;
#endif

// ── Dictation ────────────────────────────────────────────────────────────────
static DictationSession *s_dictation_session;
static AppTimer *s_auto_dictation_timer = NULL;
static bool s_auto_dictation_attempted = false;
static bool s_auto_dictation_synced = false;
static AppTimer *s_dictation_retry_timer = NULL;
static bool s_dictation_interrupt_retry_used = false;
static char *s_pending_question = NULL;
static AppLaunchReason s_launch_reason = APP_LAUNCH_USER;
static uint32_t s_launch_args = 0;
static bool s_force_launch_dictation = false;
// True only when Wrist AI was entered via Quick Launch or a Timeline action —
// i.e. a deliberate one-shot entry, not a plain open from the app menu. The
// Auto Dictation setting is honoured only for such entries, so opening the app
// normally from the launcher does not auto-start recording.
static bool s_quick_launch_entry = false;
static char s_launch_context[48];
static AppTimer *s_activity_launch_timer;
static bool s_activity_launch_sent;
static uint8_t s_activity_launch_attempts;

// ── 对话列表（从手机接收）──────────────────────────────────────────────────────
#define MAX_WATCH_CHATS 20   // Record payload: actual rows × 56 bytes, at most 1120.
#define CHAT_ID_LEN     20   // JS 生成的 ID 长度约 13 字符，留充走余量
#define CHAT_TITLE_LEN  36

typedef struct {
  char id[CHAT_ID_LEN];
  char title[CHAT_TITLE_LEN];
} WatchChatEntry;

static WatchChatEntry *s_chat_entries;
static int s_chat_count = 0;
static int s_active_chat_index = -1;

// 模型列表（从手机接收）
#define MAX_MODELS 5
#define MODEL_NAME_LEN 48
#define R_BUF_SIZE 1850
#define Q_DISPLAY_SIZE 128

#if defined(PBL_PLATFORM_EMERY)
// One lifetime allocation, before all callbacks. Full capacities retained;
// these text buffers must not occupy the 16-bit virtual image's static area.
typedef struct {
  char reply[R_BUF_SIZE];
  char models[MAX_MODELS][MODEL_NAME_LEN];
  char model[MODEL_NAME_LEN];
  char question[Q_DISPLAY_SIZE];
} AppTextStorage;
static AppTextStorage *s_text_storage;
#define s_model_names (s_text_storage->models)
#define s_current_model_display (s_text_storage->model)
#else
static char s_model_names[MAX_MODELS][MODEL_NAME_LEN];
static char s_current_model_display[MODEL_NAME_LEN];
#endif
static int s_model_count = 0;
static int s_current_model_index = 0;

// 对话列表窗口
static Window    *s_list_window;
static MenuLayer *s_menu_layer;

// Wrist AI settings hub
static Window    *s_settings_window;
static MenuLayer *s_settings_menu_layer;
static Layer     *s_settings_bar_layer;

// Controls reference window
static Window    *s_controls_window;
static MenuLayer *s_controls_menu_layer;
static Layer     *s_controls_bar_layer;
static int s_controls_visible = 1;

// 模型选择窗口
static Window    *s_model_window;
static MenuLayer *s_model_menu_layer;
static Layer     *s_model_bar_layer;

#define MAX_WATCH_NOTES 30
#define NOTE_ID_LEN 24
#define NOTE_TITLE_LEN 36
#define NOTE_DUE_LEN 28
typedef struct {
  char id[NOTE_ID_LEN];
  char title[NOTE_TITLE_LEN];
  char due[NOTE_DUE_LEN];
  char preview[65];
  bool done;
  bool todo;
  bool event;
} WatchNoteEntry;
static WatchNoteEntry *s_note_entries;
static int s_note_count;
static int s_note_active_count;
static int s_selected_note_index = -1;
static bool s_notes_list_dirty;
static bool s_archive_list_dirty;
static bool s_note_actions_visible;
static Window *s_notes_window;
static MenuLayer *s_notes_menu_layer;
static Layer *s_notes_bar_layer;
static Layer *s_notes_content_layer;
static PropertyAnimation *s_notes_entry_animation;
static Layer *s_notes_backdrop_layer;
static bool s_notes_enter_from_left;
#if PBL_API_EXISTS(touch_service_subscribe)
static PropertyAnimation *s_menu_entry_animation;
static PropertyAnimation *s_side_exit_animation;
static AppTimer *s_home_navigation_timer;
static bool s_touch_side_return;
static int s_side_grip_pull;
static Layer *s_menu_return_layer;
static Layer *s_notes_return_layer;
#endif
static Window *s_archive_window;
static MenuLayer *s_archive_menu_layer;
static Layer *s_archive_bar_layer;
static Window *s_note_actions_window;
static MenuLayer *s_note_actions_menu_layer;
static Layer *s_note_actions_bar_layer;
static char s_paper_reading_title[81];

#define MAX_NOTE_WAKEUPS 7
#define PERSIST_NOTE_WAKEUP_BASE 100
#define PERSIST_SYNC_WAKEUP_ID 108
#define SYNC_WAKEUP_COOKIE 0x5753594E
typedef struct {
  int32_t code;
  WakeupId wakeup_id;
  char note_id[NOTE_ID_LEN];
  char title[NOTE_TITLE_LEN];
} NoteWakeupSlot;
static NoteWakeupSlot *s_note_wakeups;
static char s_wakeup_note_title[NOTE_TITLE_LEN];
static bool s_wakeup_note_active;
static WakeupId s_sync_wakeup_id = -1;
static bool s_sync_wakeup_launch;
static char s_sync_status[24];
static bool s_startup_message_guard = true;
static AppTimer *s_sync_wakeup_timer;
static long s_pending_sync_wakeup_timestamp;
static AppTimer *s_foreground_sync_timer;
#define FOREGROUND_SYNC_INTERVAL_MS (5 * 60 * 1000)
#define FOREGROUND_SYNC_RETRY_MS     (30 * 1000)

// TTS 音量选择窗口（Emery / Flint）
#if defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_FLINT)
static Window    *s_volume_window;
static Layer     *s_volume_layer;
#endif

// ── 持久存储 key ─────────────────────────────────────────────────────────────
#define PERSIST_KEY_READY            1
#define PERSIST_KEY_FONT_SIZE        2  // 字号: 0=Normal, 1=Large, 2=Extra Large
#define PERSIST_KEY_FONT_BOLD        3  // 加粗: 0=否, 1=是
#define PERSIST_KEY_DISABLE_SURPRISE 4  // 禁用彩蛋: 0=启用, 1=禁用
#define PERSIST_KEY_TTS_VOLUME       5  // TTS 音量: 10-100
#define PERSIST_KEY_HEALTH_ENABLED   6  // 健康数据开关: 0=关闭, 1=开启
#define PERSIST_KEY_WEB_SEARCH       8  // 联网搜索: 0=关闭, 1=开启
#define PERSIST_KEY_AUTO_DICTATION  10  // 启动时自动录音: 0=关闭, 1=开启
#define PERSIST_KEY_HEALTH_DAYS     11  // 健康历史范围: 1/3/7 天
#define PERSIST_KEY_HEALTH_SLEEP    12  // 睡眠数据: 0=关闭, 1=开启
#define PERSIST_KEY_DUO_TTS         13  // Flint TTS 实验开关，默认关闭
#define PERSIST_KEY_THEME_COLOR     14  // -1=random, 0..6=fixed Home/menu theme
#define PERSIST_KEY_NOTE_COMMAND    15  // 待同步的幂等 Note 操作
#define PERSIST_KEY_CONTROLS_VISIBLE 16 // UP 菜单中的新手 Controls 教程
#define PERSIST_KEY_TOUCH_HINT_COUNT 17 // 触控首页提示已展示的启动次数
#define PERSIST_KEY_PAPER_THEME_PENDING 18
// 注意：key 7 (曾为 AUTO_TTS) 和 key 9 (曾为 HAS_TTS_KEY) 已废弃，不复用以免旧值干扰。

// ── 字体设置 ──────────────────────────────────────────────────────────────────
static int s_font_size = 0;       // 0=Normal, 1=Large, 2=Extra Large
static int s_font_bold = 0;       // 0=不加粗, 1=加粗
static int s_disable_surprise = 0; // 0=启用彩蛋, 1=禁用彩蛋
static int s_health_enabled = 0;  // 0=不发健康数据, 1=发健康数据
static int s_web_search = 1;      // 0=不联网搜索, 1=联网搜索（默认开，仅 OpenRouter 生效，由 JS 端判断）
static int s_auto_dictation = 0;  // 0=关闭, 1=每次 app launch 自动启动一次录音
static int s_health_days = 7;
static int s_health_sleep = 1;
static int s_duo_tts_enabled = 0;
static AppTimer *s_note_command_timer;
static char s_pending_note_command[NOTE_ID_LEN + 16];

// ── 健康数据（随 QUESTION 一起发送）───────────────────────────────
static int32_t s_step_count = 0;
static int32_t s_active_minutes = 0;
#define HEALTH_DATA_SIZE 512
#define HEALTH_INTERVAL_SIZE 384
static char *s_health_data;

#if defined(PBL_HEALTH)
typedef struct {
  char *buffer;
  size_t buffer_size;
  int count;
} SleepIntervalContext;

static bool sleep_interval_callback(HealthActivity activity, time_t time_start,
                                    time_t time_end, void *context) {
  SleepIntervalContext *ctx = context;
  if (!ctx || ctx->count >= 24 || time_end <= time_start) return false;

  struct tm start_tm = *localtime(&time_start);
  struct tm end_tm = *localtime(&time_end);
  char start_text[17], end_text[17];
  strftime(start_text, sizeof(start_text), "%Y-%m-%dT%H:%M", &start_tm);
  strftime(end_text, sizeof(end_text), "%Y-%m-%dT%H:%M", &end_tm);

  size_t used = strlen(ctx->buffer);
  if (used >= ctx->buffer_size - 1) return false;
  int written = snprintf(ctx->buffer + used, ctx->buffer_size - used,
                         "%c|%s|%s|%ld\n",
                         activity == HealthActivityRestfulSleep ? 'D' : 'S',
                         start_text, end_text,
                         (long)((time_end - time_start + 30) / 60));
  if (written < 0 || (size_t)written >= ctx->buffer_size - used) {
    ctx->buffer[used] = '\0';
    return false;
  }
  ctx->count++;
  return true;
}
#endif

// ── TTS 语音播放（Emery / Flint 扬声器平台）────────────────────────
#if defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_FLINT)
#define TTS_DECODE_BYTES     1600   // 100ms at 16kHz input, or 200ms at 8kHz
#if defined(PBL_PLATFORM_EMERY)
  #define TTS_OUTPUT_BYTES   3200
#else
  #define TTS_OUTPUT_BYTES   1600
#endif
#define TTS_MIN_WRITE_BYTES  800    // 非流尾至少写 100ms，避免过碎写入造成断续
#define TTS_PLAYBACK_MS      100    // speaker pump 间隔；JS 发送速率需高于 pump 速率，避免抽干 ring
#if defined(PBL_PLATFORM_FLINT)
  // Pebble 2 Duo / Flint 的 app runtime RAM 上限约 30KB，不能使用 Emery 36KB ring。
  #define TTS_RING_SIZE         12288
  #define TTS_START_THRESHOLD    7500
  #define TTS_RESTART_THRESHOLD  6000
  // 留出至少 3.7KB 给已进入 AppMessage 管道的音频，避免 PAUSE 往返期间溢出。
  #define TTS_PAUSE_HIGH         8500
  #define TTS_RESUME_LOW         6500
#else
  // v1.5.0 transcript review adds code to the same 16-bit virtual-size image.
  // Use a 35KB ring and pause earlier, retaining >5KB for in-flight chunks.
  #define TTS_RING_SIZE         35840
  #define TTS_START_THRESHOLD   16000
  #define TTS_RESTART_THRESHOLD  8000
  #define TTS_PAUSE_HIGH        30500
  #define TTS_RESUME_LOW        24500
#endif
#define TTS_CLOSE_DELAY_MS   1500   // 句间延迟关闭扬声器
#define TTS_WATCHDOG_MS      60000  // TTS 看门狗：全量预编码可能等待较久，60s 无 chunk/done 才清理
#define TTS_FLOW_RETRY_MS    120    // PAUSE/RESUME outbox 忙/失败时快速重试，避免 JS 卡在暂停态
// 流控水位线（watch→JS 暂停/恢复）。
// raw PCM 8000 B/s 消费；JS 使用大包降低 iOS 后台逐包调度开销。
// 正常播放不依赖 PAUSE/RESUME 周期，反馈流控只作为接近满缓冲时的保险。
// LOW=26000（3.25s 跑道），HIGH=32000（距 ring 满约 4.75KB），防蓝牙抖动时见底或溢出。
#define TTS_VOLUME_MIN       10
#define TTS_VOLUME_MAX       100
#define TTS_VOLUME_STEP      10
#define TTS_SPEAKER_VOLUME_MAX_LEGACY 50
#define TTS_SPEAKER_VOLUME_MAX_SYSTEM 100
#define TOUCH_INERTIA_FRAME_MS 33
#define TOUCH_MENU_TAP_CONFIRM_MS 120

// Keep the large PCM ring on the heap. On Emery a static 35KB ring counts
// against the 16-bit virtual image limit even though the same RAM is available
// at runtime.
static uint8_t *s_tts_ring;
static uint32_t s_tts_head = 0;
static uint32_t s_tts_tail = 0;
static uint32_t s_tts_count = 0;
static int8_t *s_tts_pending_write_buf;
static int8_t *s_tts_out_buf;
static uint16_t s_tts_pending_write_len = 0;
static uint16_t s_tts_pending_write_offset = 0;
static bool s_tts_playing = false;       // 是否正在播放（含缓冲中）
static bool s_tts_loading = false;       // TTS 已请求、等待首个音频块期间
static bool s_tts_all_sent = false;      // JS 已发完所有数据（TTS_DONE 到达），等缓冲排空后置 playing=false
static bool s_tts_started_playback = false; // 本轮 TTS 是否已经首次开播；用于区分首次阈值和中途重启阈值
static bool s_tts_paused = false;        // 已向 JS 发出 TTS_PAUSE、等待缓冲排空到 LOW 再 RESUME
static bool s_tts_overflow_logged = false;
static bool s_speaker_open = false;
static int s_tts_volume = 100;           // 10-100
#if defined(PBL_PLATFORM_EMERY)
static bool s_tts_player_visible;
static char *s_active_chat_title;
#if PBL_API_EXISTS(touch_service_subscribe)
static bool s_tts_player_touch_active;
static GPoint s_tts_player_touch_start;
#endif
static AppTimer *s_tts_feedback_timer, *s_tts_health_timer;
static uint32_t s_tts_feedback_rx_tick, s_tts_feedback_repair_tick;
static uint8_t s_tts_feedback_flags, s_tts_feedback_attempts;
static bool s_tts_feedback_active;
#else
// This touch-focused page is Emery-only; keep the constrained Duo UI unchanged.
#define s_tts_player_visible false
#endif
static uint32_t s_tts_received_bytes;
static uint32_t s_tts_stream_id;
static uint32_t s_tts_played_bytes;
static uint16_t s_tts_short_writes;
static uint16_t s_tts_underruns;
static uint16_t s_tts_pause_count;
static uint32_t s_tts_peak_buffer;
static bool s_tts_high_quality;
static AppTimer *s_tts_playback_timer = NULL;
static AppTimer *s_tts_close_timer = NULL;
static AppTimer *s_tts_watchdog_timer = NULL;
static AppTimer *s_tts_flow_retry_timer = NULL;
static bool s_tts_flow_retry_pause = false;
static uint32_t tts_wire_u32(const Tuple *tuple) {
  if (tuple->length == 1) return tuple->value->uint8;
  if (tuple->length == 2) return tuple->value->uint16;
  return tuple->value->uint32;
}
static void tts_diag_snapshot(TtsDiagSnapshot *p) {
  p->rx=s_tts_received_bytes;p->played=s_tts_played_bytes;
  p->ring=(uint16_t)s_tts_count;
  p->pending=s_tts_pending_write_len-s_tts_pending_write_offset;
  p->flags=(s_tts_playing?TD_PLAYING:0)|(s_tts_loading?TD_LOADING:0)|
    (s_tts_paused?TD_PAUSED:0)|(s_speaker_open?TD_SPEAKER:0)|
    (s_tts_all_sent?TD_ALL_SENT:0)|(s_tts_playback_timer?TD_PUMP_ARMED:0)|
    (s_tts_started_playback?TD_STARTED:0)|
    (connection_service_peek_pebble_app_connection()?TD_CONNECTED:0);
}
#endif

#if defined(PBL_PLATFORM_EMERY)
#define s_reply_buf (s_text_storage->reply)
#define s_question_display (s_text_storage->question)
#else
static char s_reply_buf[R_BUF_SIZE];
static char s_question_display[Q_DISPLAY_SIZE];  // 回复区顶部显示的问题
#endif

#define DICTATION_BUF_SIZE 1024  // 转录 buffer（~10-15句话）

// ── 屏幕尺寸 ─────────────────────────────────────────────────────────────────
static int s_width, s_height;
static int s_response_content_h = 0;
// Offset 0 is the newest reply in the active chat. Positive offsets walk
// backwards through assistant turns; the phone remains the source of truth.
static int s_history_turn_offset = 0;
static int s_history_requested_offset = -1;
static bool s_history_request_pending = false;
// HISTORY_TURN_RESULT, USER_QUESTION and reply chunks arrive as separate
// AppMessages. Keep this marker across the whole transfer so the later
// USER_QUESTION cannot mistake a historical answer for a fresh live reply.
static bool s_history_response_incoming = false;
static AppTimer *s_history_request_timeout;
#define HISTORY_REQUEST_TIMEOUT_MS 10000

// ── 前向声明 ─────────────────────────────────────────────────────────────────
static void set_state(AppState new_state);
static void anim_tick(void *data);
static void pulse_tick(void *data);
static void schedule_pulse(void);
static bool start_dictation_if_possible(void);
static void maybe_schedule_auto_dictation(void);
static void send_pending_question(void);
static void dictation_callback(DictationSession *session,
                                DictationSessionStatus status,
                                char *transcription,
                                void *context);
static void parse_chat_list(const char *data);
static void parse_model_list(const char *data);
static void show_chat_list(void);
static void show_settings(void);
static void show_model_select(void);
static void show_notes(void);
#if PBL_API_EXISTS(touch_service_subscribe)
static void show_notes_from_left(void);
#endif
static void parse_note_list(const char *data);
static void schedule_note_wakeup(const char *data);
static void send_queued_note_command(void *data);
static void schedule_sync_wakeup(const char *data);
static void apply_sync_wakeup(void *data);
static void schedule_foreground_sync(uint32_t delay_ms);
static void clear_startup_message_guard(void *data);
static void delayed_pop_timer(void *data);
static void show_archive(void);
static void show_controls(void);
static void paper_show_notice(int kind, const char *text);
static void paper_notice_select(MenuLayer *menu, MenuIndex *idx, void *ctx);
static void paper_theme_refresh(void);
static void show_note_actions(void);
#if defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_FLINT)
static void show_volume_select(void);
static void tts_release_buffers(void);
#if defined(PBL_PLATFORM_EMERY)
static void tts_player_set_visible(bool visible);
static void tts_repair_begin(void);
static void tts_repair_cancel(void);
static void tts_repair_feedback(bool missing);
#else
#define tts_player_set_visible(visible) ((void)0)
#define tts_repair_begin() ((void)0)
#define tts_repair_cancel() ((void)0)
#define tts_repair_feedback(missing) ((void)0)
#endif
static void volume_apply(int value);
#endif
#if PBL_API_EXISTS(touch_service_subscribe)
static void touch_event_handler(const TouchEvent *event, void *context);
static void touch_cancel_motion(void);
static void touch_cancel_side_exit(void);
static void home_drag_cancel(void);
static void touch_start_side_exit(Window *window);
#endif
static GFont get_reply_font(void);
static int16_t reply_scroll_min_offset(void);
static void request_history_turn(int offset);

// ═══════════════════════════════════════════════════════════════════════════════
// 回复文本刷新
//
// 由于采用非流式 API，文本到达后直接设置到 TextLayer，
// 同时动态调整 ScrollLayer 可滚动区域大小以适应文本长度。
// ═══════════════════════════════════════════════════════════════════════════════
static int reply_scroll_top(void) {
  return THEME_HEADER_HEIGHT + 2;
}

static int paper_reply_y(void) {
  // The answer is the page: keep the question for retry/context, not as a
  // second large text block above every response.
  return 2;
}

static int response_text_width(void) {
#if PBL_API_EXISTS(touch_service_subscribe)
  if (s_touch_enabled)
    return s_width - READING_SIDE_INSET * 2;
#endif
  return s_width;
}

static GRect question_text_frame(int height) {
#if PBL_API_EXISTS(touch_service_subscribe)
  if (s_touch_enabled)
    return GRect(0, 0, response_text_width(), height);
#endif
  return GRect(10, 0, s_width - 20, height);
}

static GRect reply_text_frame(int y) {
#if PBL_API_EXISTS(touch_service_subscribe)
  if (s_touch_enabled)
    return GRect(0, y, response_text_width(), 2000);
#endif
  return GRect(8, y, s_width - 16, 2000);
}

#if defined(PBL_PLATFORM_EMERY)
static int response_line_height(void) {
  static const int heights[] = {19, 24, 30};
  return heights[s_font_size >= 0 && s_font_size <= 2 ? s_font_size : 0];
}

static void response_segments_reset(void) {
  if (s_reply_layout_layer) layer_set_hidden(s_reply_layout_layer, true);
  if (s_reply_layer) layer_set_hidden(text_layer_get_layer(s_reply_layer), false);
  free(s_reply_glyph_widths);
  s_reply_glyph_widths = NULL;
  s_reply_glyph_capacity = 0;
}

static bool response_reserve_glyphs(size_t bytes) {
  if (bytes == s_reply_glyph_capacity) return true;
  uint8_t *widths = realloc(s_reply_glyph_widths, bytes);
  if (!widths) return false;
  s_reply_glyph_widths = widths;
  s_reply_glyph_capacity = bytes;
  return true;
}

static int response_measure_glyph(const char *glyph, void *context) {
  (void)context;
  GSize size = graphics_text_layout_get_content_size(glyph, get_reply_font(),
    GRect(0, 0, 100, 100), GTextOverflowModeWordWrap, GTextAlignmentLeft);
  return size.w;
}

typedef struct {
  GContext *ctx;
  int origin, y, width;
  size_t used;
  char line[257];
} ResponsePaintLine;

static void response_flush_line(ResponsePaintLine *paint) {
  if (!paint->used) return;
  paint->line[paint->used] = 0;
  graphics_context_set_text_color(paint->ctx, C_TEXT_LIGHT);
  graphics_draw_text(paint->ctx, paint->line, get_reply_font(),
    GRect(0, paint->y - paint->origin, paint->width + 4, response_line_height() + 5),
    GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft, NULL);
  paint->used = 0;
}

static void response_paint_glyph(const char *glyph, int x, int y, int width, void *context) {
  ResponsePaintLine *paint = context;
  if (paint->used && paint->y != y) response_flush_line(paint);
  size_t bytes = strlen(glyph);
  if (paint->used + bytes >= sizeof(paint->line)) response_flush_line(paint);
  memcpy(paint->line + paint->used, glyph, bytes);
  paint->used += bytes;
  paint->y = y;
  paint->width = x + width - 10;
}

static void response_layout_draw(Layer *layer, GContext *ctx) {
  uint32_t diag_started=tts_diag_draw_begin();
  GPoint offset = scroll_layer_get_content_offset(s_scroll_layer);
  int origin = offset.y + layer_get_frame(layer).origin.y;
  int viewport = layer_get_frame(scroll_layer_get_layer(s_scroll_layer)).size.h;
  ResponsePaintLine paint = {.ctx = ctx, .origin = origin};
  text_layout_run(s_reply_buf, s_reply_glyph_widths, response_text_width() + 20,
    response_line_height(), 8, 0, origin, viewport, NULL, response_paint_glyph, &paint);
  response_flush_line(&paint);
  tts_diag_draw_end(diag_started);
}

// Same continuous UTF-8 layout engine as Pebble Reader. No byte chunks or
// independently measured TextLayers: measurement and paint use identical rows.
static int response_segments_build(const char *text, int start_y) {
  if (!s_touch_enabled || !text || !response_reserve_glyphs(strlen(text) + 1)) return -1;
  if (!s_reply_layout_layer) {
    s_reply_layout_layer = layer_create(GRect(0, start_y, response_text_width(), 1));
    if (!s_reply_layout_layer) return -1;
    layer_set_update_proc(s_reply_layout_layer, response_layout_draw);
    scroll_layer_add_child(s_scroll_layer, s_reply_layout_layer);
  }
  int height = text_layout_run(text, s_reply_glyph_widths, response_text_width() + 20,
    response_line_height(), 8, 0, 0, 0, response_measure_glyph, NULL, NULL);
  height += 5; // final glyph paint extent, once per reply rather than per chunk
  layer_set_frame(s_reply_layout_layer, GRect(0, start_y, response_text_width(), height));
  layer_set_hidden(text_layer_get_layer(s_reply_layer), true);
  layer_set_hidden(s_reply_layout_layer, false);
  layer_mark_dirty(s_reply_layout_layer);
  return height;
}
#endif

static void update_response_text(void) {
  text_layer_set_text(s_reply_layer, s_reply_buf);

  // 动态更新滚动区域跟随文字增长
  if (s_state == STATE_RESPONSE) {
    int reply_y = paper_reply_y();
    int reply_h = -1;
#if defined(PBL_PLATFORM_EMERY)
    reply_h = response_segments_build(s_reply_buf, reply_y);
#endif
    if (reply_h < 0) {
#if defined(PBL_PLATFORM_EMERY)
      response_segments_reset();
#endif
      // The single-layer fallback must grow with the measured text. The old
      // fixed 2,000px frame silently clipped long replies at Large font size,
      // which looked like whole chunks had gone missing.
      GSize text_size = text_layer_get_content_size(s_reply_layer);
      reply_h = text_size.h + RESPONSE_SEGMENT_BOTTOM_PAD;
      layer_set_frame(
        text_layer_get_layer(s_reply_layer),
        GRect(reply_text_frame(reply_y).origin.x, reply_y,
              reply_text_frame(reply_y).size.w, reply_h));
    }
    int content_h = reply_y + reply_h + 20;
#if defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_FLINT)
#if PBL_API_EXISTS(touch_service_subscribe)
    // Keep the final lines scrollable above the floating TTS control.
    // No extra tail is needed now that audio controls live in the header.
#endif
#endif
    int scroll_top = reply_scroll_top();
    int scroll_h = s_height - scroll_top - 20;
    if (content_h < scroll_h) content_h = scroll_h;
    s_response_content_h = content_h;
    scroll_layer_set_content_size(
      s_scroll_layer, GSize(response_text_width(), content_h));

    // 自动滚动到顶部，从头开始阅读（除非用户手动滚过）
    if (!s_user_scrolled) {
      scroll_layer_set_content_offset(s_scroll_layer, GPointZero, false);
    }
    if (s_canvas_layer) layer_mark_dirty(s_canvas_layer);
  }
}

static size_t utf8_safe_prefix_bytes(const char *text, size_t max_bytes) {
  size_t i = 0;
  while (text[i] != '\0' && i < max_bytes) {
    const uint8_t lead = (uint8_t)text[i];
    size_t char_bytes = 1;
    if ((lead & 0x80) == 0) char_bytes = 1;
    else if ((lead & 0xE0) == 0xC0) char_bytes = 2;
    else if ((lead & 0xF0) == 0xE0) char_bytes = 3;
    else if ((lead & 0xF8) == 0xF0) char_bytes = 4;
    if (i + char_bytes > max_bytes) break;
    i += char_bytes;
  }
  return i;
}

static void utf8_safe_append(char *dest, size_t dest_size, const char *source) {
  size_t used = strlen(dest);
  if (used >= dest_size - 1) return;
  size_t copy_bytes = utf8_safe_prefix_bytes(source, dest_size - used - 1);
  memcpy(dest + used, source, copy_bytes);
  dest[used + copy_bytes] = '\0';
}

static void utf8_safe_copy(char *dest, size_t dest_size, const char *source) {
  if (dest_size == 0) return;
  dest[0] = '\0';
  utf8_safe_append(dest, dest_size, source);
}

// ═══════════════════════════════════════════════════════════════════════════════
// 健康数据读取
//
// 读取今日步数和活跃分钟，随 QUESTION 一起发给手机端注入 System Prompt。
// PBL_HEALTH 保护：无健康 API 的平台（如 Aplite）跳过，发 -1 哨兵（JS 端不注入）。
// 有健康 API 但数据不可用（HEALTH_VALUE_UNAVAILABLE）也发 -1；合法 0 正常发。
// ═══════════════════════════════════════════════════════════════════════════════
static void read_health_data(void) {
#if defined(PBL_HEALTH)
  if (s_health_data) free(s_health_data);
  s_health_data = malloc(HEALTH_DATA_SIZE);
  if (!s_health_data) {
    s_step_count = -1;
    s_active_minutes = -1;
    return;
  }
  s_health_data[0] = '\0';
  time_t now = time(NULL);
  struct tm today_tm = *localtime(&now);
  today_tm.tm_hour = 0; today_tm.tm_min = 0; today_tm.tm_sec = 0;

  for (int offset = s_health_days - 1; offset >= 0; offset--) {
    struct tm day_tm = today_tm;
    day_tm.tm_mday -= offset;
    time_t day_start = mktime(&day_tm);
    struct tm next_tm = day_tm;
    next_tm.tm_mday += 1;
    time_t day_end = mktime(&next_tm);
    if (day_end > now) day_end = now;

#define HEALTH_SUM(metric) \
    ((health_service_metric_accessible((metric), day_start, day_end) & \
      HealthServiceAccessibilityMaskAvailable) ? \
      health_service_sum((metric), day_start, day_end) : -1)
    HealthValue steps = HEALTH_SUM(HealthMetricStepCount);
    HealthValue active_sec = HEALTH_SUM(HealthMetricActiveSeconds);
    HealthValue distance = HEALTH_SUM(HealthMetricWalkedDistanceMeters);
    HealthValue active_kcal = HEALTH_SUM(HealthMetricActiveKCalories);
    HealthValue resting_kcal = HEALTH_SUM(HealthMetricRestingKCalories);
#undef HEALTH_SUM
    HealthValue heart_avg = -1;
    if (health_service_metric_accessible(
          HealthMetricHeartRateBPM, day_start, day_end) &
        HealthServiceAccessibilityMaskAvailable) {
      heart_avg = health_service_aggregate_averaged(
          HealthMetricHeartRateBPM, day_start, day_end,
          HealthAggregationAvg, HealthServiceTimeScopeOnce);
    }

    HealthValue sleep_sec = -1, restful_sec = -1;
    if (s_health_sleep) {
      struct tm sleep_start_tm = day_tm;
      sleep_start_tm.tm_mday -= 1;
      sleep_start_tm.tm_hour = 12;
      time_t sleep_start = mktime(&sleep_start_tm);
      struct tm sleep_end_tm = day_tm;
      sleep_end_tm.tm_hour = 12;
      time_t sleep_end = mktime(&sleep_end_tm);
      if (sleep_end > now) sleep_end = now;
      if (health_service_metric_accessible(
            HealthMetricSleepSeconds, sleep_start, sleep_end) &
          HealthServiceAccessibilityMaskAvailable)
        sleep_sec = health_service_sum(HealthMetricSleepSeconds, sleep_start, sleep_end);
      if (health_service_metric_accessible(
            HealthMetricSleepRestfulSeconds, sleep_start, sleep_end) &
          HealthServiceAccessibilityMaskAvailable)
        restful_sec = health_service_sum(HealthMetricSleepRestfulSeconds, sleep_start, sleep_end);
    }

    struct tm label_tm = *localtime(&day_start);
    size_t used = strlen(s_health_data);
    if (used < HEALTH_DATA_SIZE - 1) {
      snprintf(s_health_data + used, HEALTH_DATA_SIZE - used,
               "%04d-%02d-%02d|%ld|%ld|%ld|%ld|%ld|%ld|%ld|%ld\n",
               label_tm.tm_year + 1900, label_tm.tm_mon + 1, label_tm.tm_mday,
               (long)steps, active_sec < 0 ? -1L : (long)((active_sec + 30) / 60),
               (long)distance, sleep_sec < 0 ? -1L : (long)((sleep_sec + 30) / 60),
               restful_sec < 0 ? -1L : (long)((restful_sec + 30) / 60),
               (long)active_kcal, (long)resting_kcal, (long)heart_avg);
    }
    if (offset == 0) {
      s_step_count = steps < 0 ? -1 : (int32_t)steps;
      s_active_minutes = active_sec < 0 ? -1 : (int32_t)((active_sec + 30) / 60);
    }
  }

#else
  s_step_count = -1;   // 无健康 API 的平台：哨兵值，JS 端不注入
  s_active_minutes = -1;
  if (s_health_data) s_health_data[0] = '\0';
#endif
}

static void write_sleep_intervals(DictionaryIterator *iter) {
#if defined(PBL_HEALTH)
  if (!s_health_data) return;
  if (!s_health_sleep || !iter) {
    free(s_health_data);
    s_health_data = NULL;
    return;
  }
  // Reuse the aggregate-health buffer after it has already been copied into
  // the AppMessage dictionary. This avoids another large static allocation on Emery.
  s_health_data[0] = '\0';
  time_t now = time(NULL);
  SleepIntervalContext interval_ctx = {
    .buffer = s_health_data,
    .buffer_size = HEALTH_INTERVAL_SIZE,
    .count = 0
  };
  health_service_activities_iterate(
      HealthActivitySleep | HealthActivityRestfulSleep,
      now - (time_t)s_health_days * 24 * 60 * 60, now,
      // Latest-first guarantees the most recent complete sleep survives if
      // many old deep-sleep segments fill the compact AppMessage payload.
      HealthIterationDirectionPast, sleep_interval_callback, &interval_ctx);
  if (s_health_data[0] != '\0')
    dict_write_cstring(iter, MESSAGE_KEY_HEALTH_SLEEP_INTERVALS, s_health_data);
  free(s_health_data);
  s_health_data = NULL;
#else
  (void)iter;
#endif
}

static void note_wakeup_alert(int32_t code) {
  static const uint32_t segments[] = {
    500, 180, 500, 180, 500, 180, 500, 180, 500
  };
  vibes_enqueue_custom_pattern((VibePattern){
    .durations = segments,
    .num_segments = ARRAY_LENGTH(segments),
  });
  if (s_note_wakeups) {
    for (int i = 0; i < MAX_NOTE_WAKEUPS; i++) {
      if (s_note_wakeups[i].code == code) {
        strncpy(s_wakeup_note_title, s_note_wakeups[i].title,
                sizeof(s_wakeup_note_title) - 1);
        s_wakeup_note_title[sizeof(s_wakeup_note_title) - 1] = '\0';
        s_wakeup_note_active = true;
        s_note_wakeups[i].wakeup_id = -1;
        persist_delete(PERSIST_NOTE_WAKEUP_BASE + i);
        break;
      }
    }
  }
  if (s_canvas_layer) layer_mark_dirty(s_canvas_layer);
}

static void note_wakeup_handler(WakeupId wakeup_id, int32_t cookie) {
  if (cookie == SYNC_WAKEUP_COOKIE) {
    s_sync_wakeup_id = -1;
    persist_delete(PERSIST_SYNC_WAKEUP_ID);
    DictionaryIterator *iter;
    if (app_message_outbox_begin(&iter) == APP_MSG_OK) {
      dict_write_uint8(iter, MESSAGE_KEY_SYNC_WAKEUP, 1);
      app_message_outbox_send();
    }
    return;
  }
  note_wakeup_alert(cookie);
}

// Flint's bundled newlib strtol can fault while loading its locale state.
// AppMessage control fields are bounded base-10 int32 values, so parse them
// locally and reject malformed/overflowing input instead of entering libc.
static bool parse_decimal_int32(const char *text, int32_t *result) {
  if (!text || !result) return false;
  bool negative = false;
  if (*text == '-') {
    negative = true;
    text++;
  } else if (*text == '+') {
    text++;
  }
  if (*text < '0' || *text > '9') return false;

  int64_t value = 0;
  while (*text >= '0' && *text <= '9') {
    value = value * 10 + (*text - '0');
    if ((!negative && value > INT32_MAX) ||
        (negative && value > (int64_t)INT32_MAX + 1)) return false;
    text++;
  }
  if (*text != '\0') return false;
  *result = negative ? (int32_t)-value : (int32_t)value;
  return true;
}

static void apply_sync_wakeup(void *data) {
  (void)data;
  s_sync_wakeup_timer = NULL;
  long timestamp = s_pending_sync_wakeup_timestamp;
  s_pending_sync_wakeup_timestamp = 0;

  if (s_sync_wakeup_id >= 0) {
    time_t old_time;
    if (wakeup_query(s_sync_wakeup_id, &old_time)) {
      // A repeated sync commonly asks for effectively the same wakeup. Keep
      // the existing OS object instead of cancelling and recreating it.
      long delta = (long)old_time - timestamp;
      if (timestamp > (long)time(NULL) + 30 &&
          delta > -90 && delta < 90) return;
      wakeup_cancel(s_sync_wakeup_id);
    }
  }
  s_sync_wakeup_id = -1;
  persist_delete(PERSIST_SYNC_WAKEUP_ID);
  if (timestamp <= (long)time(NULL) + 30) return;

  WakeupId id = -1;
  // A strong Note reminder may occupy the same one-minute Wakeup window.
  // Move background sync by two minutes rather than silently losing it.
  for (int attempt = 0; attempt < 5; attempt++) {
    id = wakeup_schedule((time_t)(timestamp + attempt * 120),
                         SYNC_WAKEUP_COOKIE, false);
    if (id >= 0 || id != E_RANGE) break;
  }
  if (id >= 0) {
    s_sync_wakeup_id = id;
    persist_write_int(PERSIST_SYNC_WAKEUP_ID, (int)id);
  }
}

static void schedule_sync_wakeup(const char *data) {
  if (!data) return;
  int32_t timestamp = 0;
  if (!parse_decimal_int32(data, &timestamp)) return;
  s_pending_sync_wakeup_timestamp = timestamp;
  if (s_sync_wakeup_timer) app_timer_cancel(s_sync_wakeup_timer);
  // Do not call Wakeup scheduling APIs from inside AppMessage's inbox
  // callback. On real watches this path could terminate the app immediately
  // after Todoist reported "Synced", even with an empty item list.
  s_sync_wakeup_timer = app_timer_register(750, apply_sync_wakeup, NULL);
}

static void foreground_sync_callback(void *data) {
  (void)data;
  s_foreground_sync_timer = NULL;
  if (persist_exists(PERSIST_KEY_PAPER_THEME_PENDING)) {
    DictionaryIterator *theme_iter;
    if (app_message_outbox_begin(&theme_iter) == APP_MSG_OK) {
      dict_write_int32(theme_iter, MESSAGE_KEY_THEME_COLOR, s_theme_color);
      app_message_outbox_send();
    }
    schedule_foreground_sync(5000);
    return;
  }

  bool safe_state =
    s_state == STATE_IDLE_NO_KEY || s_state == STATE_IDLE_READY ||
    s_state == STATE_RESPONSE;
#if defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_FLINT)
  safe_state = safe_state && !s_tts_playing && !s_tts_loading;
#endif
  if (!safe_state || s_startup_message_guard ||
      s_pending_note_command[0] || s_note_command_timer) {
    schedule_foreground_sync(FOREGROUND_SYNC_RETRY_MS);
    return;
  }

  DictionaryIterator *iter;
  if (app_message_outbox_begin(&iter) == APP_MSG_OK) {
    dict_write_uint8(iter, MESSAGE_KEY_SYNC_WAKEUP, 1);
    if (app_message_outbox_send() == APP_MSG_OK) {
      APP_LOG(APP_LOG_LEVEL_INFO, "Foreground Todoist sync requested");
      schedule_foreground_sync(FOREGROUND_SYNC_INTERVAL_MS);
      return;
    }
  }
  schedule_foreground_sync(FOREGROUND_SYNC_RETRY_MS);
}

static void schedule_foreground_sync(uint32_t delay_ms) {
  if (s_foreground_sync_timer) app_timer_cancel(s_foreground_sync_timer);
  s_foreground_sync_timer =
    app_timer_register(delay_ms, foreground_sync_callback, NULL);
}

static void clear_startup_message_guard(void *data) {
  (void)data;
  s_startup_message_guard = false;
  schedule_foreground_sync(FOREGROUND_SYNC_INTERVAL_MS);
}

// Report an intentional watch launch only after the phone's ready handshake.
// Reuse LAUNCH_CONTEXT without sending note/Timeline launch arguments.
static void send_activity_launch(void *data) {
  (void)data;
  s_activity_launch_timer = NULL;
  if (s_activity_launch_sent || s_activity_launch_attempts >= 4) return;
  if (s_launch_reason != APP_LAUNCH_USER &&
      s_launch_reason != APP_LAUNCH_PHONE &&
      s_launch_reason != APP_LAUNCH_QUICK_LAUNCH &&
      s_launch_reason != APP_LAUNCH_TIMELINE_ACTION) return;
  s_activity_launch_attempts++;
  DictionaryIterator *iter;
  if (app_message_outbox_begin(&iter) == APP_MSG_OK) {
    dict_write_cstring(iter, MESSAGE_KEY_LAUNCH_CONTEXT, "user");
    if (app_message_outbox_send() == APP_MSG_OK) return;
  }
  if (s_activity_launch_attempts < 4)
    s_activity_launch_timer = app_timer_register(1000, send_activity_launch, NULL);
}

static void schedule_note_wakeup(const char *data) {
  if (!data || !s_note_wakeups) return;
  if (strncmp(data, "cancel|", 7) == 0) {
    int32_t cancel_code = 0;
    if (!parse_decimal_int32(data + 7, &cancel_code)) return;
    for (int i = 0; i < MAX_NOTE_WAKEUPS; i++) {
      if (s_note_wakeups[i].code == cancel_code) {
        if (s_note_wakeups[i].wakeup_id >= 0)
          wakeup_cancel(s_note_wakeups[i].wakeup_id);
        memset(&s_note_wakeups[i], 0, sizeof(NoteWakeupSlot));
        persist_delete(PERSIST_NOTE_WAKEUP_BASE + i);
        break;
      }
    }
    return;
  }
  char copy[NOTE_ID_LEN + NOTE_TITLE_LEN + 40];
  strncpy(copy, data, sizeof(copy) - 1);
  copy[sizeof(copy) - 1] = '\0';
  char *p1 = strchr(copy, '|');
  if (!p1) return;
  *p1++ = '\0';
  char *p2 = strchr(p1, '|');
  if (!p2) return;
  *p2++ = '\0';
  char *p3 = strchr(p2, '|');
  if (!p3) return;
  *p3++ = '\0';
  int32_t code = 0;
  int32_t timestamp_value = 0;
  if (!parse_decimal_int32(copy, &code) ||
      !parse_decimal_int32(p1, &timestamp_value)) return;
  time_t timestamp = (time_t)timestamp_value;
  if (timestamp <= time(NULL) + 30) return;

  int slot = -1;
  for (int i = 0; i < MAX_NOTE_WAKEUPS; i++) {
    if (s_note_wakeups[i].code == code) {
      slot = i;
      if (s_note_wakeups[i].wakeup_id >= 0)
        wakeup_cancel(s_note_wakeups[i].wakeup_id);
      break;
    }
    time_t old_time;
    if (slot < 0 && (s_note_wakeups[i].code == 0 ||
        s_note_wakeups[i].wakeup_id < 0 ||
        !wakeup_query(s_note_wakeups[i].wakeup_id, &old_time))) {
      slot = i;
    }
  }
  if (slot < 0) return;
  WakeupId wakeup_id = wakeup_schedule(timestamp, code, true);
  if (wakeup_id < 0) return;
  NoteWakeupSlot *entry = &s_note_wakeups[slot];
  memset(entry, 0, sizeof(*entry));
  entry->code = code;
  entry->wakeup_id = wakeup_id;
  strncpy(entry->note_id, p2, sizeof(entry->note_id) - 1);
  strncpy(entry->title, p3, sizeof(entry->title) - 1);
  persist_write_data(PERSIST_NOTE_WAKEUP_BASE + slot, entry, sizeof(*entry));
}

// ═══════════════════════════════════════════════════════════════════════════════
// TTS 语音播放（Emery / Flint 扬声器平台）
//
// 手机端把 AI 回复经 Google TTS (8kHz 16-bit) → 取高 8 位转 raw 8bit PCM → 分块发来。
// 手表端：收 raw PCM → 环形缓冲 → 保持原始动态 → speaker_stream_write 播放。
// 不再使用 ADPCM 压缩：4bit ADPCM 量化噪声大（底噪）且瞬态跟随差（沙哑），
// raw 8bit PCM 8000B/s 在蓝牙带宽（23k+ B/s）和流控范围内，音质显著提升。
// ═══════════════════════════════════════════════════════════════════════════════
#if defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_FLINT)
static void tts_cancel_close_timer(void) {
  if (s_tts_close_timer) {
    app_timer_cancel(s_tts_close_timer);
    s_tts_close_timer = NULL;
  }
}

static void tts_clear_pending_write(void) {
  s_tts_pending_write_len = 0;
  s_tts_pending_write_offset = 0;
}

static void tts_cancel_flow_retry(void) {
  if (s_tts_flow_retry_timer) {
    app_timer_cancel(s_tts_flow_retry_timer);
    s_tts_flow_retry_timer = NULL;
  }
}

#if defined(PBL_PLATFORM_EMERY)
static uint32_t tts_repair_clock(void) {
  time_t sec; uint16_t ms; time_ms(&sec, &ms);
  return (uint32_t)sec * 1000u + ms;
}

// 12-byte application receipt: stream, contiguous RX offset, ring, flags,
// reserved. Native receipt is NOT playback completion. No PCM/text is sent.
static void tts_feedback_send(void *context) {
  (void)context;
  s_tts_feedback_timer = NULL;
  if (!s_tts_feedback_active) return;
  struct { uint32_t stream, offset; uint16_t ring; uint8_t flags, reserved; } receipt =
    {s_tts_stream_id, s_tts_received_bytes, (uint16_t)s_tts_count, s_tts_feedback_flags, 0};
  _Static_assert(sizeof(receipt) == 12, "TTS receipt wire size");
  DictionaryIterator *iter;
  if (app_message_outbox_begin(&iter) == APP_MSG_OK &&
      dict_write_data(iter, MESSAGE_KEY_TTS_FEEDBACK, (const uint8_t *)&receipt, sizeof(receipt)) == DICT_OK &&
      app_message_outbox_send() == APP_MSG_OK) return;
  if (++s_tts_feedback_attempts < 8)
    s_tts_feedback_timer = app_timer_register(150, tts_feedback_send, NULL);
}

static void tts_repair_feedback(bool missing) {
  if (!s_tts_feedback_active) return;
  if (missing && !(s_tts_feedback_flags & 4)) {
    s_tts_feedback_flags |= 4;
    if (s_canvas_layer) layer_mark_dirty(s_canvas_layer);
  }
  s_tts_feedback_attempts = 0;
  if (missing && s_tts_feedback_timer) {
    app_timer_cancel(s_tts_feedback_timer);
    s_tts_feedback_timer = NULL;
  }
  if (!s_tts_feedback_timer)
    s_tts_feedback_timer = app_timer_register(missing ? 1 : 150, tts_feedback_send, NULL);
}

static void tts_health_poll(void *context) {
  (void)context;
  s_tts_health_timer = NULL;
  if (!s_tts_feedback_active || (!s_tts_playing && !s_tts_loading) || s_tts_all_sent) return;
  uint32_t now = tts_repair_clock();
  uint32_t limit = s_tts_started_playback ? 800 : 3000;
  if (s_tts_count < TTS_START_THRESHOLD && now - s_tts_feedback_rx_tick >= limit &&
      now - s_tts_feedback_repair_tick >= 800) {
    s_tts_feedback_repair_tick = now;
    tts_repair_feedback(true);
  }
  s_tts_health_timer = app_timer_register(100, tts_health_poll, NULL);
}

static void tts_repair_cancel(void) {
  s_tts_feedback_active = false;
  if (s_tts_feedback_timer) app_timer_cancel(s_tts_feedback_timer);
  if (s_tts_health_timer) app_timer_cancel(s_tts_health_timer);
  s_tts_feedback_timer = s_tts_health_timer = NULL;
  s_tts_feedback_flags = 0;
}

static void tts_repair_begin(void) {
  tts_repair_cancel();
  s_tts_feedback_active = true;
  s_tts_feedback_rx_tick = tts_repair_clock();
  s_tts_feedback_repair_tick = 0;
  s_tts_health_timer = app_timer_register(100, tts_health_poll, NULL);
}
#endif

static int tts_clamp_volume(int volume) {
  if (volume < TTS_VOLUME_MIN) return TTS_VOLUME_MIN;
  if (volume > TTS_VOLUME_MAX) return TTS_VOLUME_MAX;
  return volume;
}

static bool tts_uses_system_volume_scale(WatchInfoVersion firmware) {
  // Pebble OS 4.30 redesigned speaker volume as a system-level setting.
  // Earlier firmware keeps the conservative app-side ceiling that was tuned
  // against the mastered PCM output.
  return firmware.major > 4 ||
         (firmware.major == 4 && firmware.minor >= 30);
}

static uint8_t tts_speaker_volume_ceiling(void) {
  WatchInfoVersion firmware = watch_info_get_firmware_version();
  return tts_uses_system_volume_scale(firmware)
             ? TTS_SPEAKER_VOLUME_MAX_SYSTEM
             : TTS_SPEAKER_VOLUME_MAX_LEGACY;
}

static uint8_t tts_effective_speaker_volume(void) {
  int logical = tts_clamp_volume(s_tts_volume);
  uint8_t ceiling = tts_speaker_volume_ceiling();
  return (uint8_t)((logical * ceiling + 50) / 100);
}

static uint32_t tts_pause_high_watermark(void) {
#if defined(PBL_PLATFORM_EMERY)
  if (s_tts_high_quality) return 27000;
#endif
  return TTS_PAUSE_HIGH;
}

static uint32_t tts_resume_low_watermark(void) {
#if defined(PBL_PLATFORM_EMERY)
  if (s_tts_high_quality) return 21000;
#endif
  return TTS_RESUME_LOW;
}

static void tts_apply_speaker_volume(void) {
  s_tts_volume = tts_clamp_volume(s_tts_volume);
  speaker_set_volume(tts_effective_speaker_volume());
}

static bool tts_write_or_buffer(const int8_t *samples, uint16_t len) {
  if (len == 0) return true;
  if (!s_tts_pending_write_buf) return false;

  tts_apply_speaker_volume();
  uint32_t written = speaker_stream_write((uint8_t *)samples, len);
  uint16_t accepted = (written > (uint32_t)len) ? len : (uint16_t)written;
  tts_diag_write(accepted);
  if (accepted < len) {
    s_tts_short_writes++;
    uint16_t remaining = len - accepted;
    memcpy(s_tts_pending_write_buf, samples + accepted, remaining);
    s_tts_pending_write_len = remaining;
    s_tts_pending_write_offset = 0;
    return false;
  }
  return true;
}

static bool tts_flush_pending_write(void) {
  if (s_tts_pending_write_offset >= s_tts_pending_write_len) {
    tts_clear_pending_write();
    return true;
  }

  uint16_t remaining = s_tts_pending_write_len - s_tts_pending_write_offset;
  tts_apply_speaker_volume();
  uint32_t written = speaker_stream_write(
    (uint8_t *)(s_tts_pending_write_buf + s_tts_pending_write_offset),
    remaining
  );
  uint16_t accepted = (written > (uint32_t)remaining) ? remaining : (uint16_t)written;
  tts_diag_write(accepted);
  if (accepted < remaining) s_tts_short_writes++;
  s_tts_pending_write_offset += accepted;

  if (s_tts_pending_write_offset < s_tts_pending_write_len) {
    return false;
  }

  tts_clear_pending_write();
  return true;
}

static void tts_delayed_close_callback(void *data) {
  s_tts_close_timer = NULL;
  if (s_tts_count == 0 && s_speaker_open) {
    speaker_stream_close();
    s_speaker_open = false;
    tts_clear_pending_write();
    // 全部数据已发完且缓冲排空：朗读会话真正结束，置 playing=false 恢复按钮语义。
    // 句间停顿（all_sent 未置）时只关扬声器，保留 playing=true 让 SELECT 停止手势有效。
    if (s_tts_all_sent) {
      tts_diag_finish(TD_COMPLETE);
      APP_LOG(APP_LOG_LEVEL_INFO,
              "TTS complete rx=%lu played=%lu peak=%lu pause=%u underrun=%u short=%u",
              (unsigned long)s_tts_received_bytes,
              (unsigned long)s_tts_played_bytes,
              (unsigned long)s_tts_peak_buffer, s_tts_pause_count,
              s_tts_underruns, s_tts_short_writes);
      s_tts_playing = false;
      s_tts_loading = false;
      s_tts_all_sent = false;
      s_tts_started_playback = false;
      tts_cancel_flow_retry();
      layer_mark_dirty(s_canvas_layer);
      if (s_tts_control_layer) layer_mark_dirty(s_tts_control_layer);
      if (s_tts_watchdog_timer) {
        app_timer_cancel(s_tts_watchdog_timer);
        s_tts_watchdog_timer = NULL;
      }
      tts_release_buffers();
      tts_player_set_visible(false);
    }
  } else if (s_tts_count > 0 && !s_tts_all_sent && s_speaker_open) {
    // 缓冲有残余但不是流尾（句间/异常停顿 1500ms 无新数据到达）。
    // 不再空转等数据：把残余冲掉并关闭扬声器，避免 20ms 重试空转到 30s watchdog。
    // 这是数据流中断的兜底，正常情况下句间 TTS_END/TTS_DONE 会正常推进。
    APP_LOG(APP_LOG_LEVEL_WARNING, "TTS close timeout with %d bytes remaining", (int)s_tts_count);
    tts_diag_finish(TD_CLOSE_TIMEOUT);
    s_tts_count = 0;
    s_tts_head = 0;
    s_tts_tail = 0;
    tts_clear_pending_write();
    speaker_stream_close();
    s_speaker_open = false;
    s_tts_playing = false;
    s_tts_loading = false;
    s_tts_started_playback = false;
    s_tts_paused = false;
    tts_cancel_flow_retry();
    layer_mark_dirty(s_canvas_layer);
    if (s_tts_control_layer) layer_mark_dirty(s_tts_control_layer);
    if (s_tts_watchdog_timer) {
      app_timer_cancel(s_tts_watchdog_timer);
      s_tts_watchdog_timer = NULL;
    }
    tts_release_buffers();
    tts_player_set_visible(false);
  }
}

static void tts_schedule_close_timer(void) {
  tts_cancel_close_timer();
  s_tts_close_timer = app_timer_register(TTS_CLOSE_DELAY_MS, tts_delayed_close_callback, NULL);
}

static void tts_stop(void);  // 前向声明：看门狗回调在 tts_stop 定义之前调用它
static void tts_stop_with_reason(uint8_t reason) {
  tts_diag_finish(reason);
  tts_stop();
  if (reason != TD_RESTART) tts_release_buffers();
}
static void tts_cancel_remote(void);  // 前向声明：看门狗在定义之前调用

// TTS 看门狗：防止 TTS_DONE/STATUS 被蓝牙丢弃导致 playing/loading 永久卡死
static void tts_watchdog_callback(void *data) {
  s_tts_watchdog_timer = NULL;
  if (s_tts_playing || s_tts_loading) {
    APP_LOG(APP_LOG_LEVEL_WARNING, "TTS watchdog timeout");
    tts_stop_with_reason(TD_WATCHDOG);
    tts_cancel_remote();  // 通知 JS 停止发送
    vibes_double_pulse();
  }
}

static void tts_reset_watchdog(void) {
  if (s_tts_watchdog_timer) app_timer_cancel(s_tts_watchdog_timer);
  s_tts_watchdog_timer = app_timer_register(TTS_WATCHDOG_MS, tts_watchdog_callback, NULL);
}

// 向 JS 发送流控信号（PAUSE/RESUME）。outbox 单槽，但这是 watch→JS 方向，
// 与 JS→watch 的 TTS chunk（走 inbox）不竞争同一槽，不会卡住数据流。
static void tts_flow_retry_callback(void *data);

static void tts_schedule_flow_retry(bool pause) {
  s_tts_flow_retry_pause = pause;
  tts_cancel_flow_retry();
  s_tts_flow_retry_timer = app_timer_register(TTS_FLOW_RETRY_MS, tts_flow_retry_callback, NULL);
}

static void tts_send_flow_control(bool pause) {
  DictionaryIterator *iter;
  AppMessageResult result = app_message_outbox_begin(&iter);
  if (result == APP_MSG_OK) {
    dict_write_uint8(iter, pause ? MESSAGE_KEY_TTS_PAUSE : MESSAGE_KEY_TTS_RESUME, 1);
    const TtsDiagReport *report=tts_diag_export(false);
    bool diag_written=report&&dict_write_data(iter,MESSAGE_KEY_TTS_DIAGNOSTICS,
      (const uint8_t *)report,sizeof(*report))==DICT_OK;
    result = app_message_outbox_send();
    if (result == APP_MSG_OK) {
      if (diag_written) tts_diag_export_queued();
      APP_LOG(APP_LOG_LEVEL_INFO, "TTS flow %s buffer=%lu",
              pause ? "PAUSE" : "RESUME", (unsigned long)s_tts_count);
      tts_cancel_flow_retry();
      return;
    }
  }
  APP_LOG(APP_LOG_LEVEL_WARNING, "TTS flow %s send deferred: %d", pause ? "PAUSE" : "RESUME", (int)result);
  tts_schedule_flow_retry(pause);
}

static void tts_flow_retry_callback(void *data) {
  s_tts_flow_retry_timer = NULL;
  if (!s_tts_playing && !s_tts_loading) return;
  tts_send_flow_control(s_tts_flow_retry_pause);
}

// 把收到的 raw PCM 字节推入环形缓冲
static void tts_push(const uint8_t *data, uint16_t len) {
  if (!s_tts_ring) return;
  tts_diag_rx();
  uint16_t accepted = 0;
  for (uint16_t i = 0; i < len; i++) {
    if (s_tts_count < TTS_RING_SIZE) {
      s_tts_ring[s_tts_tail] = data[i];
      s_tts_tail = (s_tts_tail + 1) % TTS_RING_SIZE;
      s_tts_count++;
      accepted++;
    } else {
      // 缓冲溢出：流控 PAUSE 往返期间在途 chunk 超出预期余量。
      // 记日志便于诊断（正常不应触发；触发则需调大 RING/HIGH 或减小 watermark）。
      if (!s_tts_overflow_logged) {
        APP_LOG(APP_LOG_LEVEL_WARNING, "TTS ring overflow, dropping %d bytes", (int)(len - i));
        s_tts_overflow_logged = true;
      }
      break;
    }
  }
  s_tts_received_bytes += accepted;
  if (s_tts_count > s_tts_peak_buffer) s_tts_peak_buffer = s_tts_count;
  tts_cancel_close_timer();

  // 流控：缓冲水位检查。放在数据进入时（而非播放消费时）反应更快，
  // 在溢出发生前就通知 JS 停止投递。
  if (s_tts_count >= tts_pause_high_watermark() && !s_tts_paused) {
    s_tts_paused = true;
    s_tts_pause_count++;
    tts_send_flow_control(true);
  }
}

static void tts_playback_timer_callback(void *data);

#if defined(PBL_PLATFORM_EMERY)
static int16_t tts_mulaw_decode(uint8_t value) {
  value = (uint8_t)~value;
  int sample = ((value & 0x0F) << 3) + 0x84;
  sample <<= (value >> 4) & 0x07;
  sample -= 0x84;
  return (int16_t)((value & 0x80) ? -sample : sample);
}
#endif

static void tts_start_playback(void) {
  tts_cancel_close_timer();
  if (!s_speaker_open) {
    s_tts_volume = tts_clamp_volume(s_tts_volume);
    uint16_t open_volume = (uint16_t)tts_effective_speaker_volume();
    SpeakerPcmFormat format = SpeakerPcmFormat_8kHz_8bit;
#if defined(PBL_PLATFORM_EMERY)
    if (s_tts_high_quality) format = SpeakerPcmFormat_16kHz_16bit;
#endif
    bool ok = speaker_stream_open(format, open_volume);
    if (!ok) {
      // 扬声器打开失败：快速失败而非等 30s watchdog。
      // 清理 TTS 状态恢复按钮语义，通知 JS 停止发送。
      APP_LOG(APP_LOG_LEVEL_ERROR, "Speaker open failed");
      tts_stop_with_reason(TD_SPEAKER_FAILED);
      tts_cancel_remote();
      vibes_double_pulse();
      return;
    }
    s_speaker_open = true;
    tts_apply_speaker_volume();
    WatchInfoVersion firmware = watch_info_get_firmware_version();
    APP_LOG(APP_LOG_LEVEL_INFO,
            "TTS speaker open logical=%d hardware=%u ceiling=%u fw=%u.%u.%u buffer=%lu hq=%d",
            s_tts_volume, tts_effective_speaker_volume(),
            tts_speaker_volume_ceiling(),
            firmware.major, firmware.minor, firmware.patch,
            (unsigned long)s_tts_count, (int)s_tts_high_quality);
  }
  s_tts_started_playback = true;
  if (!s_tts_playback_timer) {
    tts_diag_pump_armed();
    s_tts_playback_timer = app_timer_register(TTS_PLAYBACK_MS, tts_playback_timer_callback, NULL);
  }
}

// 关键：speaker_stream_write 本身会按 PCM 采样率播放；这里的 timer 是 pump。
// 每次多写一点，让 speaker 内部 FIFO 覆盖 AppTimer 抖动；短写则保留未写入部分，10ms 后继续补。
static void tts_playback_timer_callback(void *data) {
  s_tts_playback_timer = NULL;
  if (!s_speaker_open) return;
  tts_diag_pump();

  if (!s_tts_out_buf || !s_tts_pending_write_buf) {
    tts_stop_with_reason(TD_BUFFER_ERROR);
    return;
  }

  if (!tts_flush_pending_write()) {
    s_tts_playback_timer = app_timer_register(10, tts_playback_timer_callback, NULL);
    return;
  }

  uint16_t decode_count = 0;
  if (s_tts_count >= TTS_DECODE_BYTES) {
    decode_count = TTS_DECODE_BYTES;
  } else if (s_tts_count >= TTS_MIN_WRITE_BYTES) {
    decode_count = (uint16_t)s_tts_count;
  }

  if (decode_count > 0) {
    for (int i = 0; i < decode_count; i++) {
      uint8_t encoded = s_tts_ring[s_tts_head];
      s_tts_head = (s_tts_head + 1) % TTS_RING_SIZE;
      s_tts_count--;
#if defined(PBL_PLATFORM_EMERY)
      if (s_tts_high_quality) {
        int16_t sample = tts_mulaw_decode(encoded);
        s_tts_out_buf[i * 2] = (int8_t)(sample & 0xFF);
        s_tts_out_buf[i * 2 + 1] = (int8_t)((sample >> 8) & 0xFF);
      } else
#endif
      {
        s_tts_out_buf[i] = (int8_t)encoded;
      }
    }
    s_tts_played_bytes += decode_count;
    uint16_t output_bytes = decode_count;
#if defined(PBL_PLATFORM_EMERY)
    if (s_tts_high_quality) output_bytes = decode_count * 2;
#endif
    if (tts_write_or_buffer(s_tts_out_buf, output_bytes)) {
      s_tts_playback_timer = app_timer_register(TTS_PLAYBACK_MS, tts_playback_timer_callback, NULL);
    } else {
      s_tts_playback_timer = app_timer_register(10, tts_playback_timer_callback, NULL);
    }

    // 流控恢复：消费一帧后缓冲已降到 LOW 以下 → 通知 JS 继续投递。
    // 放这里（而非 tts_push）是因为 RESUME 取决于消费进度，只有播放定时器知道。
    if (s_tts_paused && s_tts_count <= tts_resume_low_watermark()) {
      s_tts_paused = false;
      tts_send_flow_control(false);
    }

  } else if (s_tts_count > 0) {
    // 缓冲不足一帧（蓝牙流控导致的瞬时回落）。
    if (s_tts_all_sent) {
      // 整句已全部到达：这是真正的流尾，把剩余 < 800B 一次性冲掉（末尾断续可接受）
      int decode_count = s_tts_count;
      for (int i = 0; i < decode_count; i++) {
        uint8_t encoded = s_tts_ring[s_tts_head];
        s_tts_head = (s_tts_head + 1) % TTS_RING_SIZE;
        s_tts_count--;
#if defined(PBL_PLATFORM_EMERY)
        if (s_tts_high_quality) {
          int16_t sample = tts_mulaw_decode(encoded);
          s_tts_out_buf[i * 2] = (int8_t)(sample & 0xFF);
          s_tts_out_buf[i * 2 + 1] = (int8_t)((sample >> 8) & 0xFF);
        } else
#endif
        {
          s_tts_out_buf[i] = (int8_t)encoded;
        }
      }
      s_tts_played_bytes += decode_count;
      uint16_t output_bytes = decode_count;
#if defined(PBL_PLATFORM_EMERY)
      if (s_tts_high_quality) output_bytes = decode_count * 2;
#endif
      if (tts_write_or_buffer(s_tts_out_buf, output_bytes)) {
        // 缓冲已空，由 close 回调收尾
        tts_schedule_close_timer();
      } else {
        s_tts_playback_timer = app_timer_register(10, tts_playback_timer_callback, NULL);
      }
    } else {
      // 还有数据在路上：10ms 后重试，不写半帧（避免静音间隙）。
      // 100ms 帧长下 10ms 重试 = 帧长的 10%，Emery CPU 足够支撑。
      // 蓝牙继续补包时，一两次重试通常即可凑满一帧。
      s_tts_playback_timer = app_timer_register(10, tts_playback_timer_callback, NULL);
      tts_schedule_close_timer();  // 兜底：若后续数据不再来，超时关闭
    }
  } else {
    // 缓冲空，安排延迟关闭
    if (!s_tts_all_sent) {
      // 中途 underrun：通知 JS 临时加速补货。复用 RESUME，避免新增 message key。
      s_tts_underruns++;
      APP_LOG(APP_LOG_LEVEL_WARNING, "TTS underrun #%u", s_tts_underruns);
      tts_send_flow_control(false);
    }
    tts_schedule_close_timer();
  }
}

static void tts_stop(void) {
  tts_repair_cancel();
  tts_diag_finish(TD_OTHER);
  if (s_speaker_open) {
    speaker_stream_close();
    s_speaker_open = false;
  }
  if (s_tts_playback_timer) {
    app_timer_cancel(s_tts_playback_timer);
    s_tts_playback_timer = NULL;
  }
  tts_cancel_close_timer();
  s_tts_head = 0;
  s_tts_tail = 0;
  s_tts_count = 0;
  tts_clear_pending_write();
  s_tts_playing = false;
  s_tts_loading = false;
  s_tts_all_sent = false;
  s_tts_started_playback = false;
  s_tts_paused = false;       // 重置流控状态：停止时不再处于暂停态
  s_tts_overflow_logged = false;
  tts_cancel_flow_retry();
  if (s_tts_watchdog_timer) {
    app_timer_cancel(s_tts_watchdog_timer);
    s_tts_watchdog_timer = NULL;
  }
  // 注意：不发 TTS_CANCEL。tts_stop 只清本地状态。
  // 需要通知 JS 停止发送时由调用方调 tts_cancel_remote()，
  // 避免 tts_request 里 tts_stop 占用 outbox 导致 TTS_REQUEST 发送失败。
  // 重绘 canvas：标题区可能从 "Reading..." 恢复，TTS 提示需重新显示。
  tts_player_set_visible(false);
  if (s_canvas_layer) layer_mark_dirty(s_canvas_layer);
  if (s_tts_control_layer) layer_mark_dirty(s_tts_control_layer);
}

// Voice input and speech playback must not compete for the same small heap.
// Stop all consumers before releasing; late chunks are rejected by the active
// session guard. Keep the established ring size and mastering unchanged.
static void tts_release_buffers(void) {
  free(s_tts_ring);
  s_tts_ring = NULL;
  free(s_tts_pending_write_buf);
  s_tts_pending_write_buf = NULL;
  free(s_tts_out_buf);
  s_tts_out_buf = NULL;
}

static bool tts_allocate_buffers(void) {
  APP_LOG(APP_LOG_LEVEL_INFO, "TTS allocate: heap_free=%lu", (unsigned long)heap_bytes_free());
  if (!s_tts_ring) s_tts_ring = malloc(TTS_RING_SIZE);
  if (!s_tts_pending_write_buf) s_tts_pending_write_buf = malloc(TTS_OUTPUT_BYTES);
  if (!s_tts_out_buf) s_tts_out_buf = malloc(TTS_OUTPUT_BYTES);
  if (s_tts_ring && s_tts_pending_write_buf && s_tts_out_buf) return true;
  APP_LOG(APP_LOG_LEVEL_WARNING, "TTS allocation failed ring=%d pending=%d output=%d free=%lu",
          s_tts_ring != NULL, s_tts_pending_write_buf != NULL, s_tts_out_buf != NULL,
          (unsigned long)heap_bytes_free());
  tts_release_buffers();
  return false;
}

// 通知 JS 取消 TTS：停止 fetch/send 并清空 amQueue 里的 TTS chunk。
// 与 tts_stop 分离，避免 tts_request→tts_stop→outbox 占用导致 TTS_REQUEST 失败。
static void tts_cancel_remote(void) {
  DictionaryIterator *iter;
  if (app_message_outbox_begin(&iter) == APP_MSG_OK) {
    dict_write_uint8(iter, MESSAGE_KEY_TTS_CANCEL, 1);
    const TtsDiagReport *report=tts_diag_export(true);
    if (report) dict_write_data(iter,MESSAGE_KEY_TTS_DIAGNOSTICS,
      (const uint8_t *)report,sizeof(*report));
    app_message_outbox_send();
  }
}

// 向手机请求朗读当前回复
static void tts_request(void) {
  tts_stop_with_reason(TD_RESTART);          // Stop consumers before allocating or reclaiming buffers.
  if (!tts_allocate_buffers()) {
    vibes_double_pulse();
    paper_show_notice(4, "Not enough memory for speech playback. Return Home and try again.");
    return;
  }
  s_tts_received_bytes = 0;
  // A request owns its wire identity, including across phone JS reloads.
  uint16_t stream_ms;
  time_t stream_seconds;
  time_ms(&stream_seconds, &stream_ms);
  uint32_t stream_id = (((uint32_t)stream_seconds * 1000u + stream_ms) & 0x3fffffffu) + 1;
  s_tts_stream_id = stream_id == s_tts_stream_id ? stream_id + 1 : stream_id;
  s_tts_played_bytes = 0;
  s_tts_short_writes = 0;
  s_tts_underruns = 0;
  s_tts_pause_count = 0;
  s_tts_peak_buffer = 0;
  s_tts_high_quality = false;
  s_tts_playing = true;
  s_tts_loading = true;
  tts_diag_begin();
  APP_LOG(APP_LOG_LEVEL_INFO,
          "TTS request ring=%d start=%d restart=%d high=%d low=%d",
          TTS_RING_SIZE, TTS_START_THRESHOLD, TTS_RESTART_THRESHOLD,
          (int)tts_pause_high_watermark(),
          (int)tts_resume_low_watermark());
  layer_mark_dirty(s_canvas_layer);
  if (s_tts_control_layer) layer_mark_dirty(s_tts_control_layer);
  DictionaryIterator *iter;
  if (app_message_outbox_begin(&iter) == APP_MSG_OK) {
    dict_write_uint32(iter, MESSAGE_KEY_TTS_REQUEST, s_tts_stream_id);
#if defined(PBL_PLATFORM_EMERY)
    dict_write_uint8(iter, MESSAGE_KEY_TTS_FEEDBACK, 1); // Negotiate application receipts.
#endif
    app_message_outbox_send();
    tts_repair_begin();
    tts_player_set_visible(true);
    vibes_short_pulse();
    tts_reset_watchdog();  // 启动看门狗，防 TTS_DONE/STATUS 丢失导致卡死
  } else {
    s_tts_playing = false;
    s_tts_loading = false;
    if (s_tts_control_layer) layer_mark_dirty(s_tts_control_layer);
    vibes_double_pulse();
  }
}

#endif  // PBL_PLATFORM_EMERY || PBL_PLATFORM_FLINT

#if defined(PBL_PLATFORM_EMERY)
// A mode of the existing reply window: no extra window, text copy, animation
// or periodic UI timer. Keeping the hidden ScrollLayer preserves its offset.
static void tts_player_set_visible(bool visible) {
  if (s_tts_player_visible == visible) return;
  s_tts_player_visible = visible;
#if PBL_API_EXISTS(touch_service_subscribe)
  if (visible) {
    touch_cancel_motion();
    home_drag_cancel();
    s_touch_scroll_target = NULL;
    s_touch_pressed_tts = false;
  }
#endif
  if (s_scroll_layer)
    layer_set_hidden(scroll_layer_get_layer(s_scroll_layer),
      visible || (s_state != STATE_RESPONSE && s_state != STATE_REVIEW));
  if (s_tts_control_layer) {
    bool show = !visible && s_state == STATE_RESPONSE && !s_paper_reading_title[0];
#if PBL_API_EXISTS(touch_service_subscribe)
    show = show && s_touch_enabled;
#else
    show = false;
#endif
    layer_set_hidden(s_tts_control_layer, !show);
  }
  if (s_canvas_layer) layer_mark_dirty(s_canvas_layer);
}

static GRect tts_player_stop_rect(void) {
  return GRect(s_width - 60, 12, 48, 48);
}

static GRect tts_player_meter_rect(void) {
  return GRect(12, s_height - 71, s_width - 24, 44);
}

static void tts_player_draw(GContext *ctx) {
  const char *title = s_active_chat_title && s_active_chat_title[0] ? s_active_chat_title :
    (s_active_chat_index >= 0 && s_active_chat_index < s_chat_count ?
      s_chat_entries[s_active_chat_index].title : "New chat");
  graphics_context_set_fill_color(ctx, C_BG);
  graphics_fill_rect(ctx, GRect(0, 0, s_width, s_height), 0, GCornerNone);
  graphics_context_set_text_color(ctx, C_TEXT_LIGHT);
  // Emery: four 18px-font rows. Compact Flint uses its available height.
  int title_height = s_height - 140;
  graphics_draw_text(ctx, title, fonts_get_system_font(FONT_KEY_GOTHIC_18),
    GRect(12, 8, s_width - 82, title_height), GTextOverflowModeTrailingEllipsis,
    GTextAlignmentLeft, NULL);
  GRect stop = tts_player_stop_rect();
  graphics_context_set_stroke_color(ctx, C_ACCENT);
  graphics_context_set_stroke_width(ctx, 1);
  graphics_draw_round_rect(ctx, stop, 7);
  graphics_context_set_fill_color(ctx, C_ACCENT);
  graphics_fill_rect(ctx, GRect(stop.origin.x + 17, stop.origin.y + 9, 14, 14), 1, GCornersAll);
  graphics_context_set_text_color(ctx, C_ACCENT);
  graphics_draw_text(ctx, "Stop", fonts_get_system_font(FONT_KEY_GOTHIC_14),
    GRect(stop.origin.x, stop.origin.y + 25, 48, 18),
    GTextOverflowModeTrailingEllipsis, GTextAlignmentCenter, NULL);
  graphics_draw_text(ctx, (s_tts_feedback_flags & 4) ? "Recovering audio" :
    (s_tts_loading ? "Preparing audio" : "Reading aloud"),
    fonts_get_system_font(FONT_KEY_GOTHIC_14),
    GRect(12, s_height - 128, s_width - 24, 18),
    GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft, NULL);
  graphics_context_set_stroke_color(ctx, GColorLightGray);
  graphics_draw_line(ctx, GPoint(12, s_height - 113), GPoint(s_width - 12, s_height - 113));
  graphics_context_set_text_color(ctx, GColorDarkGray);
  graphics_draw_text(ctx, "VOLUME", fonts_get_system_font(FONT_KEY_GOTHIC_14),
    GRect(12, s_height - 101, s_width / 2, 20),
    GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft, NULL);
  char value[8];
  snprintf(value, sizeof(value), "%d%%", s_tts_volume);
  graphics_context_set_text_color(ctx, C_TEXT_LIGHT);
  graphics_draw_text(ctx, value, fonts_get_system_font(FONT_KEY_GOTHIC_28),
    GRect(s_width / 2, s_height - 109, s_width / 2 - 12, 34),
    GTextOverflowModeTrailingEllipsis, GTextAlignmentRight, NULL);
  GRect meter = tts_player_meter_rect();
  for (int i = 0; i < 10; i++) {
    int x = meter.origin.x + i * meter.size.w / 10;
    int next = meter.origin.x + (i + 1) * meter.size.w / 10;
    graphics_context_set_fill_color(ctx, i < s_tts_volume / 10 ? C_ACCENT : GColorLightGray);
    graphics_fill_rect(ctx, GRect(x, meter.origin.y + 9, next - x - 3, 26), 0, GCornerNone);
  }
  graphics_context_set_text_color(ctx, GColorDarkGray);
  graphics_draw_text(ctx, "BACK / SELECT  Stop", fonts_get_system_font(FONT_KEY_GOTHIC_14),
    GRect(12, s_height - 23, s_width - 24, 20),
    GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft, NULL);
}
#endif
// 根据 s_font_size 和 s_font_bold 选择回复区域和问题显示的字体，
// 并动态调整问题显示层高度。标题行（canvas_draw 中）在调用时也需联动。
// ═══════════════════════════════════════════════════════════════════════════════
static GFont get_reply_font(void) {
  // Use the same 14/18/24 ladder as the question area. Previously replies
  // started at 18 and used 18/24/28, so Chinese answers stayed visibly larger
  // than the user's Chinese question even when Small was selected.
  if (s_font_size == 2) return s_font_bold ? fonts_get_system_font(FONT_KEY_GOTHIC_24_BOLD) : fonts_get_system_font(FONT_KEY_GOTHIC_24);
  if (s_font_size == 1) return s_font_bold ? fonts_get_system_font(FONT_KEY_GOTHIC_18_BOLD) : fonts_get_system_font(FONT_KEY_GOTHIC_18);
  return s_font_bold ? fonts_get_system_font(FONT_KEY_GOTHIC_14_BOLD) : fonts_get_system_font(FONT_KEY_GOTHIC_14);
}

static GFont get_question_font(void) {
  if (s_font_size == 2) return s_font_bold ? fonts_get_system_font(FONT_KEY_GOTHIC_24_BOLD) : fonts_get_system_font(FONT_KEY_GOTHIC_24);
  if (s_font_size == 1) return s_font_bold ? fonts_get_system_font(FONT_KEY_GOTHIC_18_BOLD) : fonts_get_system_font(FONT_KEY_GOTHIC_18);
  return s_font_bold ? fonts_get_system_font(FONT_KEY_GOTHIC_14_BOLD) : fonts_get_system_font(FONT_KEY_GOTHIC_14);
}

static int get_question_layer_height(void) {
  if (s_font_size == 2) return 60;
  if (s_font_size == 1) return 52;
  return 44;
}

static void apply_font_settings(void) {
  text_layer_set_font(s_reply_layer, get_reply_font());
#if defined(PBL_PLATFORM_EMERY)
  if (s_reply_layout_layer) layer_mark_dirty(s_reply_layout_layer);
#endif
  text_layer_set_font(s_question_display_layer, get_question_font());
  int q_h = get_question_layer_height();
  layer_set_frame(text_layer_get_layer(s_question_display_layer),
                  question_text_frame(q_h));
  if (s_state == STATE_RESPONSE) {
    // 重算回复层 y 偏移，适配新问题层高度
    int reply_y = paper_reply_y();
    layer_set_frame(text_layer_get_layer(s_reply_layer),
                    reply_text_frame(reply_y));
    update_response_text();
  }
  layer_mark_dirty(s_canvas_layer);
}

// ═══════════════════════════════════════════════════════════════════════════════
// 缓动函数（ease-out quad: 减速）
// ═══════════════════════════════════════════════════════════════════════════════
static int ease_out(int from, int to, int step, int total) {
  // t = step/total (0..1), ease = 1-(1-t)^2
  int d = to - from;
  int t1000 = (step * 1000) / total;  // 0..1000
  int inv = 1000 - t1000;
  int ease1000 = 1000 - (inv * inv / 1000);
  return from + (d * ease1000 / 1000);
}

// ═══════════════════════════════════════════════════════════════════════════════
// 绘制辅助
// ═══════════════════════════════════════════════════════════════════════════════

// 纯色背景
static void draw_bg(GContext *ctx) {
  graphics_context_set_fill_color(ctx, C_BG);
  graphics_fill_rect(ctx, GRect(0, 0, s_width, s_height),
                     0, GCornerNone);
}

// MenuLayer only paints its rows. The page surface must also cover all unused
// space below a short/empty list, including while its frame is animated.
static void page_surface_draw(Layer *layer, GContext *ctx) {
  graphics_context_set_fill_color(ctx, C_BG);
  graphics_fill_rect(ctx, layer_get_bounds(layer), 0, GCornerNone);
}

// Pebble-style compact screen header. It follows the Home theme selected for
// this launch and always uses white bold text for reliable contrast.
static void draw_theme_header(GContext *ctx, const char *title, int width) {
  int title_reserve = 0;
#if defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_FLINT)
  if (s_state == STATE_RESPONSE && !s_paper_reading_title[0]) title_reserve = 32;
#endif
  graphics_context_set_fill_color(ctx, C_BG);
  graphics_fill_rect(
    ctx, GRect(0, 0, width, THEME_HEADER_HEIGHT), 0, GCornerNone);
  graphics_context_set_text_color(ctx, C_ACCENT);
  graphics_draw_text(
    ctx, title, fonts_get_system_font(FONT_KEY_GOTHIC_18_BOLD),
    GRect(PBL_IF_ROUND_ELSE(36, 12), PBL_IF_ROUND_ELSE(12, 1),
          width - PBL_IF_ROUND_ELSE(72, 24) - title_reserve, 24),
    GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft, NULL);
}

#if PBL_API_EXISTS(touch_service_subscribe)

// Full-screen menus own the whole display, so the back affordance sits in the
// theme header instead of on a card-sized black stage. Keeping it in the
// header avoids covering full-width list rows.
#endif



// ═══════════════════════════════════════════════════════════════════════════════
// 主绘制
// ═══════════════════════════════════════════════════════════════════════════════
#if PBL_API_EXISTS(touch_service_subscribe)
static void draw_touch_button(GContext *ctx, GRect rect, const char *label,
                              bool pressed, bool destructive) {
  graphics_context_set_fill_color(ctx, GColorWhite);
  graphics_fill_rect(ctx, rect, 0, GCornerNone);
  graphics_context_set_fill_color(ctx, C_ACCENT);
  graphics_fill_rect(ctx, GRect(rect.origin.x, rect.origin.y + 8,
    pressed || !destructive ? 2 : 0, rect.size.h - 16), 0, GCornerNone);
  graphics_context_set_text_color(ctx, destructive ? GColorBlack : C_ACCENT);
  GRect label_rect = GRect(
    rect.origin.x, rect.origin.y + (rect.size.h - 20) / 2,
    rect.size.w, 20);
  graphics_draw_text(ctx, label,
    fonts_get_system_font(FONT_KEY_GOTHIC_14_BOLD), label_rect,
    GTextOverflowModeTrailingEllipsis, GTextAlignmentCenter, NULL);
}

#if defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_FLINT)
static void draw_tts_icon_control(GContext *ctx, GRect hit_rect,
                                  bool pressed, bool loading, bool playing) {
  GPoint center = GPoint(hit_rect.origin.x + hit_rect.size.w / 2,
                         hit_rect.origin.y + hit_rect.size.h / 2);
  // Header-only ink icon. Its 14px glyph has equal 7px top/right margins;
  // the invisible 40px hit target remains larger than the drawing layer.
  if (pressed) {
    graphics_context_set_fill_color(ctx, C_ACCENT);
    graphics_fill_circle(ctx, center, 12);
  }

  GColor icon = pressed ? C_BG : C_ACCENT;
  graphics_context_set_stroke_color(ctx, icon);
  graphics_context_set_fill_color(ctx, icon);
  graphics_context_set_stroke_width(ctx, 1);

  if (loading) {
    graphics_draw_arc(ctx, GRect(center.x - 7, center.y - 7, 14, 14),
      GOvalScaleModeFitCircle, 0, TRIG_MAX_ANGLE * 3 / 4);
  } else if (playing) {
    graphics_draw_round_rect(ctx,
      GRect(center.x - 4, center.y - 4, 8, 8), 1);
  } else {
    graphics_draw_rect(ctx,
      GRect(center.x - 7, center.y - 3, 4, 6));
    graphics_draw_line(ctx, GPoint(center.x - 3, center.y - 3),
                       GPoint(center.x + 1, center.y - 7));
    graphics_draw_line(ctx, GPoint(center.x + 1, center.y - 7),
                       GPoint(center.x + 1, center.y + 7));
    graphics_draw_line(ctx, GPoint(center.x + 1, center.y + 7),
                       GPoint(center.x - 3, center.y + 3));
    graphics_draw_line(ctx, GPoint(center.x + 5, center.y - 4),
                       GPoint(center.x + 7, center.y - 1));
    graphics_draw_line(ctx, GPoint(center.x + 7, center.y - 1),
                       GPoint(center.x + 7, center.y + 1));
    graphics_draw_line(ctx, GPoint(center.x + 7, center.y + 1),
                       GPoint(center.x + 5, center.y + 4));
  }
}

static void tts_control_draw(Layer *layer, GContext *ctx) {
  draw_tts_icon_control(ctx, layer_get_bounds(layer),
                        s_touch_pressed_tts, s_tts_loading, s_tts_playing);
}
#endif
#endif

static void paper_grip_draw(GContext *ctx, int y, int phase, int width) {
  // Area coverage carries a one-pixel float through palette shades instead
  // of making the whole grip jump a pixel. No opacity flash or width pumping.
#if defined(PBL_COLOR)
  for (int row = 0; row < 4; row++) {
    int coverage = row == 0 ? 16 - phase : (row == 3 ? phase : 16);
    if (!coverage) continue;
    GColor color = C_ACCENT;
    GColor paper = C_BG;
    color.r = (color.r * coverage + paper.r * (16 - coverage) + 8) / 16;
    color.g = (color.g * coverage + paper.g * (16 - coverage) + 8) / 16;
    color.b = (color.b * coverage + paper.b * (16 - coverage) + 8) / 16;
    graphics_context_set_fill_color(ctx, color);
    int inset = row == 0 || row == 3 ? 1 : 0;
    graphics_fill_rect(ctx, GRect((s_width - width) / 2 + inset,
      y + row, width - inset * 2, 1), 0, GCornerNone);
  }
#else
  // A binary display cannot represent subpixel coverage: keep the grip crisp.
  graphics_context_set_fill_color(ctx, C_ACCENT);
  graphics_fill_rect(ctx, GRect((s_width - width) / 2, y, width, 3), 1, GCornersAll);
#endif
}

// One mirrored 28px navigation group for every Paper surface.
// Text outside, grip inside; pull and width response share the same geometry.
static void paper_nav_grip_draw(GContext *ctx, int height, bool top,
                                const char *title, int pull) {
  if (pull < 0) pull = 0;
  if (pull > 18) pull = 18;
  int shift = pull / 4;
  int title_y = top ? shift : height - 18 - shift;
  int grip_y = top ? 20 + shift : height - 24 - shift;
  graphics_context_set_text_color(ctx, GColorDarkGray);
  graphics_draw_text(ctx, title, fonts_get_system_font(FONT_KEY_GOTHIC_14),
    GRect(12, title_y, s_width - 24, 18), GTextOverflowModeTrailingEllipsis,
    GTextAlignmentCenter, NULL);
  paper_grip_draw(ctx, grip_y, top ? s_home_grip_float : 16 - s_home_grip_float,
                  36 + pull / 2);
}

static const char *s_paper_headlines[] = {
  "Pick up\nthe thought.", "Make room\nfor an idea.",
  "A little\nmore clarity.", "Start with\na question.",
  "One thought\nat a time.", "Let curiosity\nlead the way.",
  "Catch a\nfleeting idea.", "Your next\nbright idea.",
  "Think out\nloud today.", "Small words.\nNew worlds.",
  "A quiet\nplace to think.", "Turn wonder\ninto words.",
  "Keep a\ngood thought.", "Find your\nnext thought.",
  "A fresh page.\nA new idea.", "Follow a\nlittle wonder.",
  "Give your\nideas a voice.", "A small spark.\nA clear path.",
  "Ask freely.\nThink clearly.", "Begin with\nwhat matters."
};

static void paper_pick_headline(void) {
  int count = ARRAY_LENGTH(s_paper_headlines);
  s_paper_headline = s_paper_headline < 0 ? rand() % count :
    (s_paper_headline + 1 + rand() % (count - 1)) % count;
}

static const char *paper_todoist_status_label(const char *status) {
  if (!status || !status[0]) return NULL;
  if (strcmp(status, "Synced Todoist") == 0) return "OK";
  if (strcmp(status, "Syncing Todoist") == 0) return "Syncing";
  if (strncmp(status, "Set up Todoist", 14) == 0) return "Setup";
  if (strcmp(status, "Todoist offline") == 0 ||
      strcmp(status, "Todoist failed") == 0) return "Retry";
  return "Pending";
}

static void paper_home_draw(GContext *ctx) {
  draw_bg(ctx);
  int x = PBL_IF_ROUND_ELSE(28, 12);
  bool compact = s_height < 190;
  bool handles = false;
#if PBL_API_EXISTS(touch_service_subscribe)
  handles = s_touch_enabled;
#endif
  graphics_context_set_text_color(ctx, C_ACCENT);
  graphics_draw_text(ctx, "WRIST AI / EVO",
    fonts_get_system_font(FONT_KEY_GOTHIC_14_BOLD),
    GRect(x, handles ? 29 : (compact ? 3 : 8), s_width - x * 2, 18),
    GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft, NULL);
  graphics_context_set_text_color(ctx, GColorBlack);
  graphics_draw_text(ctx, s_paper_headlines[s_paper_headline < 0 ? 0 : s_paper_headline],
    fonts_get_system_font((compact || handles) ? FONT_KEY_GOTHIC_24_BOLD : FONT_KEY_GOTHIC_28_BOLD),
    GRect(x, handles ? 46 : (compact ? 22 : 34), s_width - x * 2, (compact || handles) ? 57 : 68),
    GTextOverflowModeWordWrap, GTextAlignmentLeft, NULL);
  int rule_y = compact ? 85 : 110;
  graphics_context_set_fill_color(ctx, C_ACCENT);
  graphics_fill_rect(ctx, GRect(x, rule_y, 24, 2), 0, GCornerNone);
  const char *title = s_state == STATE_IDLE_NO_KEY ? "Set API in phone Settings" :
    (s_wakeup_note_active ? s_wakeup_note_title :
      ((s_active_chat_index >= 0 && s_active_chat_index < s_chat_count) ?
        s_chat_entries[s_active_chat_index].title : "A fresh conversation"));
  graphics_context_set_text_color(ctx, GColorDarkGray);
  graphics_draw_text(ctx, s_state == STATE_IDLE_NO_KEY ? "GET STARTED" : "LAST CONVERSATION",
    fonts_get_system_font(FONT_KEY_GOTHIC_14),
    GRect(x, rule_y + 5, s_width - x * 2, 18),
    GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft, NULL);
  graphics_context_set_text_color(ctx, GColorBlack);
  graphics_draw_text(ctx, title, fonts_get_system_font(FONT_KEY_GOTHIC_18),
    GRect(x, rule_y + 21, s_width - x * 2, (compact || handles) ? 23 : 42),
    (compact || handles) ? GTextOverflowModeTrailingEllipsis : GTextOverflowModeWordWrap,
    GTextAlignmentLeft, NULL);
  graphics_context_set_text_color(ctx, C_ACCENT);
  graphics_draw_text(ctx, s_state == STATE_IDLE_NO_KEY ? "Configure in Settings" : "SELECT / Double-tap to speak",
    fonts_get_system_font(FONT_KEY_GOTHIC_14),
    GRect(x, s_height - (handles ? 62 : 42), s_width - x * 2, 19),
    GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft, NULL);
  graphics_context_set_text_color(ctx, GColorDarkGray);
  if (handles) {
    const char *sync_label = paper_todoist_status_label(s_sync_status);
    char notes_title[48];
    snprintf(notes_title, sizeof(notes_title), "ToDo & Notes%s%s",
             sync_label ? " · " : "", sync_label ? sync_label : "");
    paper_nav_grip_draw(ctx, s_height, true, notes_title,
                        s_home_pull > 0 ? s_home_pull : 0);
    paper_nav_grip_draw(ctx, s_height, false, "Menu",
                        s_home_pull < 0 ? -s_home_pull : 0);
    return;
  }
  graphics_draw_text(ctx, "Notes", fonts_get_system_font(FONT_KEY_GOTHIC_14),
    GRect(x, s_height - 21, 60, 19), GTextOverflowModeTrailingEllipsis,
    GTextAlignmentLeft, NULL);
  graphics_draw_text(ctx, "Library", fonts_get_system_font(FONT_KEY_GOTHIC_14),
    GRect(s_width - x - 60, s_height - 21, 60, 19),
    GTextOverflowModeTrailingEllipsis, GTextAlignmentRight, NULL);
}

static void paper_wait_draw(GContext *ctx, const char *heading,
                             const char *detail) {
  draw_bg(ctx);
  draw_theme_header(ctx, "Wrist AI Evo", s_width);
  int x = PBL_IF_ROUND_ELSE(28, 12);
  int y = s_height < 190 ? 42 : 64;
  graphics_context_set_fill_color(ctx, C_ACCENT);
  graphics_fill_rect(ctx, GRect(x, y, 26, 3), 0, GCornerNone);
  graphics_context_set_text_color(ctx, GColorBlack);
  graphics_draw_text(ctx, heading, fonts_get_system_font(FONT_KEY_GOTHIC_24_BOLD),
    GRect(x, y + 10, s_width - x * 2, 56), GTextOverflowModeWordWrap,
    GTextAlignmentLeft, NULL);
  graphics_context_set_text_color(ctx, GColorDarkGray);
  graphics_draw_text(ctx, detail, fonts_get_system_font(FONT_KEY_GOTHIC_14),
    GRect(x, y + 68, s_width - x * 2, 40), GTextOverflowModeWordWrap,
    GTextAlignmentLeft, NULL);
}

static void paper_reading_footer(GContext *ctx) {
  int h = layer_get_frame(scroll_layer_get_layer(s_scroll_layer)).size.h;
  if (h < 1) return;
  int y = -scroll_layer_get_content_offset(s_scroll_layer).y;
  int pages = (s_response_content_h + h - 1) / h;
  int page = y / h + 1;
  // The final viewport can overlap the previous one on continuous scroll.
  if (y >= s_response_content_h - h) page = pages;
  if (pages < 1) pages = 1;
  if (page > pages) page = pages;
  char footer[48];
  const char *action = s_paper_reading_title[0] ? "Options" : "Follow up";
  snprintf(footer, sizeof(footer), "%d/%d  SELECT %s", page, pages, action);
#if defined(PBL_ROUND)
  snprintf(footer, sizeof(footer), "%d / %d", page, pages);
#endif
  if (s_paper_receiving)
    snprintf(footer, sizeof(footer), "Receiving answer...");
#if defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_FLINT)
  if (s_tts_loading) snprintf(footer, sizeof(footer), "Audio buffering...");
  else if (s_tts_playing) snprintf(footer, sizeof(footer), "Reading  SELECT Stop");
#endif
  graphics_context_set_fill_color(ctx, C_BG);
  graphics_fill_rect(ctx, GRect(0, s_height - 20, s_width, 20), 0, GCornerNone);
  graphics_context_set_text_color(ctx, GColorDarkGray);
  graphics_draw_text(ctx, footer, fonts_get_system_font(FONT_KEY_GOTHIC_14),
    GRect(PBL_IF_ROUND_ELSE(48, 12), s_height - PBL_IF_ROUND_ELSE(34, 20),
      s_width - PBL_IF_ROUND_ELSE(96, 24), 20),
    GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft, NULL);
}

static void canvas_draw(Layer *layer, GContext *ctx) {
  switch (s_state) {
    case STATE_IDLE_NO_KEY:
    case STATE_IDLE_READY:
      paper_home_draw(ctx);
      break;
    case STATE_RECORDING:
      // The system Dictation UI normally covers Wrist AI completely. Keep the
      // underlying frame neutral in case the OS transition exposes it for a
      // moment; there is no app-owned "Listening" page to interact with.
      draw_bg(ctx);
      paper_wait_draw(ctx, "Voice input", "Pebble Dictation");
      break;

    case STATE_REVIEW: {
      graphics_context_set_fill_color(ctx, GColorWhite);
      graphics_fill_rect(ctx, layer_get_bounds(layer), 0, GCornerNone);
      draw_theme_header(ctx, "Review", s_width);
      graphics_context_set_text_color(ctx, GColorDarkGray);
      const char *review_hint = "YOUR QUESTION";
#if PBL_API_EXISTS(touch_service_subscribe)
      if (s_touch_enabled) review_hint = "YOUR QUESTION";
#endif
      graphics_draw_text(
          ctx, review_hint,
          fonts_get_system_font(FONT_KEY_GOTHIC_14_BOLD),
          GRect(
            12, THEME_HEADER_HEIGHT + 3, s_width - 24,
            30),
          GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft, NULL);
      graphics_context_set_fill_color(ctx, C_ACCENT);
      graphics_fill_rect(ctx,
                         GRect(READING_SIDE_INSET,
                               THEME_HEADER_HEIGHT + 27,
                               26, 2),
                         0, GCornerNone);
#if PBL_API_EXISTS(touch_service_subscribe)
      if (s_touch_enabled) {
        int inner_x = REVIEW_BUTTON_SIDE_INSET;
        int inner_w = s_width - inner_x * 2;
        int half = (inner_w - REVIEW_BUTTON_GAP) / 2;
        draw_touch_button(
          ctx, GRect(inner_x, REVIEW_BUTTON_Y, half,
                     REVIEW_BUTTON_HEIGHT), "Re-record",
          s_touch_pressed_review_left, true);
        draw_touch_button(
          ctx, GRect(inner_x + half + REVIEW_BUTTON_GAP, REVIEW_BUTTON_Y,
                     inner_w - half - REVIEW_BUTTON_GAP,
                     REVIEW_BUTTON_HEIGHT),
          "Send", s_touch_pressed_review_right, false);
      }
#endif
      bool physical_hint = true;
#if PBL_API_EXISTS(touch_service_subscribe)
      physical_hint = !s_touch_enabled;
#endif
      if (physical_hint) {
        graphics_context_set_text_color(ctx, GColorDarkGray);
        graphics_draw_text(ctx, "SELECT Send / DOWN Record",
          fonts_get_system_font(FONT_KEY_GOTHIC_14),
          GRect(8, s_height - 22, s_width - 16, 22),
          GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft, NULL);
      }
      break;
    }

    case STATE_SENDING:
      paper_wait_draw(ctx, "Sending.", "Your question is on its way.");
      break;

    case STATE_THINKING: {
      paper_wait_draw(ctx, "One moment.", "Waiting for an answer.");
      break;
    }

    case STATE_SHRINKING:
    case STATE_EXPANDING: {
      draw_bg(ctx);
      paper_wait_draw(ctx, s_state == STATE_SHRINKING ? "Opening page." : "A new thought.",
        s_state == STATE_SHRINKING ? "Ready to read." : "Continue this conversation.");
      break;
    }

    case STATE_RESPONSE: {
#if defined(PBL_PLATFORM_EMERY)
      if (s_tts_player_visible) { tts_player_draw(ctx); break; }
#endif
      const char *title = s_paper_reading_title[0] ? s_paper_reading_title :
        ((s_active_chat_index >= 0 && s_active_chat_index < s_chat_count) ? s_chat_entries[s_active_chat_index].title : "New chat");
#if PBL_API_EXISTS(touch_service_subscribe)
      if (s_touch_enabled) {
        // Replies prioritize reading width over the card metaphor. Keep a
        // full white page and reserve the outermost pixels exclusively for
        // navigation chevrons, outside the inset ScrollLayer text area.
        graphics_context_set_fill_color(ctx, GColorWhite);
        graphics_fill_rect(ctx, layer_get_bounds(layer), 0, GCornerNone);
        draw_theme_header(ctx, title, s_width);
      } else
#endif
      {
        graphics_context_set_fill_color(ctx, GColorWhite);
        graphics_fill_rect(ctx, layer_get_bounds(layer), 0, GCornerNone);
        draw_theme_header(ctx, title, s_width);
      }
#if defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_FLINT)
      // TTS 操作提示：主题标题栏下方，最小字号显示。
      // 朗读中（s_tts_playing 或 s_tts_loading）时隐藏提示（标题已变 "Reading..."，且此时提示无意义）。
      bool show_tts_hint = false; // Paper uses the footer and the audio control.
#if PBL_API_EXISTS(touch_service_subscribe)
      if (s_touch_enabled) show_tts_hint = false;
#endif
      if (show_tts_hint) {
        GFont hint_font = fonts_get_system_font(FONT_KEY_GOTHIC_14);
#if defined(PBL_PLATFORM_FLINT)
        const char *hint = s_duo_tts_enabled ?
          "Long Press Down to TTS" : "Enable Duo TTS in Config";
#else
        const char *hint = "Long Press Down to TTS";
#endif
        GSize hint_size = graphics_text_layout_get_content_size(hint, hint_font, GRect(0, 0, s_width, 14), GTextOverflowModeWordWrap, GTextAlignmentCenter);
        graphics_context_set_text_color(ctx, GColorLightGray);
        GRect hint_box = GRect((s_width - hint_size.w) / 2,
                               THEME_HEADER_HEIGHT + 3,
                               hint_size.w, 14);
        graphics_draw_text(ctx, hint, hint_font, hint_box, GTextOverflowModeWordWrap, GTextAlignmentCenter, NULL);
      }
#endif
      paper_reading_footer(ctx);
      break;
    }
    default:
      break;
  }

#if PBL_API_EXISTS(touch_service_subscribe)
  if (s_touch_enabled &&
      (s_state == STATE_IDLE_NO_KEY || s_state == STATE_IDLE_READY)) {
    // Draw on top of the full-bleed Home surface, without a black card gutter.
    // Paper uses small text labels on Home, never decorative edge arrows.
  }
#endif
  if ((s_state == STATE_IDLE_NO_KEY || s_state == STATE_IDLE_READY) &&
      WRIST_AI_TEST_BUILD[0]) {
    GRect badge = GRect(PBL_IF_ROUND_ELSE(14, 4), 1, 54, 16);
    graphics_context_set_text_color(ctx, C_SHADOW);
    graphics_draw_text(ctx, WRIST_AI_TEST_BUILD,
      fonts_get_system_font(FONT_KEY_GOTHIC_14_BOLD),
      GRect(badge.origin.x + 1, badge.origin.y + 1,
            badge.size.w, badge.size.h),
      GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft, NULL);
    graphics_context_set_text_color(ctx, GColorWhite);
    graphics_draw_text(ctx, WRIST_AI_TEST_BUILD,
      fonts_get_system_font(FONT_KEY_GOTHIC_14_BOLD), badge,
      GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft, NULL);
  }
}

// Both side pages share one motion definition, including the reverse journey.
// No framebuffer snapshot: redraw the lightweight Home vector scene instead.
#if PBL_API_EXISTS(touch_service_subscribe)
static void side_backdrop_draw(Layer *layer, GContext *ctx) {
  if (s_state == STATE_IDLE_READY || s_state == STATE_IDLE_NO_KEY)
    canvas_draw(layer, ctx);
  else
    draw_bg(ctx);
}
#endif

static AnimationProgress paper_settle_curve(AnimationProgress progress) {
  return wrist_touch_settle_progress((uint16_t)progress);
}

static GRect side_content_frame_get(void *subject) {
  return layer_get_frame((Layer *)subject);
}

static void side_content_frame_set(void *subject, GRect frame) {
  Layer *content = (Layer *)subject;
  Layer *backdrop = NULL;
  int direction = -1;
  if (content == s_notes_content_layer) backdrop = s_notes_backdrop_layer;
#if PBL_API_EXISTS(touch_service_subscribe)
  if (content == s_menu_content_layer) {
    backdrop = s_menu_stage_layer;
    direction = 1;
  }
#endif
  layer_set_frame(content, frame);
  if (backdrop) {
    int distance = abs(frame.origin.y);
    if (distance > frame.size.h) distance = frame.size.h;
    GRect home = GRect(0, 0, s_width, s_height);
    home.origin.y = -direction * (frame.size.h - distance) /
      SIDE_PARALLAX_DIVISOR;
    layer_set_frame(backdrop, home);
  }
}

static PropertyAnimation *side_transition_create(Layer *content,
                                                 GRect from, GRect to) {
  static const PropertyAnimationImplementation implementation = {
    .base.update = (AnimationUpdateImplementation)
      property_animation_update_grect,
    .accessors = {
      .getter.grect = side_content_frame_get,
      .setter.grect = side_content_frame_set,
    },
  };
  side_content_frame_set(content, from);
  // Initialize through the stock factory first. Some firmware compares the
  // updater with its internal function address, which differs from the app's
  // SDK trampoline; a custom factory would leave the GRect values at -1.
  PropertyAnimation *property = property_animation_create_layer_frame(
    content, &from, &to);
  if (property) {
    Animation *animation = property_animation_get_animation(property);
    animation_set_implementation(animation, &implementation.base);
    animation_set_duration(animation, SIDE_TRANSITION_MS);
    animation_set_custom_curve(animation, paper_settle_curve);
  } else {
    side_content_frame_set(content, to);
  }
  return property;
}

// ═══════════════════════════════════════════════════════════════════════════════
// 动画引擎
//
// 统一的帧驱动机制：所有动画共用 anim_tick 回调，根据当前状态执行不同逻辑
// 帧率：IDLE 10fps（省电）→ THINKING/RECORDING 20fps → SHRINKING/EXPANDING 40fps（流畅）
// ═══════════════════════════════════════════════════════════════════════════════
static void start_anim(void) {
  s_anim_frame = 0;
  if (s_anim_timer) app_timer_cancel(s_anim_timer);
  s_anim_timer = app_timer_register(50, anim_tick, NULL);
}

static void stop_anim(void) {
  if (s_anim_timer) {
    app_timer_cancel(s_anim_timer);
    s_anim_timer = NULL;
  }
  if (s_pulse_timer) {
    app_timer_cancel(s_pulse_timer);
    s_pulse_timer = NULL;
  }
}

// ── 偶发脉冲动效 ─────────────────────────────────────────────────────────────
// 静止 4 秒 → 一次快速 pulse → 再静止 4 秒
// 90% 时间零 CPU 开销

static void schedule_pulse(void) {
  if (s_pulse_timer) {
    app_timer_cancel(s_pulse_timer);
    s_pulse_timer = NULL;
  }
  // 首次脉冲更快出现（1.5秒），后续间隔 4 秒
  int delay = (s_pulse_frame == 0 && s_heartbeat == 0) ? PULSE_FIRST_MS : PULSE_INTERVAL_MS;
  s_pulse_timer = app_timer_register(delay, pulse_tick, NULL);
}

static void pulse_tick(void *data) {
  s_pulse_timer = NULL;
  if (s_state != STATE_IDLE_NO_KEY && s_state != STATE_IDLE_READY) return;
#if PBL_API_EXISTS(touch_service_subscribe)
  if (s_touch_enabled) {
    // Share the existing idle timer; no second animation loop or hidden redraws.
    Window *top = window_stack_get_top_window();
    bool visible = top == s_window || top == s_list_window || top == s_notes_window;
    if (visible && !s_touch_gesture.active) {
      // Slow, low-amplitude breathing suits the pixel display: no bounce,
      // scale pulse or opacity flashing. Round instead of truncating the curve.
      s_pulse_frame = (s_pulse_frame + 1) % 120;
      int32_t angle = s_pulse_frame * TRIG_MAX_ANGLE / 120;
      int32_t breath = TRIG_MAX_RATIO - cos_lookup(angle);
      int phase = (16 * breath + TRIG_MAX_RATIO) / (2 * TRIG_MAX_RATIO);
      if (phase != s_home_grip_float) {
        s_home_grip_float = phase;
        if (top == s_window) layer_mark_dirty(s_canvas_layer);
        if (top == s_list_window && s_menu_return_layer) layer_mark_dirty(s_menu_return_layer);
        if (top == s_notes_window && s_notes_return_layer) layer_mark_dirty(s_notes_return_layer);
      }
    }
    s_pulse_timer = app_timer_register(visible ? 40 : 600, pulse_tick, NULL);
    return;
  }
#endif

  s_pulse_frame++;

  // 脉冲曲线：10帧膨胀 + 6帧回弹，每帧最大跳 2-3px，视觉平滑
  if (s_pulse_frame <= 10) {
    // 帧 1-10: 正弦半周 0 → +8 → 0
    int deg = s_pulse_frame * 180 / 10;
    int32_t angle = (deg * TRIG_MAX_ANGLE) / 360;
    s_heartbeat = (sin_lookup(angle) * 8) / TRIG_MAX_RATIO;
  } else if (s_pulse_frame <= 16) {
    // 帧 11-16: 回弹 0 → -2 → 0
    int deg = (s_pulse_frame - 10) * 180 / 6;
    int32_t angle = (deg * TRIG_MAX_ANGLE) / 360;
    s_heartbeat = -(sin_lookup(angle) * 2) / TRIG_MAX_RATIO;
  } else {
    // 脉冲结束，恢复静态
    s_heartbeat = 0;
    s_pulse_frame = 0;
    layer_mark_dirty(s_canvas_layer);
    schedule_pulse();
    return;
  }

  layer_mark_dirty(s_canvas_layer);
  s_pulse_timer = app_timer_register(33, pulse_tick, NULL);  // ~30fps
}

static void anim_tick(void *data) {
  s_anim_frame++;

  // IDLE 状态不再走 anim_tick，由 pulse_tick 独立驱动
  s_heartbeat = 0;

  // Wi→圆 morph 驱动
  if (s_state == STATE_RECORDING || s_state == STATE_SENDING ||
      s_state == STATE_THINKING || s_state == STATE_SHRINKING) {
    if (s_logo_morph < LOGO_MORPH_TOTAL) s_logo_morph++;
  }
  if (s_state == STATE_EXPANDING) {
    if (s_logo_morph > 0) s_logo_morph--;
  }

  // thinking: 旋转弧线
  if (s_state == STATE_THINKING) {
    s_arc_angle = (s_arc_angle + 3) % 360;
  }

  if (s_state == STATE_SHRINKING) {
    s_morph_step++;
    if (s_morph_step >= MORPH_TOTAL) {
      s_circle_r = CIRCLE_R_SMALL;
      s_circle_y = CIRCLE_Y_SMALL;
      s_circle_x = s_circle_target_x;
      set_state(STATE_RESPONSE);
      return;
    }
    s_circle_r = ease_out(s_circle_r_big, CIRCLE_R_SMALL, s_morph_step, MORPH_TOTAL);
    s_circle_y = ease_out(s_circle_y_big, CIRCLE_Y_SMALL, s_morph_step, MORPH_TOTAL);
    s_circle_x = ease_out(s_width / 2, s_circle_target_x, s_morph_step, MORPH_TOTAL);
  }

  if (s_state == STATE_EXPANDING) {
    s_morph_step++;
    if (s_morph_step >= MORPH_TOTAL) {
      s_circle_r = s_circle_r_big;
      s_circle_y = s_circle_y_big;
      s_circle_x = s_width / 2;
      bool start_dictation = s_expand_starts_dictation;
      s_expand_starts_dictation = false;
      set_state(persist_read_bool(PERSIST_KEY_READY) ? STATE_IDLE_READY : STATE_IDLE_NO_KEY);
      if (start_dictation) start_dictation_if_possible();
      return;
    }
    s_circle_r = ease_out(CIRCLE_R_SMALL, s_circle_r_big, s_morph_step, MORPH_TOTAL);
    s_circle_y = ease_out(CIRCLE_Y_SMALL, s_circle_y_big, s_morph_step, MORPH_TOTAL);
    s_circle_x = ease_out(s_circle_target_x, s_width / 2, s_morph_step, MORPH_TOTAL);
  }

  layer_mark_dirty(s_canvas_layer);

  int interval = 50;  // 默认 20fps
  if (s_state == STATE_SHRINKING || s_state == STATE_EXPANDING) interval = 25;  // 40fps
  s_anim_timer = app_timer_register(interval, anim_tick, NULL);
}

// ═══════════════════════════════════════════════════════════════════════════════
// SENDING → THINKING 延迟
// ═══════════════════════════════════════════════════════════════════════════════
static void sending_done_timer(void *data) {
  if (s_state == STATE_SENDING) {
    set_state(STATE_THINKING);
  }
}

// THINKING 超时恢复
static void thinking_timeout_handler(void *data) {
  s_thinking_timeout = NULL;
  if (s_state == STATE_THINKING) {
    snprintf(s_reply_buf, sizeof(s_reply_buf), "Timed out. Try again.");
    text_layer_set_text(s_reply_layer, s_reply_buf);
    set_state(STATE_SHRINKING);
    s_paper_request_failed = true;
    paper_show_notice(2, "Request timed out. Check before resending.");
  }
}

// 所有手动/自动录音共用同一入口，保证同一时刻只有一个 DictationSession。
static bool start_dictation_if_possible(void) {
  if (s_state != STATE_IDLE_READY || s_dictation_session) return false;
#if defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_FLINT)
  bool was_speaking = s_tts_playing || s_tts_loading;
  tts_stop_with_reason(TD_NAVIGATION);
  if (was_speaking) tts_cancel_remote();
  tts_release_buffers();
#endif
  APP_LOG(APP_LOG_LEVEL_INFO, "Voice create: connected=%d heap_free=%lu heap_used=%lu",
          (int)connection_service_peek_pebble_app_connection(),
          (unsigned long)heap_bytes_free(), (unsigned long)heap_bytes_used());
  s_paper_reading_title[0] = '\0';
  s_dictation_session = dictation_session_create(
      DICTATION_BUF_SIZE, dictation_callback, NULL);
  if (!s_dictation_session) {
    APP_LOG(APP_LOG_LEVEL_WARNING, "Dictation session creation failed");
    paper_show_notice(3, "Cannot open voice input. Open Pebble on your phone and try again.");
    return false;
  }
  // Wrist AI supplies its own transcript review screen with an explicit
  // re-record action, so skip Pebble's fixed confirmation dialog.
  dictation_session_enable_confirmation(s_dictation_session, false);
  set_state(STATE_RECORDING);
  DictationSessionStatus start_status = dictation_session_start(s_dictation_session);
  APP_LOG(APP_LOG_LEVEL_INFO, "Voice start result=%d", (int)start_status);
  if (start_status != DictationSessionStatusSuccess) {
    APP_LOG(APP_LOG_LEVEL_WARNING, "Dictation start failed: %d", (int)start_status);
    dictation_session_destroy(s_dictation_session);
    s_dictation_session = NULL;
    set_state(STATE_IDLE_READY);
    paper_show_notice(3, "Voice input did not start. Please try again.");
    return false;
  }
  return true;
}

static void auto_dictation_timer_callback(void *data) {
  s_auto_dictation_timer = NULL;
  // Auto Dictation 路径仅在 Quick Launch/Timeline action 入口生效；
  // s_force_launch_dictation（Timeline action）仍无条件强制录音。
  bool auto_ok = (s_auto_dictation && s_quick_launch_entry) ||
                 s_force_launch_dictation;
  if (auto_ok) {
    s_dictation_interrupt_retry_used = false;
    start_dictation_if_possible();
  }
}

static void maybe_schedule_auto_dictation(void) {
  bool auto_ok = (s_auto_dictation && s_quick_launch_entry) ||
                 s_force_launch_dictation;
  APP_LOG(APP_LOG_LEVEL_INFO,
          "AutoDict decision: auto_dict=%d quick_entry=%d force=%d -> %s",
          s_auto_dictation, (int)s_quick_launch_entry,
          (int)s_force_launch_dictation, auto_ok ? "SCHEDULE" : "skip");
  if (!auto_ok ||
      s_auto_dictation_attempted ||
      s_state != STATE_IDLE_READY || s_dictation_session) return;
  // 注册时即标记，确保取消/失败后本次 launch 不会自动循环重试。
  s_auto_dictation_attempted = true;
  s_auto_dictation_timer = app_timer_register(
      400, auto_dictation_timer_callback, NULL);
}

static void dictation_interrupt_retry_callback(void *data) {
  s_dictation_retry_timer = NULL;
  if (s_state == STATE_IDLE_READY && !s_dictation_session)
    start_dictation_if_possible();
}

static void send_pending_question(void) {
  if (!s_pending_question || !s_pending_question[0]) {
    set_state(STATE_IDLE_READY);
    return;
  }
  s_paper_can_review_question = true;
  if (!connection_service_peek_pebble_app_connection()) {
    paper_show_notice(2, "Open Pebble on your phone, then review your question.");
    return;
  }
  s_paper_request_failed = false;
  s_paper_receiving = false;
  s_paper_can_review_question = true;

  utf8_safe_copy(s_question_display, sizeof(s_question_display), "You: ");
  utf8_safe_append(s_question_display, sizeof(s_question_display),
                   s_pending_question);

  if (s_health_enabled) {
    read_health_data();
  } else {
    s_step_count = -1;
    s_active_minutes = -1;
  }

  DictionaryIterator *iter;
  if (app_message_outbox_begin(&iter) == APP_MSG_OK) {
    dict_write_cstring(iter, MESSAGE_KEY_QUESTION, s_pending_question);
    if (s_health_enabled) {
      dict_write_int32(iter, MESSAGE_KEY_STEP_COUNT, s_step_count);
      dict_write_int32(iter, MESSAGE_KEY_ACTIVE_MINUTES, s_active_minutes);
      if (s_health_data && s_health_data[0] != '\0')
        dict_write_cstring(iter, MESSAGE_KEY_HEALTH_DATA, s_health_data);
      write_sleep_intervals(iter);
    }
    if (s_launch_context[0] != '\0')
      dict_write_cstring(iter, MESSAGE_KEY_LAUNCH_CONTEXT, s_launch_context);
    app_message_outbox_send();
    // Keep the complete transcript until a new recording replaces it. A
    // failed send can return to Review without truncating a 1KB question.
    set_state(STATE_SENDING);
  } else {
    if (s_health_data) {
      free(s_health_data);
      s_health_data = NULL;
    }
    vibes_double_pulse();
    set_state(STATE_REVIEW);
  }
}

// ═══════════════════════════════════════════════════════════════════════════════
// Dictation 回调（前向声明需要，放在 anim_tick 之后）
// ═══════════════════════════════════════════════════════════════════════════════
static void dictation_callback(DictationSession *session,
                                DictationSessionStatus status,
                                char *transcription,
                                void *context) {
  APP_LOG(APP_LOG_LEVEL_INFO, "Voice callback status=%d", (int)status);
  if (s_dictation_session) {
    dictation_session_destroy(s_dictation_session);
    s_dictation_session = NULL;
  }

  if (status == DictationSessionStatusSuccess && transcription && transcription[0] != '\0') {
    if (s_pending_question) free(s_pending_question);
    size_t transcription_len = strlen(transcription);
    s_pending_question = malloc(transcription_len + 1);
    if (!s_pending_question) {
      vibes_double_pulse();
      set_state(STATE_IDLE_READY);
      return;
    }
    memcpy(s_pending_question, transcription, transcription_len + 1);
    text_layer_set_text(s_question_display_layer, "");
    text_layer_set_text(s_reply_layer, s_pending_question);
    set_state(STATE_REVIEW);
    vibes_short_pulse();
    s_dictation_interrupt_retry_used = false;
  } else if (status == DictationSessionStatusFailureSystemAborted &&
             !s_dictation_interrupt_retry_used) {
    // Notifications and other system overlays can abort Dictation. Retry once
    // after the overlay goes away; never loop indefinitely.
    s_dictation_interrupt_retry_used = true;
    set_state(STATE_IDLE_READY);
    if (s_dictation_retry_timer)
      app_timer_cancel(s_dictation_retry_timer);
    s_dictation_retry_timer = app_timer_register(
        700, dictation_interrupt_retry_callback, NULL);
  } else {
    vibes_short_pulse();  // 提示用户 Dictation 被取消
    s_dictation_interrupt_retry_used = false;
    set_state(STATE_IDLE_READY);
    if (status != DictationSessionStatusFailureSystemAborted)
      paper_show_notice(3, "No transcript received. You can record again.");
  }
}

// ═══════════════════════════════════════════════════════════════════════════════
// 状态切换
// ═══════════════════════════════════════════════════════════════════════════════
static void set_state(AppState new_state) {
  stop_anim();
  s_state = new_state;
#if defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_FLINT)
  if (new_state != STATE_RESPONSE) tts_player_set_visible(false);
#endif
  if (new_state == STATE_IDLE_READY || new_state == STATE_IDLE_NO_KEY) {
    s_paper_reading_title[0] = '\0';
    s_paper_can_review_question = false;
  }
#if defined(PBL_PLATFORM_EMERY)
  if (new_state != STATE_RESPONSE) response_segments_reset();
#endif

  bool show_scroll = (new_state == STATE_RESPONSE || new_state == STATE_REVIEW);
#if defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_FLINT)
  show_scroll = show_scroll && !s_tts_player_visible;
#endif
  layer_set_hidden(scroll_layer_get_layer(s_scroll_layer), !show_scroll);
  if (show_scroll) {
    int scroll_top = reply_scroll_top();
    int scroll_x = 0;
    int scroll_w = s_width;
    int scroll_bottom = new_state == STATE_RESPONSE ? 20 : 24;
    int touch_bottom = 0;
    if (new_state == STATE_REVIEW)
      scroll_top = THEME_HEADER_HEIGHT + 38;
#if PBL_API_EXISTS(touch_service_subscribe)
    if (s_touch_enabled) {
      scroll_x = READING_SIDE_INSET;
      scroll_w = response_text_width();
      if (new_state == STATE_RESPONSE) {
        // Full-page reply: preserve horizontal arrow gutters but use the
        // complete vertical reading area below the normal header.
        scroll_bottom = 20;
      } else if (new_state == STATE_REVIEW) {
        touch_bottom = REVIEW_SCROLL_RESERVE;
      }
    }
#endif
    layer_set_frame(
      scroll_layer_get_layer(s_scroll_layer),
      GRect(scroll_x, scroll_top, scroll_w,
            s_height - scroll_top - scroll_bottom - touch_bottom));
  }
#if defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_FLINT)
  if (s_tts_control_layer) {
    bool show_tts_control = new_state == STATE_RESPONSE && !s_paper_reading_title[0] && !s_tts_player_visible;
#if PBL_API_EXISTS(touch_service_subscribe)
    show_tts_control = show_tts_control && s_touch_enabled;
#else
    show_tts_control = false;
#endif
    layer_set_hidden(s_tts_control_layer, !show_tts_control);
    layer_mark_dirty(s_tts_control_layer);
  }
#endif

  switch (new_state) {
    case STATE_IDLE_NO_KEY:
    case STATE_IDLE_READY:
      s_logo_morph = 0;       // 重置为完整 Wi logo
      s_heartbeat = 0;        // 确保静态起步
      s_pulse_frame = 0;      // 重置脉冲帧计数（防中途打断后残留）
      schedule_pulse();
      break;
    case STATE_RECORDING:
    case STATE_SENDING:
    case STATE_THINKING:
      start_anim();
      break;

    case STATE_REVIEW: {
      text_layer_set_text_color(s_question_display_layer, GColorDarkGray);
      text_layer_set_text(s_question_display_layer, "");
      text_layer_set_text(s_reply_layer,
                          s_pending_question ? s_pending_question : "");
      layer_set_frame(text_layer_get_layer(s_reply_layer),
                      reply_text_frame(4));
      GSize review_size = text_layer_get_content_size(s_reply_layer);
      int visible_h = layer_get_bounds(
          scroll_layer_get_layer(s_scroll_layer)).size.h;
      s_response_content_h = review_size.h + 12;
      if (s_response_content_h < visible_h)
        s_response_content_h = visible_h;
      scroll_layer_set_content_size(
          s_scroll_layer,
          GSize(response_text_width(), s_response_content_h));
      scroll_layer_set_content_offset(s_scroll_layer, GPointZero, false);
      s_user_scrolled = false;
      layer_set_hidden(text_layer_get_layer(s_question_display_layer), true);
      break;
    }

    case STATE_SHRINKING:
      s_morph_step = 0;
      s_circle_r = s_circle_r_big;
      s_circle_y = s_circle_y_big;
      {
        const char *title = (s_active_chat_index >= 0 && s_active_chat_index < s_chat_count) ? s_chat_entries[s_active_chat_index].title : "New chat";
        GFont shrink_title_font = fonts_get_system_font(FONT_KEY_GOTHIC_14_BOLD);
        int shrink_title_h = 20;
        if (s_font_size == 2) { shrink_title_font = fonts_get_system_font(FONT_KEY_GOTHIC_24_BOLD); shrink_title_h = 28; }
        else if (s_font_size == 1) { shrink_title_font = fonts_get_system_font(FONT_KEY_GOTHIC_18_BOLD); shrink_title_h = 24; }
        GSize ts = graphics_text_layout_get_content_size(title, shrink_title_font, GRect(0, 0, s_width, shrink_title_h), GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft);
        s_circle_target_x = (s_width - (28 + 5 + ts.w)) / 2 + 14;
      }
      start_anim();
      break;

    case STATE_EXPANDING:
      s_morph_step = 0;
      s_circle_r = CIRCLE_R_SMALL;
      s_circle_y = CIRCLE_Y_SMALL;
      start_anim();
      break;

    case STATE_RESPONSE:
      // 回复界面用深色文字（白底）
      text_layer_set_text_color(s_question_display_layer, GColorDarkGray);
      text_layer_set_text(s_question_display_layer, "");
      layer_set_hidden(text_layer_get_layer(s_question_display_layer), true);
      {
        int scroll_top = reply_scroll_top();
        int reply_y = paper_reply_y();
        layer_set_frame(text_layer_get_layer(s_reply_layer),
                        reply_text_frame(reply_y));
        s_response_content_h = s_height - scroll_top;
        scroll_layer_set_content_size(
            s_scroll_layer,
            GSize(response_text_width(), s_response_content_h));
        scroll_layer_set_content_offset(s_scroll_layer, GPointZero, false);
      }
      s_user_scrolled = false;
      update_response_text();
      break;

    default:
      break;
  }

  // SENDING 状态注册延迟
  if (new_state == STATE_SENDING) {
    app_timer_register(300, sending_done_timer, NULL);
    // 启动 THINKING 超时（从 SENDING 开始算）
    if (s_thinking_timeout) app_timer_cancel(s_thinking_timeout);
    s_thinking_timeout = app_timer_register(THINKING_TIMEOUT_MS, thinking_timeout_handler, NULL);
  }

  // 收到回复后取消超时
  if (new_state == STATE_SHRINKING || new_state == STATE_RESPONSE ||
      new_state == STATE_IDLE_READY || new_state == STATE_IDLE_NO_KEY) {
    if (s_thinking_timeout) {
      app_timer_cancel(s_thinking_timeout);
      s_thinking_timeout = NULL;
    }
  }

  layer_mark_dirty(s_canvas_layer);
}

// ═══════════════════════════════════════════════════════════════════════════════
// AppMessage 接收处理
//
// 处理来自手机端的所有消息：
//   READY_STATUS  — API Key 状态（决定 IDLE_NO_KEY / IDLE_READY）
//   CHAT_LIST     — 对话列表数据
//   SWITCH_CHAT   — 当前活跃对话 ID
//   MODEL_NAME    — 模型列表数据
//   REPLY_CHUNK   — AI 回复分块（蓝牙 256 字节限制）
//   REPLY_END     — 回复结束标记
//   REPLY         — 完整回复（兜底）
//   STATUS        — 错误消息
// ═══════════════════════════════════════════════════════════════════════════════
static void release_answered_question(void) {
  if (s_paper_request_failed || !s_pending_question) return;
  if (s_reply_layer && text_layer_get_text(s_reply_layer) == s_pending_question)
    text_layer_set_text(s_reply_layer, "");
  free(s_pending_question);
  s_pending_question = NULL;
  s_paper_can_review_question = false;
}

static void inbox_received(DictionaryIterator *iter, void *context) {
#if defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_FLINT)
  Tuple *tts_stream_t = dict_find(iter, MESSAGE_KEY_TTS_STREAM_ID);
  if (tts_stream_t && tts_wire_u32(tts_stream_t) != s_tts_stream_id) return;
#endif
  Tuple *note_result = dict_find(iter, MESSAGE_KEY_NOTE_ACTION_RESULT);
  if (note_result && note_result->type == TUPLE_CSTRING)
    paper_show_notice(4, note_result->value->cstring);
  Tuple *ready_t = dict_find(iter, MESSAGE_KEY_READY_STATUS);
  if (ready_t) {
    if (persist_exists(PERSIST_KEY_PAPER_THEME_PENDING))
      schedule_foreground_sync(1000);
    if (!s_activity_launch_sent && !s_activity_launch_timer &&
        s_activity_launch_attempts < 4)
      s_activity_launch_timer = app_timer_register(2600, send_activity_launch, NULL);
    // JS 端 sendToWatch({'READY_STATUS': isReady}) 发送小整数，PebbleKit JS 自动编码为 uint8。
    // 用 uint8 读取（与 JS 编码一致），避免 int32 读 4 字节时高 3 字节残留导致误判。
    bool ready = (ready_t->value->uint8 == 1);
    persist_write_bool(PERSIST_KEY_READY, ready);
    if (s_state == STATE_IDLE_NO_KEY || s_state == STATE_IDLE_READY) {
      set_state(ready ? STATE_IDLE_READY : STATE_IDLE_NO_KEY);
      // 必须等本次启动的 AUTO_DICTATION 设置同步完成，不能使用上次持久化值抢跑。
      if (ready && s_auto_dictation_synced) maybe_schedule_auto_dictation();
    }
  }

  bool list_updated = false;

  // 对话列表 "id1|title1\nid2|title2\n..."
  Tuple *list_t = dict_find(iter, MESSAGE_KEY_CHAT_LIST);
  if (list_t) {
    parse_chat_list(list_t->value->cstring);
    list_updated = true;
  }

  // 活跃对话 ID（标记列表中哪个是当前）
  Tuple *active_t = dict_find(iter, MESSAGE_KEY_SWITCH_CHAT);
  if (active_t) {
#if defined(PBL_PLATFORM_EMERY)
    free(s_active_chat_title);
    s_active_chat_title = NULL;
#endif
    const char *aid = active_t->value->cstring;
    s_active_chat_index = -1;
    for (int i = 0; i < s_chat_count; i++) {
      if (strcmp(s_chat_entries[i].id, aid) == 0) {
        s_active_chat_index = i;
        break;
      }
    }
    list_updated = true;
  }

#if defined(PBL_PLATFORM_EMERY)
  Tuple *chat_title_t = dict_find(iter, MESSAGE_KEY_CHAT_TITLE);
  if (chat_title_t && chat_title_t->type == TUPLE_CSTRING) {
    size_t bytes = strlen(chat_title_t->value->cstring);
    if (bytes > 192) bytes = 192;
    char *title = malloc(bytes + 1);
    if (title) {
      utf8_safe_copy(title, bytes + 1, chat_title_t->value->cstring);
      free(s_active_chat_title);
      s_active_chat_title = title;
    }
  }
#endif

  Tuple *note_list_t = dict_find(iter, MESSAGE_KEY_NOTE_LIST);
  Tuple *paper_title_t = dict_find(iter, MESSAGE_KEY_NOTE_READING);
  if (paper_title_t) {
    utf8_safe_copy(s_paper_reading_title, sizeof(s_paper_reading_title),
                   paper_title_t->value->cstring);
    s_reply_buf[0] = '\0';
    text_layer_set_text(s_reply_layer, "");
  }
  if (note_list_t) {
    MenuIndex previous_note_selection = { .section = 0, .row = 0 };
    MenuIndex previous_archive_selection = { .section = 0, .row = 0 };
    bool can_reload_notes =
      s_notes_menu_layer && !s_note_actions_visible;
    bool can_reload_archive =
      s_archive_menu_layer && !s_note_actions_visible;
    MenuIndex safe_selection = { .section = 0, .row = 0 };
    if (can_reload_notes) {
      previous_note_selection =
        menu_layer_get_selected_index(s_notes_menu_layer);
      // 解析新列表前先把 SDK 内部索引移到旧列表一定存在的安全行。
      // 删除最后一项时，新行数会减少；如果带着旧索引 reload，部分 Pebble
      // 固件会在 draw_row 前直接越界。
      menu_layer_set_selected_index(s_notes_menu_layer, safe_selection,
                                    MenuRowAlignNone, false);
    }
    if (can_reload_archive) {
      previous_archive_selection =
        menu_layer_get_selected_index(s_archive_menu_layer);
      menu_layer_set_selected_index(s_archive_menu_layer, safe_selection,
                                    MenuRowAlignNone, false);
    }
    parse_note_list(note_list_t->value->cstring);
    if (can_reload_notes) {
      menu_layer_reload_data(s_notes_menu_layer);
      uint16_t rows = previous_note_selection.section == 0 ?
        (s_note_active_count > 0 ? s_note_active_count : 1) : 1;
      if (previous_note_selection.row >= rows)
        previous_note_selection.row = rows - 1;
      menu_layer_set_selected_index(s_notes_menu_layer,
                                    previous_note_selection,
                                    MenuRowAlignNone, false);
    }
    if (can_reload_archive) {
      menu_layer_reload_data(s_archive_menu_layer);
      uint16_t archive_rows =
        (s_note_count - s_note_active_count) > 0 ?
          (s_note_count - s_note_active_count) : 1;
      if (previous_archive_selection.row >= archive_rows)
        previous_archive_selection.row = archive_rows - 1;
      menu_layer_set_selected_index(s_archive_menu_layer,
                                    previous_archive_selection,
                                    MenuRowAlignNone, false);
    }
    s_notes_list_dirty = s_notes_menu_layer && !can_reload_notes;
    s_archive_list_dirty = s_archive_menu_layer && !can_reload_archive;
  }
  Tuple *note_wakeup_t = dict_find(iter, MESSAGE_KEY_NOTE_WAKEUP);
  if (!s_startup_message_guard &&
      note_wakeup_t && note_wakeup_t->type == TUPLE_CSTRING)
    schedule_note_wakeup(note_wakeup_t->value->cstring);
  Tuple *sync_wakeup_t = dict_find(iter, MESSAGE_KEY_SYNC_WAKEUP);
  if (!s_startup_message_guard &&
      sync_wakeup_t && sync_wakeup_t->type == TUPLE_CSTRING)
    schedule_sync_wakeup(sync_wakeup_t->value->cstring);
  Tuple *sync_status_t = dict_find(iter, MESSAGE_KEY_SYNC_STATUS);
  if (sync_status_t && sync_status_t->type == TUPLE_CSTRING) {
    utf8_safe_copy(s_sync_status, sizeof(s_sync_status),
                   sync_status_t->value->cstring);
    if (s_canvas_layer) layer_mark_dirty(s_canvas_layer);
    if (s_sync_wakeup_launch &&
        (s_sync_status[0] == '\0' ||
         strncmp(s_sync_status, "Set up Todoist", 15) == 0 ||
         strncmp(s_sync_status, "Synced Todoist", 14) == 0 ||
         strncmp(s_sync_status, "Todoist offline", 15) == 0 ||
         strncmp(s_sync_status, "Todoist failed", 14) == 0)) {
      s_sync_wakeup_launch = false;
      app_timer_register(1800, delayed_pop_timer, NULL);
    }
  }
  Tuple *theme_t = dict_find(iter, MESSAGE_KEY_THEME_COLOR);
  if (theme_t && !persist_exists(PERSIST_KEY_PAPER_THEME_PENDING)) {
    int value = (int)theme_t->value->int32;
    if (value < -1 || value >= FILL_PALETTE_SIZE) value = -1;
    s_theme_color = value;
    persist_write_int(PERSIST_KEY_THEME_COLOR, s_theme_color);
    paper_theme_refresh();
  }
  Tuple *controls_t = dict_find(iter, MESSAGE_KEY_CONTROLS_VISIBLE);
  if (controls_t) {
    s_controls_visible = controls_t->value->uint8 == 1;
    persist_write_int(PERSIST_KEY_CONTROLS_VISIBLE, s_controls_visible);
    if (s_menu_layer) {
      MenuIndex safe_selection = { .section = 0, .row = 0 };
      menu_layer_set_selected_index(s_menu_layer, safe_selection,
                                    MenuRowAlignNone, false);
      menu_layer_reload_data(s_menu_layer);
    }
  }

  if (list_updated) {
    layer_mark_dirty(s_canvas_layer);
    if (s_menu_layer) {
      menu_layer_reload_data(s_menu_layer);
    }
  }

  // 模型列表 "idx|model1\nmodel2\nmodel3"
  Tuple *model_t = dict_find(iter, MESSAGE_KEY_MODEL_NAME);
  if (model_t) {
    parse_model_list(model_t->value->cstring);
    layer_mark_dirty(s_canvas_layer);
    if (s_menu_layer) {
      menu_layer_reload_data(s_menu_layer);
    }
    if (s_model_menu_layer) {
      menu_layer_reload_data(s_model_menu_layer);
    }
  }

  // 字体大小设置 (0=Normal, 1=Large, 2=Extra Large)
  Tuple *font_size_t = dict_find(iter, MESSAGE_KEY_FONT_SIZE);
  if (font_size_t) {
    s_font_size = font_size_t->value->uint8;
    if (s_font_size > 2) s_font_size = 0;
    persist_write_int(PERSIST_KEY_FONT_SIZE, s_font_size);
    apply_font_settings();
  }

  // 加粗设置 (0=不加粗, 1=加粗)
  Tuple *font_bold_t = dict_find(iter, MESSAGE_KEY_FONT_BOLD);
  if (font_bold_t) {
    s_font_bold = font_bold_t->value->uint8 ? 1 : 0;
    persist_write_int(PERSIST_KEY_FONT_BOLD, s_font_bold);
    apply_font_settings();
  }

  // 禁用彩蛋设置 (0=启用, 1=禁用)
  Tuple *disable_surprise_t = dict_find(iter, MESSAGE_KEY_DISABLE_SURPRISE);
  if (disable_surprise_t) {
    s_disable_surprise = disable_surprise_t->value->uint8 ? 1 : 0;
    persist_write_int(PERSIST_KEY_DISABLE_SURPRISE, s_disable_surprise);
  }

  // 健康数据开关 (0=关闭, 1=开启)
  Tuple *health_enabled_t = dict_find(iter, MESSAGE_KEY_HEALTH_ENABLED);
  if (health_enabled_t) {
    s_health_enabled = health_enabled_t->value->uint8 ? 1 : 0;
    persist_write_int(PERSIST_KEY_HEALTH_ENABLED, s_health_enabled);
  }

  Tuple *auto_dictation_t = dict_find(iter, MESSAGE_KEY_AUTO_DICTATION);
  if (auto_dictation_t) {
    s_auto_dictation_synced = true;
    s_auto_dictation = auto_dictation_t->value->uint8 ? 1 : 0;
    persist_write_int(PERSIST_KEY_AUTO_DICTATION, s_auto_dictation);
    if (!s_auto_dictation && !s_force_launch_dictation &&
        s_auto_dictation_timer) {
      app_timer_cancel(s_auto_dictation_timer);
      s_auto_dictation_timer = NULL;
    } else {
      maybe_schedule_auto_dictation();
    }
  }

  Tuple *health_days_t = dict_find(iter, MESSAGE_KEY_HEALTH_DAYS);
  if (health_days_t) {
    int days = (int)health_days_t->value->uint8;
    s_health_days = (days == 1 || days == 3 || days == 7) ? days : 7;
    persist_write_int(PERSIST_KEY_HEALTH_DAYS, s_health_days);
  }
  Tuple *health_sleep_t = dict_find(iter, MESSAGE_KEY_HEALTH_SLEEP);
  if (health_sleep_t) {
    s_health_sleep = health_sleep_t->value->uint8 ? 1 : 0;
    persist_write_int(PERSIST_KEY_HEALTH_SLEEP, s_health_sleep);
  }
  Tuple *duo_tts_t = dict_find(iter, MESSAGE_KEY_DUO_TTS_ENABLED);
  if (duo_tts_t) {
    s_duo_tts_enabled = duo_tts_t->value->uint8 ? 1 : 0;
    persist_write_int(PERSIST_KEY_DUO_TTS, s_duo_tts_enabled);
  }

  // 联网搜索开关 (0=关闭, 1=开启，默认开，仅 OpenRouter 生效由 JS 端判断)
  Tuple *web_search_t = dict_find(iter, MESSAGE_KEY_WEB_SEARCH_ENABLED);
  if (web_search_t) {
    s_web_search = web_search_t->value->uint8 ? 1 : 0;
    persist_write_int(PERSIST_KEY_WEB_SEARCH, s_web_search);
    if (s_menu_layer) menu_layer_reload_data(s_menu_layer);
  }

  // 用户问题（切换对话时由 JS 发来的历史问题）
  Tuple *history_result_t = dict_find(iter, MESSAGE_KEY_HISTORY_TURN_RESULT);
  if (history_result_t) {
    int requested = history_result_t->value->int32;
    if (s_history_request_timeout) {
      app_timer_cancel(s_history_request_timeout);
      s_history_request_timeout = NULL;
    }
    s_history_request_pending = false;
    if (requested >= 0 && requested == s_history_requested_offset) {
      s_history_turn_offset = requested;
      s_history_response_incoming = true;
    } else {
      APP_LOG(APP_LOG_LEVEL_INFO, "History turn unavailable: requested=%d",
              requested);
      vibes_double_pulse();
    }
    s_history_requested_offset = -1;
  }

  Tuple *user_q_t = dict_find(iter, MESSAGE_KEY_USER_QUESTION);
  if (user_q_t) {
    utf8_safe_copy(s_question_display, sizeof(s_question_display), "You: ");
    utf8_safe_append(s_question_display, sizeof(s_question_display), user_q_t->value->cstring);
    // 为新内容做准备：清空回复缓冲区，如果已在 RESPONSE 则重置布局
    s_reply_buf[0] = '\0';
    // A normal fresh response (or chat switch) always becomes the newest
    // turn. A history result has already set the requested relative offset.
    if (!s_history_request_pending && !s_history_response_incoming) {
      s_history_turn_offset = 0;
    }
    if (s_state == STATE_RESPONSE) {
      set_state(STATE_RESPONSE);
    }
  }

  Tuple *reply_t = dict_find(iter, MESSAGE_KEY_REPLY);
  Tuple *reply_chunk_t = dict_find(iter, MESSAGE_KEY_REPLY_CHUNK);
  Tuple *reply_end_t = dict_find(iter, MESSAGE_KEY_REPLY_END);

  if (reply_chunk_t) {
    s_paper_receiving = true;
    if (s_state == STATE_SENDING || s_state == STATE_THINKING) {
      s_reply_buf[0] = '\0';
      set_state(STATE_SHRINKING);
    } else if (s_state == STATE_IDLE_READY ||
               (s_state == STATE_IDLE_NO_KEY && s_paper_reading_title[0])) {
      // 历史加载：跳过动画直接进入回复页面
      s_reply_buf[0] = '\0';
      set_state(STATE_RESPONSE);
    }
    utf8_safe_append(s_reply_buf, sizeof(s_reply_buf), reply_chunk_t->value->cstring);
    if (s_state == STATE_RESPONSE) {
      update_response_text();
    }
  } else if (reply_end_t) {
    release_answered_question();
    s_paper_receiving = false;
    layer_mark_dirty(s_canvas_layer);
    if (s_state == STATE_THINKING || s_state == STATE_SENDING) {
      set_state(STATE_SHRINKING);
    }
    s_history_response_incoming = false;
  } else if (reply_t) {
    release_answered_question();
    s_paper_receiving = false;
    utf8_safe_copy(s_reply_buf, sizeof(s_reply_buf), reply_t->value->cstring);
    if (s_state == STATE_THINKING || s_state == STATE_SENDING) {
      // 缩小动画 → RESPONSE
      set_state(STATE_SHRINKING);
    } else if (s_state == STATE_RESPONSE) {
      update_response_text();
    }
  }

  Tuple *status_t = dict_find(iter, MESSAGE_KEY_STATUS);
  if (status_t && !reply_t && !reply_chunk_t) {
#if defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_FLINT)
    // TTS 失败回传的 STATUS：清理 TTS 状态，不污染回复内容。
    // 区分 TTS 错误与普通错误：JS 端 TTS 错误的 STATUS 文本以 "TTS" 开头
    // （如 "TTS error: HTTP 403"、"TTS: API key invalid"、"No TTS API key" 等）。
    // 非前缀的 STATUS（如后台同步错误）即使在 TTS 播放中到达也不应误停 TTS。
    const char *status_msg = status_t->value->cstring;
    bool is_tts_error = (strncmp(status_msg, "TTS", 3) == 0 ||
                         strncmp(status_msg, "No TTS", 6) == 0);
    if (is_tts_error && (s_tts_playing || s_tts_loading)) {
      tts_stop_with_reason(TD_PHONE_ERROR);
      return;
    }
#endif
    bool request_error = s_state == STATE_THINKING || s_state == STATE_SENDING;
    // C2 fix: 追加错误信息前检查剩余空间，防止逼近缓冲区上限
    size_t remaining = sizeof(s_reply_buf) - strlen(s_reply_buf) - 1;
    if (strlen(s_reply_buf) > 0 && remaining > 12) {
      strncat(s_reply_buf, "\n[Err]: ", remaining);
      remaining = sizeof(s_reply_buf) - strlen(s_reply_buf) - 1;
      if (remaining > 0) {
        strncat(s_reply_buf, status_t->value->cstring, remaining);
      }
    } else if (strlen(s_reply_buf) == 0) {
      utf8_safe_copy(s_reply_buf, sizeof(s_reply_buf), status_t->value->cstring);
    }
    
    // 如果还没进入文字界面，提前进入
    if (s_state == STATE_THINKING || s_state == STATE_SENDING) {
      set_state(STATE_SHRINKING);
    } else if (s_state == STATE_RESPONSE) {
      update_response_text();
    }
    if (request_error) {
      s_paper_request_failed = true;
      s_paper_receiving = false;
      paper_show_notice(2, status_t->value->cstring);
    }
  }

#if defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_FLINT)
  Tuple *tts_format_t = dict_find(iter, MESSAGE_KEY_TTS_FORMAT);
  if (tts_format_t) {
#if defined(PBL_PLATFORM_EMERY)
    s_tts_feedback_flags |= 1;
    tts_repair_feedback(false);
#endif
#if defined(PBL_PLATFORM_EMERY)
    s_tts_high_quality = tts_format_t->value->uint8 == 1;
#else
    s_tts_high_quality = false;
#endif
    APP_LOG(APP_LOG_LEVEL_INFO, "TTS format hq=%d high=%lu low=%lu",
            (int)s_tts_high_quality,
            (unsigned long)tts_pause_high_watermark(),
            (unsigned long)tts_resume_low_watermark());
  }

  // TTS 音频分块（raw 8bit PCM 字节）
  Tuple *tts_chunk_t = dict_find(iter, MESSAGE_KEY_TTS_CHUNK);
  if (tts_chunk_t) {
    // Session-active 守卫：只有正在播放或加载中才接受音频 chunk。
    // tts_stop/tts_cancel_remote 后蓝牙管道里仍可能有在途 chunk 到达，
    // 不加守卫会无条件复活 s_tts_playing=true 并把旧音频推入已清空的缓冲，
    // 导致按钮瘫痪（30s watchdog 才恢复）或新 session 音频污染。
    if (!s_tts_playing && !s_tts_loading) {
      APP_LOG(APP_LOG_LEVEL_WARNING, "TTS chunk dropped: no active session");
    } else {
      // 首个音频块到达：清除加载提示，恢复原标题
      if (s_tts_loading) {
        s_tts_loading = false;
        layer_mark_dirty(s_canvas_layer);
        if (s_tts_control_layer) layer_mark_dirty(s_tts_control_layer);
      }
      uint16_t skip = 0;
      Tuple *offset = dict_find(iter, MESSAGE_KEY_TTS_OFFSET);
      if (offset) {
        uint32_t at = tts_wire_u32(offset);
        if (at > s_tts_received_bytes) { tts_repair_feedback(true); return; } // Never append a hole.
        uint32_t overlap = s_tts_received_bytes - at;
        if (overlap >= tts_chunk_t->length) { tts_repair_feedback(false); return; } // Late duplicate.
        skip = (uint16_t)overlap;
      }
      uint32_t received_before = s_tts_received_bytes;
      tts_push(tts_chunk_t->value->data + skip, tts_chunk_t->length - skip);
#if defined(PBL_PLATFORM_EMERY)
      if (s_tts_received_bytes > received_before) {
        s_tts_feedback_rx_tick = tts_repair_clock();
        if (s_tts_feedback_flags & 4) {
          s_tts_feedback_flags &= ~4;
          if (s_canvas_layer) layer_mark_dirty(s_canvas_layer);
        }
      }
#endif
      tts_repair_feedback(s_tts_received_bytes == received_before);
      // 首次开播攒足约 1s；中途 underrun 后只需约 0.5s 即可恢复。
      uint32_t start_threshold = s_tts_started_playback ? TTS_RESTART_THRESHOLD : TTS_START_THRESHOLD;
      if (s_tts_count >= start_threshold) {
        tts_start_playback();
      }
      tts_reset_watchdog();  // 收到数据，重置看门狗
    }
  }

  // 单句结束标记：只重置看门狗，不绕过开播阈值。
  // TTS_END 是每一句的边界，不代表整段 TTS 已全部到达；如果这里立即开播，
  // 第一句较短时会用很小的缓冲启动，后续蓝牙抖动就会表现成“几个字一个大空洞”。
  // 真正的流尾由 TTS_DONE 处理，届时即使不足 START_THRESHOLD 也会开播冲尾料。
  Tuple *tts_end_t = dict_find(iter, MESSAGE_KEY_TTS_END);
  if (tts_end_t) {
    // 句间会等下一句 TTS API 往返，期间无 chunk 到达。重置看门狗避免误超时。
    if (s_tts_playing || s_tts_loading) {
      tts_reset_watchdog();
    }
    if (s_tts_count >= TTS_START_THRESHOLD) {
      tts_start_playback();
    }
  }

  // TTS 全部朗读结束（所有句子发完）。
  // L1 修复：若缓冲还有未播数据，只标记 all_sent，不立即置 playing=false，
  // 让播放定时器排空后由 close callback 置 false——避免末段 SELECT 停止失效、音频渗入下一状态。
  // 若缓冲已空（短回复或播放赶上了），直接置 false。
  Tuple *tts_done_t = dict_find(iter, MESSAGE_KEY_TTS_DONE);
  if (tts_done_t) {
    Tuple *end_offset = dict_find(iter, MESSAGE_KEY_TTS_OFFSET);
    if (end_offset && tts_wire_u32(end_offset) > s_tts_received_bytes) {
      tts_repair_feedback(true);
      return;
    }
#if defined(PBL_PLATFORM_EMERY)
    s_tts_feedback_flags |= 2;
    tts_repair_feedback(false);
#endif
    if (s_tts_watchdog_timer) {
      app_timer_cancel(s_tts_watchdog_timer);
      s_tts_watchdog_timer = NULL;
    }
    if (s_tts_count > 0) {
      // 还有未播数据：标记等排空，保持 playing=true 让停止手势有效
      s_tts_all_sent = true;
      // 关键：唤醒播放定时器。新逻辑下缓冲不足一帧时不写半帧、靠 20ms 重试等数据；
      // 若此刻定时器未在跑（例如末句短、从未达到 6000B 开播阈值，或上一个 TTS_END 被丢），
      // 仅置 all_sent 不会触发播放，尾料会卡在缓冲里。这里显式开播兜底。
      tts_start_playback();
    } else {
      // 已播完：直接结束
      tts_diag_finish(TD_COMPLETE);
      s_tts_playing = false;
      s_tts_loading = false;
      s_tts_all_sent = false;
      s_tts_started_playback = false;
      layer_mark_dirty(s_canvas_layer);
      if (s_tts_control_layer) layer_mark_dirty(s_tts_control_layer);
      if (!s_speaker_open && !s_tts_playback_timer &&
          s_tts_pending_write_offset >= s_tts_pending_write_len)
        tts_release_buffers();
      tts_player_set_visible(false);
    }
  }
#endif
}

static void inbox_dropped(AppMessageResult reason, void *ctx) {
  APP_LOG(APP_LOG_LEVEL_ERROR, "Dropped: %d", (int)reason);
}

static void outbox_sent(DictionaryIterator *iter, void *ctx) {
  APP_LOG(APP_LOG_LEVEL_DEBUG, "Sent OK");
  Tuple *theme = dict_find(iter, MESSAGE_KEY_THEME_COLOR);
  if (theme && theme->value->int32 == s_theme_color)
    persist_delete(PERSIST_KEY_PAPER_THEME_PENDING);
  if (dict_find(iter, MESSAGE_KEY_LAUNCH_CONTEXT) &&
      !dict_find(iter, MESSAGE_KEY_QUESTION))
    s_activity_launch_sent = true;
  Tuple *note_command = dict_find(iter, MESSAGE_KEY_NOTE_COMMAND);
  if (note_command && strcmp(note_command->value->cstring,
                             s_pending_note_command) == 0) {
    persist_delete(PERSIST_KEY_NOTE_COMMAND);
    s_pending_note_command[0] = '\0';
  }
}

static void outbox_failed(DictionaryIterator *iter, AppMessageResult reason, void *ctx) {
  APP_LOG(APP_LOG_LEVEL_ERROR, "Send fail: %d", (int)reason);
  if (dict_find(iter, MESSAGE_KEY_THEME_COLOR)) {
    schedule_foreground_sync(5000);
    return;
  }
  if (dict_find(iter, MESSAGE_KEY_LAUNCH_CONTEXT) &&
      !dict_find(iter, MESSAGE_KEY_QUESTION)) {
    if (!s_activity_launch_timer && s_activity_launch_attempts < 4)
      s_activity_launch_timer = app_timer_register(1000, send_activity_launch, NULL);
    return;
  }
  if (dict_find(iter, MESSAGE_KEY_SYNC_WAKEUP)) {
    schedule_foreground_sync(FOREGROUND_SYNC_RETRY_MS);
    return;
  }
  if (dict_find(iter, MESSAGE_KEY_NOTE_COMMAND)) {
    if (!s_note_command_timer)
      s_note_command_timer =
        app_timer_register(1500, send_queued_note_command, NULL);
    return;
  }
  // 问答路径：发送失败回退到就绪
  if (s_state == STATE_SENDING || s_state == STATE_THINKING) {
    snprintf(s_reply_buf, sizeof(s_reply_buf), "Send failed. Try again.");
    text_layer_set_text(s_reply_layer, s_reply_buf);
    set_state(STATE_SHRINKING);
    s_paper_request_failed = true;
    paper_show_notice(2, "Phone not connected. Your question is kept.");
    return;
  }
#if defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_FLINT)
  Tuple *tts_pause_t = dict_find(iter, MESSAGE_KEY_TTS_PAUSE);
  Tuple *tts_resume_t = dict_find(iter, MESSAGE_KEY_TTS_RESUME);
  if (tts_pause_t || tts_resume_t) {
    bool pause = (tts_pause_t != NULL);
    APP_LOG(APP_LOG_LEVEL_WARNING, "TTS flow %s failed, retrying", pause ? "PAUSE" : "RESUME");
    tts_schedule_flow_retry(pause);
    return;
  }

  // TTS_REQUEST 异步发送失败：清理 TTS 状态，防止 s_tts_playing 卡死导致按钮瘫痪。
  // Only failure of the start request may stop the active stream. A late
  // failure from another control packet must not cancel ongoing playback.
  if (dict_find(iter, MESSAGE_KEY_TTS_REQUEST) &&
      (s_tts_playing || s_tts_loading)) {
    tts_stop_with_reason(TD_REQUEST_FAILED);
    tts_cancel_remote();  // 通知 JS 停止发送残余 chunk
    vibes_double_pulse();
  }
#endif
}

// ═══════════════════════════════════════════════════════════════════════════════
// 按钮交互
//
// SELECT 短按：IDLE_READY → 语音输入 / RESPONSE → 回到大圆
// SELECT 长按：新建对话
// UP 短按：RESPONSE → 向上滚动 / 其他 → 打开对话列表菜单
// UP 长按：始终打开对话列表菜单
// DOWN 短按：RESPONSE → 向下滚动 / 其他 → 打开对话列表菜单
// DOWN 长按：彩蛋（随机发送预设问题）
// ═══════════════════════════════════════════════════════════════════════════════
static void leave_response(bool continue_dictation) {
  if (s_state != STATE_RESPONSE) return;
#if defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_FLINT)
  if (s_tts_playing || s_tts_loading) {
    tts_stop_with_reason(TD_NAVIGATION);
    tts_cancel_remote();
  }
#endif
  s_expand_starts_dictation = continue_dictation;
  set_state(STATE_EXPANDING);
}

static void select_handler(ClickRecognizerRef r, void *ctx) {
#if PBL_API_EXISTS(touch_service_subscribe)
  home_drag_cancel();
#endif
#if defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_FLINT)
  // TTS 播放中 → 短按 SELECT 停止朗读
  if (s_tts_playing) {
    tts_stop_with_reason(TD_USER);
    tts_cancel_remote();  // 通知 JS 停止发送
    return;
  }
#endif
  if (s_state == STATE_IDLE_READY) {
    s_dictation_interrupt_retry_used = false;
    start_dictation_if_possible();
  } else if (s_state == STATE_REVIEW) {
    send_pending_question();
  } else if (s_state == STATE_RESPONSE) {
    if (s_paper_reading_title[0]) {
      for (int i = 0; i < s_note_count; i++) {
        if (strcmp(s_note_entries[i].id, s_paper_read_note_id) == 0) {
          s_selected_note_index = i;
          show_note_actions();
          return;
        }
      }
      show_notes();
      return;
    }
    // 短按回复界面：回到大圆（可继续追问）
    leave_response(true);
  }
}

// 长按 SELECT：开新对话
// 保护：已经是空白新对话状态时不重复触发，防止手欠乱点
static void select_long_handler(ClickRecognizerRef r, void *ctx) {
  // 处理中不允许操作
  if (s_state == STATE_SENDING || s_state == STATE_THINKING ||
      s_state == STATE_SHRINKING || s_state == STATE_EXPANDING) {
    vibes_double_pulse();
    return;
  }
#if defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_FLINT)
  if (s_tts_playing) { tts_stop_with_reason(TD_USER); tts_cancel_remote(); vibes_double_pulse(); return; }
#endif

  if (s_state == STATE_IDLE_READY || s_state == STATE_RESPONSE) {
    // 保护：仅在当前已经是空白新对话时才阻止重复创建
    bool already_new = (s_state == STATE_IDLE_READY
                        && s_reply_buf[0] == '\0'
                        && s_question_display[0] == '\0'
                        && s_active_chat_index >= 0
                        && s_active_chat_index < s_chat_count
                        && strncmp(s_chat_entries[s_active_chat_index].title, "New chat", 8) == 0);
    if (already_new) {
      vibes_double_pulse();  // 已经是空白新对话，提示用户无需操作
      return;
    }

    vibes_short_pulse();

    // 通知手机清空历史
    DictionaryIterator *iter;
    if (app_message_outbox_begin(&iter) == APP_MSG_OK) {
      dict_write_uint8(iter, MESSAGE_KEY_NEW_CHAT, 1);
      app_message_outbox_send();
    }

    // 清空手表端显示
    s_reply_buf[0] = '\0';
    s_question_display[0] = '\0';
    text_layer_set_text(s_reply_layer, "");
    text_layer_set_text(s_question_display_layer, "");
    set_state(STATE_IDLE_READY);
  }
}


// ── 导航与配置 ─────────────────────────────────────────────────────────────────
static void scroll_response_by(int dy) {
  if ((s_state != STATE_RESPONSE && s_state != STATE_REVIEW) ||
      !s_scroll_layer) return;

  s_user_scrolled = true;  // 用户手动滚动后停止自动滚到顶部

  GRect viewport = layer_get_bounds(scroll_layer_get_layer(s_scroll_layer));
  int visible_h = viewport.size.h;
  if (s_response_content_h < visible_h) {
    s_response_content_h = visible_h;
  }

  int min_y = visible_h - s_response_content_h;
  if (min_y > 0) min_y = 0;

  GPoint offset = scroll_layer_get_content_offset(s_scroll_layer);
  offset.y += dy;
  if (offset.y > 0) offset.y = 0;
  if (offset.y < min_y) offset.y = min_y;

  bool animated = true;
#if defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_FLINT)
  // 播放 TTS 时 speaker pump/AppMessage 已经在高频跑；ScrollLayer 动画会再叠一组内部定时器。
  // 这里改成立即跳转，保留翻页能力，同时避开播放中动画滚动导致的偶发崩溃。
  if (s_tts_playing || s_tts_loading) {
    animated = false;
  }
#endif
  scroll_layer_set_content_offset(s_scroll_layer, offset, animated);
  layer_mark_dirty(s_canvas_layer);
}

static int16_t reply_scroll_min_offset(void) {
  if (!s_scroll_layer) return 0;
  int16_t visible_h =
    layer_get_bounds(scroll_layer_get_layer(s_scroll_layer)).size.h;
  int16_t min_y = (int16_t)(visible_h - s_response_content_h);
  return min_y < 0 ? min_y : 0;
}

static void history_request_timeout(void *data) {
  s_history_request_timeout = NULL;
  if (!s_history_request_pending) return;
  APP_LOG(APP_LOG_LEVEL_WARNING, "History turn request timed out");
  s_history_request_pending = false;
  s_history_requested_offset = -1;
  vibes_double_pulse();
}

static void request_history_turn(int offset) {
  if (s_paper_reading_title[0]) return;
  if (offset < 0 || offset > 9 || s_history_request_pending ||
      s_state != STATE_RESPONSE) {
    return;
  }
#if defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_FLINT)
  if (s_tts_playing || s_tts_loading) {
    vibes_double_pulse();
    return;
  }
#endif
  DictionaryIterator *iter;
  AppMessageResult result = app_message_outbox_begin(&iter);
  if (result != APP_MSG_OK) {
    APP_LOG(APP_LOG_LEVEL_WARNING, "History turn outbox unavailable: %d",
            (int)result);
    vibes_double_pulse();
    return;
  }
  dict_write_int32(iter, MESSAGE_KEY_HISTORY_TURN, offset);
  result = app_message_outbox_send();
  if (result != APP_MSG_OK) {
    APP_LOG(APP_LOG_LEVEL_WARNING, "History turn send failed: %d", (int)result);
    vibes_double_pulse();
    return;
  }
  s_history_requested_offset = offset;
  s_history_request_pending = true;
  if (s_history_request_timeout)
    app_timer_cancel(s_history_request_timeout);
  s_history_request_timeout = app_timer_register(
    HISTORY_REQUEST_TIMEOUT_MS, history_request_timeout, NULL);
  // A single light confirmation is enough; navigation itself does not use the
  // noisy menu-style vibration.
  vibes_short_pulse();
}

// UP 短按：在回复状态向上滚动；其他状态打开菜单
static void up_handler(ClickRecognizerRef r, void *ctx) {
#if defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_FLINT)
  if (s_tts_player_visible) { volume_apply(s_tts_volume + TTS_VOLUME_STEP); return; }
#endif
#if PBL_API_EXISTS(touch_service_subscribe)
  home_drag_cancel();
#endif
  if (s_state == STATE_RESPONSE || s_state == STATE_REVIEW) {
    scroll_response_by(60);
  } else {
    show_chat_list();
  }
}

// UP 长按：始终打开菜单
static void up_long_handler(ClickRecognizerRef r, void *ctx) {
#if defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_FLINT)
  if (s_tts_playing || s_tts_loading) {
    vibes_double_pulse();
    return;
  }
#endif
  show_chat_list();
}

// DOWN 短按：回复页面向下滚动 60px，其他状态打开菜单
static void down_handler(ClickRecognizerRef r, void *ctx) {
#if defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_FLINT)
  if (s_tts_player_visible) { volume_apply(s_tts_volume - TTS_VOLUME_STEP); return; }
#endif
#if PBL_API_EXISTS(touch_service_subscribe)
  home_drag_cancel();
#endif
  if (s_state == STATE_REVIEW) {
    text_layer_set_text(s_reply_layer, "");
    if (s_pending_question) {
      free(s_pending_question);
      s_pending_question = NULL;
    }
    s_dictation_interrupt_retry_used = false;
    set_state(STATE_IDLE_READY);
    start_dictation_if_possible();
  } else if (s_state == STATE_RESPONSE) {
    scroll_response_by(-60);
  } else {
    show_notes();
  }
}

static void back_handler(ClickRecognizerRef r, void *ctx) {
#if defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_FLINT)
  if (s_tts_player_visible) { tts_stop_with_reason(TD_USER); tts_cancel_remote(); return; }
#endif
#if PBL_API_EXISTS(touch_service_subscribe)
  if (s_home_navigation_timer) { home_drag_cancel(); return; }
#endif
  if (s_state == STATE_RESPONSE) {
    // A reply is a root-level detail view. Back always returns to the static
    // Wi Home, regardless of whether Menu was opened earlier.
    leave_response(false);
    return;
  }
  if (s_state == STATE_RECORDING) {
    // The modal Pebble Dictation UI owns cancellation while active.
    return;
  }
  if (s_state == STATE_SENDING || s_state == STATE_THINKING ||
      s_state == STATE_SHRINKING || s_state == STATE_EXPANDING) {
    vibes_double_pulse();
    return;
  }
  if (s_state == STATE_IDLE_NO_KEY || s_state == STATE_IDLE_READY) {
    // Home is the application root: physical BACK exits Wrist AI.
    window_stack_pop(true);
    return;
  }
  if (s_state != STATE_REVIEW) return;
  text_layer_set_text(s_reply_layer, "");
  if (s_pending_question) {
    free(s_pending_question);
    s_pending_question = NULL;
  }
  s_dictation_interrupt_retry_used = false;
  set_state(STATE_IDLE_READY);
  vibes_short_pulse();
}

// DOWN 长按：Emery 上朗读/调节音量 / 其他平台彩蛋功能
static void down_long_handler(ClickRecognizerRef r, void *ctx) {
#if defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_FLINT)
  // 音量现在在 UP 菜单里预先选择，speaker 打开时生效；播放中不做实时重开。
  if (s_tts_playing || s_tts_loading) {
    vibes_double_pulse();
    return;
  }
  // 在 RESPONSE 状态 → 请求朗读当前回复
  if (s_state == STATE_RESPONSE) {
#if defined(PBL_PLATFORM_FLINT)
    if (!s_duo_tts_enabled) {
      vibes_double_pulse();
      return;
    }
#endif
    if (s_paper_reading_title[0]) {
      vibes_double_pulse(); // Note reading must never speak the last AI reply.
      return;
    }
    tts_request();
    return;
  }
#endif

  if (s_disable_surprise) {
    vibes_double_pulse();
    return;
  }
  // 处理中不允许触发彩蛋（含 RECORDING：录音中长按 DOWN 会与 dictation 冲突）
  if (s_state == STATE_RECORDING || s_state == STATE_REVIEW ||
      s_state == STATE_SENDING ||
      s_state == STATE_THINKING ||
      s_state == STATE_SHRINKING || s_state == STATE_EXPANDING) {
    vibes_double_pulse();
    return;
  }

  const char *backdoor_questions[] = {
    "Tell me a random joke. Make it clever or silly, between 80 and 200 characters in the reply.",
    "Give me a quick recipe for a random dish. Keep it under 200 characters, just the key steps.",
    "Share one surprising or little-known fact about anything. Keep it under 180 characters.",
    "Ask me a thought-provoking question about life, humanity, or the future. Then give your own short take on it.",
    "Start a random interesting topic — could be history, science, culture, or anything. Keep it to 100-200 characters."
  };

  int idx = rand() % 5;
  const char *q = backdoor_questions[idx];

  snprintf(s_question_display, sizeof(s_question_display), "Surprise: %s", q);
   
  // 读取最新健康数据（仅在用户开启时）
  if (s_health_enabled) {
    read_health_data();
  } else {
    s_step_count = -1;   // 开关关闭：哨兵值
    s_active_minutes = -1;
  }

  DictionaryIterator *iter;
  if (app_message_outbox_begin(&iter) == APP_MSG_OK) {
    dict_write_cstring(iter, MESSAGE_KEY_QUESTION, q);
    if (s_health_enabled) {
      dict_write_int32(iter, MESSAGE_KEY_STEP_COUNT, s_step_count);
      dict_write_int32(iter, MESSAGE_KEY_ACTIVE_MINUTES, s_active_minutes);
      if (s_health_data && s_health_data[0] != '\0')
        dict_write_cstring(iter, MESSAGE_KEY_HEALTH_DATA, s_health_data);
      write_sleep_intervals(iter);
    }
    if (s_launch_context[0] != '\0')
      dict_write_cstring(iter, MESSAGE_KEY_LAUNCH_CONTEXT, s_launch_context);
    app_message_outbox_send();
    vibes_short_pulse();
    set_state(STATE_SENDING);
  } else {
    // 发送失败，清空残留显示
    s_question_display[0] = '\0';
    set_state(STATE_IDLE_READY);
  }
}

// 注册所有按钮事件（长按判定阈值 700ms）
static void click_config(void *ctx) {
  window_single_click_subscribe(BUTTON_ID_SELECT, select_handler);
  window_long_click_subscribe(BUTTON_ID_SELECT, 700, select_long_handler, NULL);
  window_single_click_subscribe(BUTTON_ID_UP, up_handler);
  window_long_click_subscribe(BUTTON_ID_UP, 700, up_long_handler, NULL);
  window_single_click_subscribe(BUTTON_ID_DOWN, down_handler);
  window_long_click_subscribe(BUTTON_ID_DOWN, 700, down_long_handler, NULL);
  window_single_click_subscribe(BUTTON_ID_BACK, back_handler);
}

static void window_load(Window *window) {
  Layer *root = window_get_root_layer(window);
  GRect bounds = layer_get_bounds(root);
  s_width = bounds.size.w;
  s_height = bounds.size.h;
#if PBL_API_EXISTS(touch_service_subscribe)
  // Query before building the layer tree so touch watches start directly in
  // the card layout without a one-frame full-screen flash.
  s_touch_enabled = touch_service_is_enabled();
#endif

  // 动态布局：大圆位置与半径
  s_circle_r_big = s_width / 4;
  s_circle_y_big = s_height / 2 -
#if PBL_API_EXISTS(touch_service_subscribe)
    (s_touch_enabled ? 26 : 10);
#else
    10;
#endif
  // 副标题位置：需要空出 spinner 轨道(r+12) + 点半径(4) + 间距
  //   矩形屏：圆底往下 29px（spinner 最远16px + 13px间距）
  //   圆形屏：圆底往下 22px，圆弧边缘留出左右内边距
  s_subtitle_y = s_circle_y_big + s_circle_r_big + PBL_IF_ROUND_ELSE(22, 31);

  // 动画状态初始化
  s_circle_x = s_width / 2;
  s_circle_r = s_circle_r_big;
  s_circle_y = s_circle_y_big;
  // 收缩动画时的圆心 X：圆形屏居中更协调，方形屏居左
  s_circle_target_x = PBL_IF_ROUND_ELSE(s_width / 2, 24);

  // 初始化随机或 Config 固定主题色。
  srand(time(NULL));
  s_theme_color = persist_exists(PERSIST_KEY_THEME_COLOR) ?
    (int)persist_read_int(PERSIST_KEY_THEME_COLOR) : -1;
  if (s_theme_color < -1 || s_theme_color >= FILL_PALETTE_SIZE)
    s_theme_color = -1;
  s_paper_random_theme = rand() % FILL_PALETTE_SIZE;
  s_paper_accent = s_fill_palette[s_theme_color >= 0 ?
    s_theme_color : s_paper_random_theme];
  s_controls_visible = persist_exists(PERSIST_KEY_CONTROLS_VISIBLE) ?
    (int)persist_read_int(PERSIST_KEY_CONTROLS_VISIBLE) : 1;
  s_controls_visible = s_controls_visible ? 1 : 0;
  s_bg_color = C_BG;
  // 色彩条纹：从随机起点取相邻色，确保配色和谐（步长 2 增加色域跨度）
  int stripe_base = rand() % STRIPE_PALETTE_SIZE;
  for (int i = 0; i < WAVE_LAYERS; i++) {
    s_wave_colors[i] = s_stripe_palette[(stripe_base + i * 2) % STRIPE_PALETTE_SIZE];
  }

  Layer *main_parent = root;

  // Canvas 层
  s_canvas_layer = layer_create(bounds);
  layer_set_update_proc(s_canvas_layer, canvas_draw);
  layer_add_child(main_parent, s_canvas_layer);

  // Scroll 层位于主题标题栏下；扬声器平台再为 TTS 提示保留空间。
  int scroll_top = reply_scroll_top();
  int scroll_x = 0;
  int scroll_w = s_width;
  int scroll_bottom = 0;
#if PBL_API_EXISTS(touch_service_subscribe)
  if (s_touch_enabled) {
    scroll_x = READING_SIDE_INSET;
    scroll_w = response_text_width();
  }
#endif
  s_scroll_layer = scroll_layer_create(
    GRect(scroll_x, scroll_top, scroll_w,
          s_height - scroll_top - scroll_bottom));
  scroll_layer_set_click_config_onto_window(s_scroll_layer, window);
  // 恢复窗口基础点击（覆盖 ScrollLayer 的默认行为以便响应 UP/DOWN）
  window_set_click_config_provider(window, click_config);

  // 禁用 ScrollLayer 上下阴影（dithered shadow）
  scroll_layer_set_shadow_hidden(s_scroll_layer, true);

  layer_add_child(main_parent, scroll_layer_get_layer(s_scroll_layer));

  // 问题显示层 (滚动区顶部)
  s_question_display_layer =
    text_layer_create(question_text_frame(44));
  // C13 fix: 初始颜色用 GColorDarkGray 而非白色，避免白字白底不可见
  text_layer_set_text_color(s_question_display_layer, GColorDarkGray);
  text_layer_set_background_color(s_question_display_layer, GColorWhite);
  text_layer_set_font(s_question_display_layer, fonts_get_system_font(FONT_KEY_GOTHIC_14));
  text_layer_set_text_alignment(s_question_display_layer, PBL_IF_ROUND_ELSE(GTextAlignmentCenter, GTextAlignmentLeft));
  scroll_layer_add_child(s_scroll_layer, text_layer_get_layer(s_question_display_layer));

  // 回复内容层
  s_reply_layer = text_layer_create(reply_text_frame(44));
  text_layer_set_text_color(s_reply_layer, C_TEXT_LIGHT);
  text_layer_set_background_color(s_reply_layer, GColorWhite);
  text_layer_set_font(s_reply_layer, fonts_get_system_font(FONT_KEY_GOTHIC_18));
  text_layer_set_overflow_mode(s_reply_layer, GTextOverflowModeWordWrap);
  text_layer_set_text_alignment(s_reply_layer, PBL_IF_ROUND_ELSE(GTextAlignmentCenter, GTextAlignmentLeft));

  // 圆形屏适配：开启屏幕流式包装以获得更好的显示效果
  #if defined(PBL_ROUND)
  text_layer_enable_screen_text_flow_and_paging(s_reply_layer, 2);
  #endif

  scroll_layer_add_child(s_scroll_layer, text_layer_get_layer(s_reply_layer));

  // 默认隐藏滚动层
  layer_set_hidden(scroll_layer_get_layer(s_scroll_layer), true);

#if defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_FLINT)
#if PBL_API_EXISTS(touch_service_subscribe)
  // A 14px ink icon in the header; top/right glyph margins are both 7px.
  s_tts_control_layer = layer_create(
    GRect(s_width - 28, 0, 28, 28));
  layer_set_update_proc(s_tts_control_layer, tts_control_draw);
  layer_set_hidden(s_tts_control_layer, true);
  layer_add_child(main_parent, s_tts_control_layer);
#endif
#endif

  // 初始化状态位和字体设置
  bool ready = persist_exists(PERSIST_KEY_READY) ? persist_read_bool(PERSIST_KEY_READY) : false;
  s_font_size = persist_exists(PERSIST_KEY_FONT_SIZE) ? (int)persist_read_int(PERSIST_KEY_FONT_SIZE) : 0;
  if (s_font_size > 2) s_font_size = 0;
  s_font_bold = persist_exists(PERSIST_KEY_FONT_BOLD) ? (int)persist_read_int(PERSIST_KEY_FONT_BOLD) : 0;
  s_disable_surprise = persist_exists(PERSIST_KEY_DISABLE_SURPRISE) ? (int)persist_read_int(PERSIST_KEY_DISABLE_SURPRISE) : 0;
  s_health_enabled = persist_exists(PERSIST_KEY_HEALTH_ENABLED) ? (int)persist_read_int(PERSIST_KEY_HEALTH_ENABLED) : 0;
  s_web_search = persist_exists(PERSIST_KEY_WEB_SEARCH) ? (int)persist_read_int(PERSIST_KEY_WEB_SEARCH) : 1;
  s_auto_dictation = persist_exists(PERSIST_KEY_AUTO_DICTATION) ? (int)persist_read_int(PERSIST_KEY_AUTO_DICTATION) : 0;
  s_health_days = persist_exists(PERSIST_KEY_HEALTH_DAYS) ? (int)persist_read_int(PERSIST_KEY_HEALTH_DAYS) : 7;
  if (s_health_days != 1 && s_health_days != 3 && s_health_days != 7) s_health_days = 7;
  s_health_sleep = persist_exists(PERSIST_KEY_HEALTH_SLEEP) ? (int)persist_read_int(PERSIST_KEY_HEALTH_SLEEP) : 1;
  s_duo_tts_enabled = persist_exists(PERSIST_KEY_DUO_TTS) ? (int)persist_read_int(PERSIST_KEY_DUO_TTS) : 0;
#if defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_FLINT)
  // Allocate audio buffers only when the user requests TTS, not on launch.
  s_tts_volume = persist_exists(PERSIST_KEY_TTS_VOLUME) ? (int)persist_read_int(PERSIST_KEY_TTS_VOLUME) : 100;
  s_tts_volume = tts_clamp_volume(s_tts_volume);
#endif
  apply_font_settings();
  set_state(ready ? STATE_IDLE_READY : STATE_IDLE_NO_KEY);
}

static void window_unload(Window *window) {
#if PBL_API_EXISTS(touch_service_subscribe)
  home_drag_cancel();
#endif
  if (s_history_request_timeout) {
    app_timer_cancel(s_history_request_timeout);
    s_history_request_timeout = NULL;
  }
  s_history_request_pending = false;
  s_history_requested_offset = -1;
#if defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_FLINT)
  tts_stop_with_reason(TD_APP_EXIT);
  if (s_tts_control_layer) {
    layer_destroy(s_tts_control_layer);
    s_tts_control_layer = NULL;
  }
  if (s_tts_pending_write_buf) {
    free(s_tts_pending_write_buf);
    s_tts_pending_write_buf = NULL;
  }
  if (s_tts_out_buf) {
    free(s_tts_out_buf);
    s_tts_out_buf = NULL;
  }
  if (s_tts_ring) {
    free(s_tts_ring);
    s_tts_ring = NULL;
  }
#endif
  layer_destroy(s_canvas_layer);
  s_canvas_layer = NULL;
  scroll_layer_destroy(s_scroll_layer);
#if defined(PBL_PLATFORM_EMERY)
  if (s_reply_layout_layer) {
    layer_destroy(s_reply_layout_layer);
    s_reply_layout_layer = NULL;
  }
#endif
  text_layer_destroy(s_reply_layer);
  text_layer_destroy(s_question_display_layer);
}

static void window_appear(Window *window) {
  if (s_state == STATE_IDLE_READY || s_state == STATE_IDLE_NO_KEY)
    paper_pick_headline();
  // 刷新以确保显示最新状态
  layer_mark_dirty(s_canvas_layer);
}
// ═══════════════════════════════════════════════════════════════════════════════
// Wrist AI 主菜单
//
// 菜单结构：
//   section 0 — New Conversation、Model、Settings、可选 Surprise Me
//   section 1 — Conversations
// ToDo & Notes 保持独立，只从 Home 右滑或实体 DOWN 进入。
// ═══════════════════════════════════════════════════════════════════════════════

// 提取模型短名：取最后一个 '/' 后的部分
static const char *model_short_name(const char *full) {
  const char *slash = full;
  const char *last = full;
  while (*slash) {
    if (*slash == '/') last = slash + 1;
    slash++;
  }
  return last;
}

static bool controls_should_show(void) {
#if PBL_API_EXISTS(touch_service_subscribe)
  if (s_touch_enabled) return true;
#endif
  return s_controls_visible;
}

static uint16_t menu_fixed_rows(void) {
  return 2; // New conversation and Settings; content stays one scroll away.
}

static uint16_t menu_new_chat_row(void) { return 0; }
static uint16_t menu_settings_row(void) { return 1; }

static uint16_t menu_get_num_sections(MenuLayer *menu, void *ctx) {
  return 2;
}

static uint16_t menu_get_num_rows(MenuLayer *menu, uint16_t section, void *ctx) {
  if (section == 0) return menu_fixed_rows();
  return s_chat_count > 0 ? s_chat_count : 1;
}

static int16_t menu_get_header_height(MenuLayer *menu, uint16_t section,
                                      void *ctx) {
  return section == 1 ? 20 : 0;
}

static void menu_draw_header(GContext *ctx, const Layer *cell_layer,
                             uint16_t section, void *data) {
  if (section != 1) return;
  GRect bounds = layer_get_bounds(cell_layer);
  graphics_context_set_text_color(ctx, C_MENU_HIGHLIGHT);
  graphics_draw_text(ctx, "CONVERSATIONS",
    fonts_get_system_font(FONT_KEY_GOTHIC_14_BOLD),
    GRect(PBL_IF_ROUND_ELSE(29, 16), 1,
          bounds.size.w - PBL_IF_ROUND_ELSE(54, 28), 18),
    GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft, NULL);
}

static int16_t menu_get_cell_height(MenuLayer *menu, MenuIndex *idx, void *ctx) {
  return 48;
}

static void draw_wrist_menu_row_background(
    GContext *ctx, GRect bounds, bool highlighted) {
  graphics_context_set_fill_color(ctx, C_BG);
  graphics_fill_rect(ctx, bounds, 0, GCornerNone);
  if (highlighted) {
    graphics_context_set_fill_color(ctx, C_ACCENT);
    graphics_fill_rect(
      ctx, GRect(PBL_IF_ROUND_ELSE(20, 0), 7, 2, bounds.size.h - 14),
      0, GCornerNone);
  }
}

static void draw_wrist_chat_row_background(
    GContext *ctx, GRect bounds, bool highlighted, bool active) {
  draw_wrist_menu_row_background(ctx, bounds, highlighted);
}

static void menu_draw_row(GContext *ctx, const Layer *cell_layer, MenuIndex *idx, void *data) {
  GRect bounds = layer_get_bounds(cell_layer);
  MenuLayer *menu = (MenuLayer *)data;
  MenuIndex sel = menu ? menu_layer_get_selected_index(menu) : (MenuIndex){0, 0};
  bool highlighted = (sel.row == idx->row && sel.section == idx->section);

  if (idx->section == 0)
    draw_wrist_menu_row_background(ctx, bounds, highlighted);

  if (idx->section == 0 && idx->row == menu_new_chat_row()) {
    graphics_context_set_text_color(
      ctx, highlighted ? C_ACCENT : C_ACCENT);
    graphics_draw_text(ctx, "+ New Conversation",
      fonts_get_system_font(FONT_KEY_GOTHIC_18_BOLD),
      GRect(PBL_IF_ROUND_ELSE(29, 16), 2,
            bounds.size.w - PBL_IF_ROUND_ELSE(54, 28), 23),
      GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft, NULL);
    graphics_context_set_text_color(
      ctx, highlighted ? GColorDarkGray : GColorDarkGray);
    graphics_draw_text(ctx, "Start a fresh chat",
      fonts_get_system_font(FONT_KEY_GOTHIC_14),
      GRect(PBL_IF_ROUND_ELSE(29, 16), 23,
            bounds.size.w - PBL_IF_ROUND_ELSE(54, 28), 20),
      GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft, NULL);
    return;
  }


  if (idx->section == 0 && idx->row == menu_settings_row()) {
    int x_pad = PBL_IF_ROUND_ELSE(29, 16);
    graphics_context_set_text_color(
      ctx, highlighted ? C_ACCENT : C_ACCENT);
    graphics_draw_text(ctx, "Settings",
      fonts_get_system_font(FONT_KEY_GOTHIC_18_BOLD),
      GRect(x_pad, 2, bounds.size.w - x_pad - 24, 23),
      GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft, NULL);
    graphics_context_set_text_color(
      ctx, highlighted ? GColorDarkGray : GColorDarkGray);
    graphics_draw_text(ctx, "Model, search & audio",
      fonts_get_system_font(FONT_KEY_GOTHIC_14),
      GRect(x_pad, 23, bounds.size.w - x_pad - 24, 20),
      GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft, NULL);
    return;
  }


  // ── 对话列表 ──
  int i = idx->row;
  if (idx->section != 1 || i < 0 || i >= s_chat_count) {
    draw_wrist_chat_row_background(ctx, bounds, highlighted, false);
    graphics_context_set_text_color(
      ctx, highlighted ? C_ACCENT : GColorDarkGray);
    graphics_draw_text(ctx, "No conversations yet",
      fonts_get_system_font(FONT_KEY_GOTHIC_18),
      GRect(16, bounds.size.h / 2 - 12, bounds.size.w - 32, 24),
      GTextOverflowModeTrailingEllipsis, GTextAlignmentCenter, NULL);
    return;
  }
  bool active = (i == s_active_chat_index);
  draw_wrist_chat_row_background(ctx, bounds, highlighted, active);

  int x_offset = PBL_IF_ROUND_ELSE(29, 16);
  if (active) {
    graphics_context_set_fill_color(ctx, highlighted ? C_ACCENT : C_DOT_ON);
    graphics_fill_circle(ctx, GPoint(x_offset + 2, bounds.size.h / 2), 4);
  }

  const char *title = s_chat_entries[i].title;
  const char *sub = active ? "Active" : "Tap to switch";

  int text_x = active ? x_offset + 12 : x_offset;
  GRect title_rect = GRect(text_x, 2, bounds.size.w - text_x - 6, 20);
  GRect sub_rect = GRect(text_x, 20, bounds.size.w - text_x - 6, 20);

  graphics_context_set_text_color(ctx, highlighted ? C_ACCENT : GColorBlack);
  graphics_draw_text(ctx, title, fonts_get_system_font(FONT_KEY_GOTHIC_18_BOLD), title_rect, GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft, NULL);
  graphics_context_set_text_color(ctx, highlighted ? GColorDarkGray : (active ? C_ACCENT : GColorDarkGray));
  graphics_draw_text(ctx, sub, fonts_get_system_font(FONT_KEY_GOTHIC_14), sub_rect, GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft, NULL);
}

static void delayed_pop_timer(void *data) {
  window_stack_pop(true);
}

// Note open 需要连弹两层(operations → notes → 主界面),用第二次定时器串行,
// 避免在 MenuLayer 的 select 回调里同步 pop 自毁回调所属对象导致 UAF。
static void delayed_pop_twice_second(void *data) {
  window_stack_pop(true);
}
static void delayed_pop_twice_first(void *data) {
  window_stack_pop(false);  // 先弹 note_actions(无动画,立即 unload)
  app_timer_register(10, delayed_pop_twice_second, NULL);  // 再弹 notes 列表
}

static void menu_select_click(MenuLayer *menu, MenuIndex *idx, void *ctx) {
#if defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_FLINT)
  // 切换对话前停止 TTS（防止旧回复音频继续播放，含加载阶段）
  if (s_tts_playing || s_tts_loading) {
    tts_stop_with_reason(TD_NAVIGATION);
    tts_cancel_remote();  // 通知 JS 停止发送旧回复的 chunk
  }
#endif
  if (idx->section == 0 && idx->row == menu_new_chat_row()) {
    select_long_handler(NULL, NULL);
    app_timer_register(100, delayed_pop_timer, NULL);
    return;
  }

  if (idx->section == 0 && idx->row == menu_settings_row()) {
    show_settings();
    return;
  }

  // 点击历史对话
  if (idx->section != 1) return;
  int chat_idx = idx->row;
  if (chat_idx >= s_chat_count) {
    app_timer_register(100, delayed_pop_timer, NULL);
    return;
  }

  if (s_state == STATE_SENDING || s_state == STATE_THINKING ||
      s_state == STATE_SHRINKING || s_state == STATE_EXPANDING) {
    vibes_double_pulse();
    return;
  }

  if (chat_idx == s_active_chat_index) {
    app_timer_register(100, delayed_pop_timer, NULL);
    return;
  }

  DictionaryIterator *iter;
  if (app_message_outbox_begin(&iter) == APP_MSG_OK) {
    dict_write_cstring(iter, MESSAGE_KEY_SWITCH_CHAT, s_chat_entries[chat_idx].id);
    app_message_outbox_send();
  }

  s_reply_buf[0] = '\0';
  s_question_display[0] = '\0';
  text_layer_set_text(s_reply_layer, "");
  text_layer_set_text(s_question_display_layer, "");

  set_state(STATE_IDLE_READY);

  app_timer_register(100, delayed_pop_timer, NULL);
}

// 菜单顶部主题标题栏
static Layer *s_menu_bar_layer = NULL;
static void menu_bar_draw(Layer *layer, GContext *ctx) {
  draw_theme_header(ctx, "Library", layer_get_bounds(layer).size.w);
}

static void notes_bar_draw(Layer *layer, GContext *ctx) {
  draw_theme_header(ctx, "ToDo & Notes", layer_get_bounds(layer).size.w);
}

static void note_actions_bar_draw(Layer *layer, GContext *ctx) {
  const char *title = "Note";
  for (int i = 0; i < s_note_count; i++)
    if (strcmp(s_note_entries[i].id, s_paper_selected_note_id) == 0)
      title = s_note_entries[i].title;
  draw_theme_header(ctx, title, layer_get_bounds(layer).size.w);
}

#if PBL_API_EXISTS(touch_service_subscribe)
static void paper_return_grip_draw(Layer *layer, GContext *ctx) {
  GRect b = layer_get_bounds(layer);
  bool menu = layer == s_menu_return_layer;
  graphics_context_set_fill_color(ctx, C_BG);
  graphics_fill_rect(ctx, b, 0, GCornerNone);
  paper_nav_grip_draw(ctx, b.size.h, menu, "Home", s_side_grip_pull);
}

#endif

static void list_window_load(Window *window) {
  Layer *root = window_get_root_layer(window);
  GRect bounds = layer_get_bounds(root);

  window_set_background_color(window, C_BG);
  Layer *content_parent = root;
  GRect content_bounds = bounds;
#if PBL_API_EXISTS(touch_service_subscribe)
  if (s_touch_enabled) {
    // Match Notes: Home is revealed underneath, never a black/white flash.
    window_set_background_color(window, s_bg_color);
    s_menu_stage_layer = layer_create(bounds);
    layer_set_update_proc(s_menu_stage_layer, side_backdrop_draw);
    layer_add_child(root, s_menu_stage_layer);
    s_menu_content_layer = layer_create(bounds);
    layer_set_update_proc(s_menu_content_layer, page_surface_draw);
    layer_add_child(root, s_menu_content_layer);
    content_parent = s_menu_content_layer;
    content_bounds = layer_get_bounds(s_menu_content_layer);
  }
#endif

  int return_space = 0;
#if PBL_API_EXISTS(touch_service_subscribe)
  if (s_touch_enabled) return_space = 28;
#endif
  s_menu_layer = menu_layer_create(
    GRect(0, THEME_HEADER_HEIGHT + return_space, content_bounds.size.w,
          content_bounds.size.h - THEME_HEADER_HEIGHT - return_space));
  menu_layer_set_callbacks(s_menu_layer, s_menu_layer, (MenuLayerCallbacks){
    .get_num_sections = menu_get_num_sections,
    .get_num_rows = menu_get_num_rows,
    .get_cell_height = menu_get_cell_height,
    .get_header_height = menu_get_header_height,
    .draw_header = menu_draw_header,
    .draw_row = menu_draw_row,
    .select_click = menu_select_click,
  });
  menu_layer_set_normal_colors(s_menu_layer, C_BG, C_TEXT_LIGHT);
  menu_layer_set_highlight_colors(
    s_menu_layer, C_MENU_HIGHLIGHT, GColorWhite);
  menu_layer_set_click_config_onto_window(s_menu_layer, window);
  scroll_layer_set_shadow_hidden(
    menu_layer_get_scroll_layer(s_menu_layer), true);
  layer_add_child(content_parent, menu_layer_get_layer(s_menu_layer));

  s_menu_bar_layer =
    layer_create(GRect(0, return_space, content_bounds.size.w, THEME_HEADER_HEIGHT));
  layer_set_update_proc(s_menu_bar_layer, menu_bar_draw);
  layer_add_child(content_parent, s_menu_bar_layer);
#if PBL_API_EXISTS(touch_service_subscribe)
  if (return_space) {
    s_menu_return_layer = layer_create(GRect(0, 0, content_bounds.size.w, 28));
    layer_set_update_proc(s_menu_return_layer, paper_return_grip_draw);
    layer_add_child(content_parent, s_menu_return_layer);
  }
#endif
#if PBL_API_EXISTS(touch_service_subscribe)
  // No header arrow: Back and direction-correct swipes remain available.
#endif
}

static void list_window_unload(Window *window) {
#if PBL_API_EXISTS(touch_service_subscribe)
  if (s_menu_return_layer) layer_destroy(s_menu_return_layer);
  s_menu_return_layer = NULL;
#endif
#if PBL_API_EXISTS(touch_service_subscribe)
  touch_cancel_side_exit();
  if (s_menu_entry_animation) {
    animation_unschedule(
      property_animation_get_animation(s_menu_entry_animation));
  }
#endif
  if (s_menu_bar_layer) {
    layer_destroy(s_menu_bar_layer);
    s_menu_bar_layer = NULL;
  }
  menu_layer_destroy(s_menu_layer);
  s_menu_layer = NULL;
#if PBL_API_EXISTS(touch_service_subscribe)
  if (s_menu_content_layer) {
    layer_destroy(s_menu_content_layer);
    s_menu_content_layer = NULL;
  }
  if (s_menu_stage_layer) {
    layer_destroy(s_menu_stage_layer);
    s_menu_stage_layer = NULL;
  }
#endif
}

// ═══════════════════════════════════════════════════════════════════════════════
// Wrist AI Settings hub
// ═══════════════════════════════════════════════════════════════════════════════
static uint16_t settings_row_count(void) {
  uint16_t rows = 3;  // Model + Web Search + Theme
#if defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_FLINT)
  rows++;
#endif
  if (controls_should_show()) rows++;
  if (!s_disable_surprise) rows++;
  return rows;
}

static int settings_volume_row(void) {
#if defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_FLINT)
  return 3;
#else
  return -1;
#endif
}

static int settings_controls_row(void) {
  if (!controls_should_show()) return -1;
#if defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_FLINT)
  return 4;
#else
  return 3;
#endif
}

static uint16_t settings_menu_rows(MenuLayer *menu, uint16_t section,
                                   void *ctx) {
  return settings_row_count();
}

static int16_t settings_menu_cell_height(MenuLayer *menu, MenuIndex *idx,
                                         void *ctx) {
  return 52;
}

static void settings_draw_value_pill(GContext *ctx, GRect bounds,
                                     const char *value, bool highlighted) {
  GRect pill = GRect(bounds.size.w - PBL_IF_ROUND_ELSE(67, 57),
                     13, 47, 26);
  graphics_context_set_text_color(ctx, C_ACCENT);
  graphics_draw_text(ctx, value,
    fonts_get_system_font(FONT_KEY_GOTHIC_14_BOLD),
    GRect(pill.origin.x, pill.origin.y + 3, pill.size.w, 20),
    GTextOverflowModeTrailingEllipsis, GTextAlignmentCenter, NULL);
}

static void settings_menu_draw(GContext *ctx, const Layer *cell_layer,
                               MenuIndex *idx, void *data) {
  GRect bounds = layer_get_bounds(cell_layer);
  MenuLayer *menu = (MenuLayer *)data;
  MenuIndex selected = menu_layer_get_selected_index(menu);
  bool highlighted =
    selected.section == idx->section && selected.row == idx->row;
  draw_wrist_menu_row_background(ctx, bounds, highlighted);

  const char *title = "Web Search";
  const char *detail = "Include current information";
  char value[8] = "";
  bool show_value = true;

  if (idx->row == 0) {
    title = "Model";
    detail = s_current_model_display[0] ? model_short_name(s_current_model_display) : "No model configured";
    show_value = false;
  } else if (idx->row == 2) {
    title = "Theme";
    detail = "Original colors, paper pages";
    show_value = false;
  } else if (!s_disable_surprise && idx->row == settings_row_count() - 1) {
    title = "Surprise Me";
    detail = "A new idea to explore";
    show_value = false;
  } else if ((int)idx->row == settings_volume_row()) {
    title = "Volume";
    detail = "Reply audio level";
#if defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_FLINT)
    snprintf(value, sizeof(value), "%d%%", tts_clamp_volume(s_tts_volume));
#endif
  } else if ((int)idx->row == settings_controls_row()) {
    title = "Controls";
    detail = "Touch & button guide";
    show_value = false;
  } else {
    snprintf(value, sizeof(value), "%s", s_web_search ? "ON" : "OFF");
  }

  int x = PBL_IF_ROUND_ELSE(29, 16);
  int right_space = show_value ? 66 : 28;
  graphics_context_set_text_color(
    ctx, highlighted ? C_ACCENT : C_ACCENT);
  graphics_draw_text(ctx, title,
    fonts_get_system_font(FONT_KEY_GOTHIC_18_BOLD),
    GRect(x, 3, bounds.size.w - x - right_space, 23),
    GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft, NULL);
  graphics_context_set_text_color(
    ctx, highlighted ? GColorDarkGray : GColorDarkGray);
  graphics_draw_text(ctx, detail,
    fonts_get_system_font(FONT_KEY_GOTHIC_14),
    GRect(x, 25, bounds.size.w - x - right_space, 20),
    GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft, NULL);

  if (show_value) {
    settings_draw_value_pill(ctx, bounds, value, highlighted);
  }
}

static void settings_menu_select(MenuLayer *menu, MenuIndex *idx, void *ctx) {
  if (idx->row == 2) {
    paper_show_notice(5, "Original colors. White pages.");
    return;
  }
  if (idx->row == 0) {
    if (s_model_count > 0) show_model_select();
    else vibes_double_pulse();
    return;
  }
  if (!s_disable_surprise && idx->row == settings_row_count() - 1) {
    down_long_handler(NULL, NULL);
    app_timer_register(100, delayed_pop_twice_first, NULL);
    return;
  }
  if (idx->row == 1) {
    paper_show_notice(6, "Use web search when supported.");
    return;
  }
#if defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_FLINT)
  if ((int)idx->row == settings_volume_row()) {
    show_volume_select();
    return;
  }
#endif
  if ((int)idx->row == settings_controls_row()) show_controls();
}

static void settings_bar_draw(Layer *layer, GContext *ctx) {
  draw_theme_header(ctx, "Settings", layer_get_bounds(layer).size.w);
}

static void settings_window_load(Window *window) {
  Layer *root = window_get_root_layer(window);
  GRect bounds = layer_get_bounds(root);
  window_set_background_color(window, C_BG);
  GRect card = bounds;
  s_settings_menu_layer =
    menu_layer_create(
      GRect(card.origin.x, card.origin.y + THEME_HEADER_HEIGHT,
            card.size.w, card.size.h - THEME_HEADER_HEIGHT));
  menu_layer_set_callbacks(s_settings_menu_layer, s_settings_menu_layer,
      (MenuLayerCallbacks){
    .get_num_rows = settings_menu_rows,
    .get_cell_height = settings_menu_cell_height,
    .draw_row = settings_menu_draw,
    .select_click = settings_menu_select,
  });
  menu_layer_set_normal_colors(s_settings_menu_layer, C_BG, C_TEXT_LIGHT);
  menu_layer_set_highlight_colors(
    s_settings_menu_layer, C_MENU_HIGHLIGHT, GColorWhite);
  menu_layer_set_click_config_onto_window(s_settings_menu_layer, window);
  scroll_layer_set_shadow_hidden(
    menu_layer_get_scroll_layer(s_settings_menu_layer), true);
  layer_add_child(root, menu_layer_get_layer(s_settings_menu_layer));
  s_settings_bar_layer =
    layer_create(GRect(card.origin.x, card.origin.y,
                       card.size.w, THEME_HEADER_HEIGHT));
  layer_set_update_proc(s_settings_bar_layer, settings_bar_draw);
  layer_add_child(root, s_settings_bar_layer);
}

static void settings_window_unload(Window *window) {
  if (s_settings_bar_layer) {
    layer_destroy(s_settings_bar_layer);
    s_settings_bar_layer = NULL;
  }
  if (s_settings_menu_layer) {
    menu_layer_destroy(s_settings_menu_layer);
    s_settings_menu_layer = NULL;
  }
}

static void show_settings(void) {
  if (!s_settings_window) {
    s_settings_window = window_create();
    window_set_window_handlers(s_settings_window, (WindowHandlers){
      .load = settings_window_load,
      .unload = settings_window_unload,
    });
  }
  window_stack_push(s_settings_window, true);
}

static const char *s_control_titles[] = {
  "Double-tap", "Swipe left", "Swipe right", "Return",
  "Drag / tap", "Review", "Reply audio", "Physical buttons"
};

static const char *s_control_details[] = {
  "Home / Reply: voice input",
  "Home / Reply: Menu",
  "Home / Reply: Notes",
  "Menu right, Notes left, others edge",
  "Scroll / open a selected row",
  "Tap Re-record or Send",
#if defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_FLINT)
  "Tap TTS / STOP on replies",
#else
  "Speaker controls when supported",
#endif
  "Remain fully supported"
};

static uint16_t controls_menu_rows(MenuLayer *menu, uint16_t section,
                                   void *ctx) {
  return ARRAY_LENGTH(s_control_titles);
}

static void controls_menu_draw(GContext *ctx, const Layer *cell_layer,
                               MenuIndex *idx, void *data) {
  GRect bounds = layer_get_bounds(cell_layer);
  MenuLayer *menu = (MenuLayer *)data;
  MenuIndex selected = menu_layer_get_selected_index(menu);
  bool highlighted =
    selected.section == idx->section && selected.row == idx->row;
  draw_wrist_menu_row_background(ctx, bounds, highlighted);
  int x_pad = PBL_IF_ROUND_ELSE(24, 10);
  graphics_context_set_text_color(ctx,
    highlighted ? C_ACCENT : GColorBlack);
  graphics_draw_text(ctx, s_control_titles[idx->row],
    fonts_get_system_font(FONT_KEY_GOTHIC_18_BOLD),
    GRect(x_pad, 1, bounds.size.w - x_pad * 2, 22),
    GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft, NULL);
  graphics_context_set_text_color(ctx,
    highlighted ? GColorDarkGray : GColorDarkGray);
  graphics_draw_text(ctx, s_control_details[idx->row],
    fonts_get_system_font(FONT_KEY_GOTHIC_14),
    GRect(x_pad, 20, bounds.size.w - x_pad * 2, 20),
    GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft, NULL);
}

static void controls_bar_draw(Layer *layer, GContext *ctx) {
  draw_theme_header(ctx, "Controls", layer_get_bounds(layer).size.w);
}

static void controls_window_load(Window *window) {
  Layer *root = window_get_root_layer(window);
  GRect bounds = layer_get_bounds(root);
  window_set_background_color(window, GColorWhite);
  GRect card = bounds;
  s_controls_menu_layer =
    menu_layer_create(
      GRect(card.origin.x, card.origin.y + THEME_HEADER_HEIGHT,
            card.size.w, card.size.h - THEME_HEADER_HEIGHT));
  menu_layer_set_callbacks(s_controls_menu_layer, s_controls_menu_layer,
      (MenuLayerCallbacks){
    .get_num_rows = controls_menu_rows,
    .draw_row = controls_menu_draw,
  });
  menu_layer_set_normal_colors(s_controls_menu_layer,
                               GColorWhite, GColorBlack);
  menu_layer_set_highlight_colors(s_controls_menu_layer,
                                  C_MENU_HIGHLIGHT, GColorWhite);
  menu_layer_set_click_config_onto_window(s_controls_menu_layer, window);
  layer_add_child(root, menu_layer_get_layer(s_controls_menu_layer));
  s_controls_bar_layer =
    layer_create(GRect(card.origin.x, card.origin.y,
                       card.size.w, THEME_HEADER_HEIGHT));
  layer_set_update_proc(s_controls_bar_layer, controls_bar_draw);
  layer_add_child(root, s_controls_bar_layer);
}

static void controls_window_unload(Window *window) {
  if (s_controls_bar_layer) {
    layer_destroy(s_controls_bar_layer);
    s_controls_bar_layer = NULL;
  }
  if (s_controls_menu_layer) {
    menu_layer_destroy(s_controls_menu_layer);
    s_controls_menu_layer = NULL;
  }
}

static void show_controls(void) {
  if (!s_controls_window) {
    s_controls_window = window_create();
    window_set_window_handlers(s_controls_window, (WindowHandlers){
      .load = controls_window_load,
      .unload = controls_window_unload,
    });
  }
  window_stack_push(s_controls_window, true);
}

#if PBL_API_EXISTS(touch_service_subscribe)
static void menu_entry_animation_stopped(Animation *animation, bool finished,
                                         void *context) {
  if (!s_menu_entry_animation) return;
  PropertyAnimation *property = s_menu_entry_animation;
  s_menu_entry_animation = NULL;
  property_animation_destroy(property);
}

static void menu_cancel_entry_animation(void) {
  if (!s_menu_entry_animation) return;
  animation_unschedule(
    property_animation_get_animation(s_menu_entry_animation));
}
#endif

static void show_chat_list(void) {
  if (!s_list_window) {
    s_list_window = window_create();
    window_set_window_handlers(s_list_window, (WindowHandlers){
      .load = list_window_load,
      .unload = list_window_unload,
    });
  }
#if PBL_API_EXISTS(touch_service_subscribe)
  bool card_transition = s_touch_enabled;
  menu_cancel_entry_animation();
  window_stack_push(s_list_window, !card_transition);
  if (card_transition && s_menu_content_layer) {
    GRect to = GRect(0, 0, s_width, s_height);
    GRect from = to;
    from.origin.y = s_height;
    s_menu_entry_animation = side_transition_create(
      s_menu_content_layer, from, to);
    if (s_menu_entry_animation) {
      Animation *animation =
        property_animation_get_animation(s_menu_entry_animation);
      animation_set_handlers(animation, (AnimationHandlers){
        .stopped = menu_entry_animation_stopped,
      }, NULL);
      animation_schedule(animation);
    } else {
      side_content_frame_set(s_menu_content_layer, to);
    }
  }
#else
  window_stack_push(s_list_window, true);
#endif
}

static uint16_t notes_menu_sections(MenuLayer *menu, void *ctx) {
  return 2;
}

static uint16_t notes_menu_rows(MenuLayer *menu, uint16_t section, void *ctx) {
  if (section == 0) return s_note_active_count > 0 ? s_note_active_count : 1;
  // Section 1 is a single "Archive >" entry row, not individual archived items.
  return 1;
}

static int16_t notes_menu_cell_height(MenuLayer *menu, MenuIndex *idx,
                                      void *ctx) {
  return 48;
}

static int16_t notes_header_height(MenuLayer *menu, uint16_t section,
                                   void *ctx) {
  return section == 0 ? 20 : 0;
}

static void notes_draw_header(GContext *ctx, const Layer *cell_layer,
                              uint16_t section, void *data) {
  if (section != 0) return;
  GRect bounds = layer_get_bounds(cell_layer);
  graphics_context_set_text_color(ctx, C_ACCENT);
  graphics_draw_text(ctx, section == 0 ? "ACTIVE" : "ARCHIVE",
    fonts_get_system_font(FONT_KEY_GOTHIC_14_BOLD),
    GRect(PBL_IF_ROUND_ELSE(29, 16), 1,
          bounds.size.w - PBL_IF_ROUND_ELSE(54, 28), 18),
    GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft, NULL);
}

static int note_index_for_menu(const MenuIndex *idx) {
  if (!idx) return -1;
  if (idx->section == 0)
    return s_note_active_count > 0 ? idx->row : -1;
  return -2;  // Section 1 is the "Archive >" entry
}

static void notes_menu_draw(GContext *ctx, const Layer *cell_layer,
                            MenuIndex *idx, void *data) {
  GRect b = layer_get_bounds(cell_layer);
  MenuLayer *menu = (MenuLayer *)data;
  MenuIndex selected = menu ? menu_layer_get_selected_index(menu) : (MenuIndex){0, 0};
  bool highlighted =
    selected.row == idx->row && selected.section == idx->section;
  draw_wrist_menu_row_background(ctx, b, highlighted);
  int note_index = note_index_for_menu(idx);
  if (note_index == -2) {
    // Archive entry row
    int archived = s_note_count - s_note_active_count;
    char label[32];
    snprintf(label, sizeof(label), "Archive (%d)", archived);
    graphics_context_set_text_color(ctx,
      highlighted ? C_ACCENT : C_ACCENT);
    graphics_draw_text(ctx, label,
      fonts_get_system_font(FONT_KEY_GOTHIC_18_BOLD),
      GRect(PBL_IF_ROUND_ELSE(29, 16), b.size.h / 2 - 12,
            b.size.w - PBL_IF_ROUND_ELSE(54, 28), 24),
      GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft, NULL);
    return;
  }
  if (note_index < 0 || note_index >= s_note_count) {
    graphics_context_set_text_color(ctx,
      highlighted ? C_ACCENT : GColorDarkGray);
    graphics_draw_text(ctx,
                       "No active items yet.",
                       fonts_get_system_font(FONT_KEY_GOTHIC_18),
                       b, GTextOverflowModeTrailingEllipsis,
                       GTextAlignmentCenter, NULL);
    return;
  }
  WatchNoteEntry *note = &s_note_entries[note_index];
  int x_pad = PBL_IF_ROUND_ELSE(29, 16);
  int dot_x = x_pad + 4;
  graphics_context_set_stroke_color(ctx,
    highlighted ? C_ACCENT : (note->done ? GColorDarkGray : C_DOT_ON));
  graphics_context_set_fill_color(ctx,
    highlighted ? C_ACCENT : (note->done ? GColorLightGray : C_DOT_ON));
  if (note->todo || note->event)
    graphics_draw_rect(ctx, GRect(dot_x - 4, b.size.h / 2 - 4, 8, 8));
  int text_x = x_pad + (note->todo || note->event ? 15 : 0);
  graphics_context_set_text_color(ctx,
    highlighted ? C_ACCENT : (note->done ? GColorDarkGray : GColorBlack));
  graphics_draw_text(ctx, note->title,
                     fonts_get_system_font(FONT_KEY_GOTHIC_18_BOLD),
                     GRect(text_x, 2, b.size.w - text_x - 6, 22),
                     GTextOverflowModeTrailingEllipsis,
                     GTextAlignmentLeft, NULL);
  graphics_context_set_text_color(ctx,
    highlighted ? GColorDarkGray : (note->done ? GColorDarkGray : C_ACCENT));
  graphics_draw_text(ctx, note->due[0] ? note->due :
                     (note->preview[0] ? note->preview :
                      (note->event ? "Event" : (note->todo ? "TODO" : "Note"))),
                     fonts_get_system_font(FONT_KEY_GOTHIC_14),
                     GRect(text_x, 21, b.size.w - text_x - 6, 20),
                     GTextOverflowModeTrailingEllipsis,
                     GTextAlignmentLeft, NULL);
}

static uint16_t note_action_rows(MenuLayer *menu, uint16_t section, void *ctx) {
  return 4;
}

static int16_t note_action_cell_height(MenuLayer *menu, MenuIndex *idx,
                                       void *ctx) {
  return idx->row == 0 ? 88 : 52;
}

static void note_action_draw(GContext *ctx, const Layer *cell_layer,
                             MenuIndex *idx, void *data) {
  s_selected_note_index = -1;
  for (int i = 0; i < s_note_count; i++)
    if (strcmp(s_note_entries[i].id, s_paper_selected_note_id) == 0)
      s_selected_note_index = i;
  MenuLayer *menu = (MenuLayer *)data;
  MenuIndex selected = menu_layer_get_selected_index(menu);
  bool highlighted =
    selected.row == idx->row && selected.section == idx->section;
  GRect bounds = layer_get_bounds(cell_layer);
  draw_wrist_menu_row_background(ctx, bounds, highlighted);
  if (idx->row == 0) {
    WatchNoteEntry *note = s_selected_note_index >= 0 && s_selected_note_index < s_note_count ?
      &s_note_entries[s_selected_note_index] : NULL;
    graphics_context_set_text_color(ctx, C_ACCENT);
    graphics_draw_text(ctx, "Read note", fonts_get_system_font(FONT_KEY_GOTHIC_18_BOLD),
      GRect(16, 0, bounds.size.w - 28, 24), GTextOverflowModeTrailingEllipsis,
      GTextAlignmentLeft, NULL);
    graphics_context_set_text_color(ctx, GColorDarkGray);
    graphics_draw_text(ctx, note && note->preview[0] ? note->preview :
      (note ? note->title : "Item no longer available"),
      fonts_get_system_font(FONT_KEY_GOTHIC_14),
      GRect(16, 26, bounds.size.w - 28, 57), GTextOverflowModeWordWrap,
      GTextAlignmentLeft, NULL);
    return;
  }
  MenuIndex action = *idx;
  action.row--;
  idx = &action;
  bool done = s_selected_note_index >= 0 &&
    s_selected_note_index < s_note_count &&
    s_note_entries[s_selected_note_index].done;
  const char *label = idx->row == 0 ? "Open Conversation" :
    (idx->row == 1 ? (done ? "Reopen" : "Complete") : "Delete");
  const char *detail = idx->row == 0 ? "Return to its source chat" :
    (idx->row == 1 ?
      (done ? "Move back to active" : "Move to archive") :
      "Remove this item");
  int x = PBL_IF_ROUND_ELSE(29, 16);
  graphics_context_set_text_color(ctx,
    highlighted ? C_ACCENT : (idx->row == 2 ? GColorRed : GColorBlack));
  graphics_draw_text(ctx, label,
                     fonts_get_system_font(FONT_KEY_GOTHIC_18_BOLD),
                     GRect(x, 3, bounds.size.w - x - 10, 23),
                     GTextOverflowModeTrailingEllipsis,
                     GTextAlignmentLeft, NULL);
  graphics_context_set_text_color(ctx,
    highlighted ? GColorDarkGray :
      (idx->row == 2 ? GColorDarkGray : C_ACCENT));
  graphics_draw_text(ctx, detail,
                     fonts_get_system_font(FONT_KEY_GOTHIC_14),
                     GRect(x, 25, bounds.size.w - x - 10, 19),
                     GTextOverflowModeTrailingEllipsis,
                     GTextAlignmentLeft, NULL);
}

static void send_queued_note_command(void *data) {
  s_note_command_timer = NULL;
  if (!s_pending_note_command[0] &&
      persist_exists(PERSIST_KEY_NOTE_COMMAND)) {
    persist_read_string(PERSIST_KEY_NOTE_COMMAND, s_pending_note_command,
                        sizeof(s_pending_note_command));
  }
  if (!s_pending_note_command[0]) return;
  DictionaryIterator *iter;
  if (app_message_outbox_begin(&iter) == APP_MSG_OK) {
    dict_write_cstring(iter, MESSAGE_KEY_NOTE_COMMAND,
                       s_pending_note_command);
    if (app_message_outbox_send() == APP_MSG_OK) return;
  }
  s_note_command_timer =
    app_timer_register(1500, send_queued_note_command, NULL);
}

static void queue_note_command(const char *command) {
  if (s_selected_note_index < 0 ||
      s_selected_note_index >= s_note_count) return;
  snprintf(s_pending_note_command, sizeof(s_pending_note_command), "%s|%s",
           command,
           s_note_entries[s_selected_note_index].id);
  persist_write_string(PERSIST_KEY_NOTE_COMMAND, s_pending_note_command);
  // Menu 回调只写本机持久存储。等窗口动画、按键派发和绘制全部空闲后再通信。
  if (s_note_command_timer) app_timer_cancel(s_note_command_timer);
  s_note_command_timer =
    app_timer_register(900, send_queued_note_command, NULL);
}

static void paper_note_return_root(void *data) {
  // Read actions can be opened directly from the reader as well as through
  // Notes/Archive. Never blindly pop two windows and accidentally exit the app.
  while (window_stack_get_top_window() &&
         window_stack_get_top_window() != s_window)
    window_stack_pop(false);
  set_state(persist_read_bool(PERSIST_KEY_READY) ? STATE_IDLE_READY : STATE_IDLE_NO_KEY);
}

static void note_action_select(MenuLayer *menu, MenuIndex *idx, void *ctx) {
  s_selected_note_index = -1;
  for (int i = 0; i < s_note_count; i++)
    if (strcmp(s_note_entries[i].id, s_paper_selected_note_id) == 0)
      s_selected_note_index = i;
  if (s_selected_note_index < 0) {
    paper_show_notice(4, "Item no longer available. Nothing was changed.");
    return;
  }
  if (idx->row == 0) {
    if (s_selected_note_index >= 0 && s_selected_note_index < s_note_count)
      utf8_safe_copy(s_paper_read_note_id, sizeof(s_paper_read_note_id),
        s_note_entries[s_selected_note_index].id);
    queue_note_command("read");
    app_timer_register(10, paper_note_return_root, NULL);
    return;
  }
  MenuIndex action = *idx;
  action.row--;
  idx = &action;
  if (idx->row == 0) {
    queue_note_command("open");
    // 连弹两层回主界面。
    app_timer_register(10, paper_note_return_root, NULL);
  } else if (idx->row == 1) {
    bool done = s_selected_note_index >= 0 &&
      s_selected_note_index < s_note_count &&
      s_note_entries[s_selected_note_index].done;
    queue_note_command(done ? "reopen" : "complete");
    // Notes 列表只接受手机端回传的完整快照，不在此回调中修改底层 MenuLayer。
    app_timer_register(10, delayed_pop_timer, NULL);
  } else {
    if (s_selected_note_index >= 0 && s_selected_note_index < s_note_count) {
      WatchNoteEntry *note = &s_note_entries[s_selected_note_index];
      utf8_safe_copy(s_paper_notice_note_id, sizeof(s_paper_notice_note_id), note->id);
      paper_show_notice(1, note->title);
    }
  }
}

static void note_actions_load(Window *window) {
  s_note_actions_visible = true;
  Layer *root = window_get_root_layer(window);
  GRect b = layer_get_bounds(root);
  window_set_background_color(window, C_BG);
  GRect card = b;
  s_note_actions_menu_layer =
    menu_layer_create(
      GRect(card.origin.x, card.origin.y + THEME_HEADER_HEIGHT,
            card.size.w, card.size.h - THEME_HEADER_HEIGHT));
  menu_layer_set_callbacks(s_note_actions_menu_layer,
      s_note_actions_menu_layer,
      (MenuLayerCallbacks){
        .get_num_rows = note_action_rows,
        .get_cell_height = note_action_cell_height,
        .draw_row = note_action_draw,
        .select_click = note_action_select,
      });
  menu_layer_set_normal_colors(
    s_note_actions_menu_layer, C_BG, C_TEXT_LIGHT);
  menu_layer_set_highlight_colors(
    s_note_actions_menu_layer, C_MENU_HIGHLIGHT, GColorWhite);
  menu_layer_set_click_config_onto_window(s_note_actions_menu_layer, window);
  scroll_layer_set_shadow_hidden(
    menu_layer_get_scroll_layer(s_note_actions_menu_layer), true);
  layer_add_child(root, menu_layer_get_layer(s_note_actions_menu_layer));
  s_note_actions_bar_layer =
    layer_create(GRect(card.origin.x, card.origin.y,
                       card.size.w, THEME_HEADER_HEIGHT));
  layer_set_update_proc(s_note_actions_bar_layer, note_actions_bar_draw);
  layer_add_child(root, s_note_actions_bar_layer);
}

static void note_actions_unload(Window *window) {
  s_note_actions_visible = false;
  if (s_note_actions_bar_layer) {
    layer_destroy(s_note_actions_bar_layer);
    s_note_actions_bar_layer = NULL;
  }
  menu_layer_destroy(s_note_actions_menu_layer);
  s_note_actions_menu_layer = NULL;
}

static void notes_window_appear(Window *window) {
  if (s_notes_menu_layer && s_notes_list_dirty) {
    MenuIndex selection = menu_layer_get_selected_index(s_notes_menu_layer);
    // A snapshot can shrink the list while Item Actions covers this window.
    // Reset the SDK's old selection before it rebuilds the shorter row table.
    MenuIndex safe_selection = { .section = 0, .row = 0 };
    menu_layer_set_selected_index(s_notes_menu_layer, safe_selection,
                                  MenuRowAlignNone, false);
    menu_layer_reload_data(s_notes_menu_layer);
    uint16_t rows = selection.section == 0 ?
      (s_note_active_count > 0 ? s_note_active_count : 1) : 1;
    if (selection.row >= rows) selection.row = rows - 1;
    menu_layer_set_selected_index(s_notes_menu_layer, selection,
                                  MenuRowAlignNone, false);
    s_notes_list_dirty = false;
  }
}

static void notes_select(MenuLayer *menu, MenuIndex *idx, void *ctx) {
  int note_index = note_index_for_menu(idx);
  if (note_index == -2) {
    show_archive();
    return;
  }
  if (note_index < 0 || note_index >= s_note_count) return;
  s_selected_note_index = note_index;
  show_note_actions();
}

static void show_note_actions(void) {
  if (s_selected_note_index < 0 || s_selected_note_index >= s_note_count) return;
  utf8_safe_copy(s_paper_selected_note_id, sizeof(s_paper_selected_note_id),
    s_note_entries[s_selected_note_index].id);
  if (window_stack_get_top_window() == s_note_actions_window) return;
  if (!s_note_actions_window) {
    s_note_actions_window = window_create();
    window_set_window_handlers(s_note_actions_window, (WindowHandlers){
      .load = note_actions_load,
      .unload = note_actions_unload,
    });
  }
  window_stack_push(s_note_actions_window, true);
}

static void notes_entry_animation_stopped(Animation *animation, bool finished,
                                          void *context) {
  if (!s_notes_entry_animation) return;
  PropertyAnimation *property = s_notes_entry_animation;
  s_notes_entry_animation = NULL;
  property_animation_destroy(property);
}

static void notes_cancel_entry_animation(void) {
  if (!s_notes_entry_animation) return;
  animation_unschedule(
    property_animation_get_animation(s_notes_entry_animation));
}

static void notes_window_load(Window *window) {
  Layer *root = window_get_root_layer(window);
  GRect b = layer_get_bounds(root);
  window_set_background_color(window, C_BG);
  GRect content_frame = b;
#if PBL_API_EXISTS(touch_service_subscribe)
  if (s_touch_enabled) {
    window_set_background_color(window, s_bg_color);
    s_notes_backdrop_layer = layer_create(b);
    layer_set_update_proc(s_notes_backdrop_layer, side_backdrop_draw);
    layer_add_child(root, s_notes_backdrop_layer);
  }
#endif
  if (s_notes_enter_from_left)
    content_frame.origin.y = -content_frame.size.h;
  s_notes_content_layer = layer_create(content_frame);
  layer_set_update_proc(s_notes_content_layer, page_surface_draw);
  layer_add_child(root, s_notes_content_layer);
  GRect content_bounds = layer_get_bounds(s_notes_content_layer);
  int return_space = 0;
#if PBL_API_EXISTS(touch_service_subscribe)
  if (s_touch_enabled) return_space = 28;
#endif
  s_notes_menu_layer =
    menu_layer_create(GRect(0, THEME_HEADER_HEIGHT, content_bounds.size.w,
                            content_bounds.size.h - THEME_HEADER_HEIGHT - return_space));
  menu_layer_set_callbacks(s_notes_menu_layer, s_notes_menu_layer,
      (MenuLayerCallbacks){
    .get_num_sections = notes_menu_sections,
    .get_num_rows = notes_menu_rows,
    .get_cell_height = notes_menu_cell_height,
    .get_header_height = notes_header_height,
    .draw_header = notes_draw_header,
    .draw_row = notes_menu_draw,
    .select_click = notes_select,
  });
  menu_layer_set_normal_colors(s_notes_menu_layer, C_BG, C_TEXT_LIGHT);
  menu_layer_set_highlight_colors(
    s_notes_menu_layer, C_MENU_HIGHLIGHT, GColorWhite);
  menu_layer_set_click_config_onto_window(s_notes_menu_layer, window);
  scroll_layer_set_shadow_hidden(
    menu_layer_get_scroll_layer(s_notes_menu_layer), true);
  layer_add_child(s_notes_content_layer,
                  menu_layer_get_layer(s_notes_menu_layer));
  s_notes_bar_layer =
    layer_create(GRect(0, 0, content_bounds.size.w, THEME_HEADER_HEIGHT));
  layer_set_update_proc(s_notes_bar_layer, notes_bar_draw);
  layer_add_child(s_notes_content_layer, s_notes_bar_layer);
#if PBL_API_EXISTS(touch_service_subscribe)
  if (return_space) {
    s_notes_return_layer = layer_create(GRect(0, content_bounds.size.h - 28, content_bounds.size.w, 28));
    layer_set_update_proc(s_notes_return_layer, paper_return_grip_draw);
    layer_add_child(s_notes_content_layer, s_notes_return_layer);
  }
#endif
}

static void notes_window_unload(Window *window) {
#if PBL_API_EXISTS(touch_service_subscribe)
  if (s_notes_return_layer) layer_destroy(s_notes_return_layer);
  s_notes_return_layer = NULL;
#endif
  notes_cancel_entry_animation();
#if PBL_API_EXISTS(touch_service_subscribe)
  touch_cancel_side_exit();
#endif
  if (s_notes_bar_layer) {
    layer_destroy(s_notes_bar_layer);
    s_notes_bar_layer = NULL;
  }
  menu_layer_destroy(s_notes_menu_layer);
  s_notes_menu_layer = NULL;
  if (s_notes_content_layer) {
    layer_destroy(s_notes_content_layer);
    s_notes_content_layer = NULL;
  }
  if (s_notes_backdrop_layer) {
    layer_destroy(s_notes_backdrop_layer);
    s_notes_backdrop_layer = NULL;
  }
}

static void show_notes_with_transition(bool from_left) {
  if (!s_notes_window) {
    s_notes_window = window_create();
    window_set_window_handlers(s_notes_window, (WindowHandlers){
      .load = notes_window_load,
      .unload = notes_window_unload,
      .appear = notes_window_appear,
    });
  }
  notes_cancel_entry_animation();
  s_notes_enter_from_left = from_left;
  if (s_notes_content_layer) {
    GRect frame = layer_get_frame(s_notes_content_layer);
    frame.origin.y = from_left ? -frame.size.h : 0;
    side_content_frame_set(s_notes_content_layer, frame);
  }
  window_stack_push(s_notes_window, !from_left);
  if (from_left && s_notes_content_layer) {
    GRect from = layer_get_frame(s_notes_content_layer);
    GRect to = from;
    to.origin.y = 0;
    s_notes_entry_animation = side_transition_create(
      s_notes_content_layer, from, to);
    if (s_notes_entry_animation) {
      Animation *animation =
        property_animation_get_animation(s_notes_entry_animation);
      animation_set_handlers(animation, (AnimationHandlers){
        .stopped = notes_entry_animation_stopped,
      }, NULL);
      animation_schedule(animation);
    } else {
      side_content_frame_set(s_notes_content_layer, to);
    }
  }
  s_notes_enter_from_left = false;
}

static void show_notes(void) {
#if PBL_API_EXISTS(touch_service_subscribe)
  show_notes_with_transition(s_touch_enabled);
#else
  show_notes_with_transition(false);
#endif
}

#if PBL_API_EXISTS(touch_service_subscribe)
static void show_notes_from_left(void) {
  show_notes_with_transition(true);
}
#endif

// ═══════════════════════════════════════════════════════════════════════════════
// Archive 子窗口 — 从 Notes 列表底部的 "Archive >" 入口打开
// ═══════════════════════════════════════════════════════════════════════════════

static void archive_bar_draw(Layer *layer, GContext *ctx) {
  draw_theme_header(ctx, "Archive", layer_get_bounds(layer).size.w);
}

static int archive_index_for_menu(const MenuIndex *idx) {
  if (!idx) return -1;
  int archived = s_note_count - s_note_active_count;
  return archived > 0 ? s_note_active_count + idx->row : -1;
}

static uint16_t archive_menu_sections(MenuLayer *menu, void *ctx) {
  return 1;
}

static uint16_t archive_menu_rows(MenuLayer *menu, uint16_t section, void *ctx) {
  int archived = s_note_count - s_note_active_count;
  return archived > 0 ? archived : 1;
}

static int16_t archive_menu_cell_height(MenuLayer *menu, MenuIndex *idx,
                                        void *ctx) {
  return 52;
}

static int16_t archive_header_height(MenuLayer *menu, uint16_t section,
                                     void *ctx) {
  return 20;
}

static void archive_draw_header(GContext *ctx, const Layer *cell_layer,
                                uint16_t section, void *data) {
  GRect bounds = layer_get_bounds(cell_layer);
  graphics_context_set_text_color(ctx, C_ACCENT);
  graphics_draw_text(ctx, "ARCHIVED",
    fonts_get_system_font(FONT_KEY_GOTHIC_14_BOLD),
    GRect(PBL_IF_ROUND_ELSE(29, 16), 1,
          bounds.size.w - PBL_IF_ROUND_ELSE(54, 28), 18),
    GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft, NULL);
}

static void archive_menu_draw(GContext *ctx, const Layer *cell_layer,
                              MenuIndex *idx, void *data) {
  GRect b = layer_get_bounds(cell_layer);
  MenuLayer *menu = (MenuLayer *)data;
  MenuIndex selected = menu_layer_get_selected_index(menu);
  bool highlighted =
    selected.row == idx->row && selected.section == idx->section;
  draw_wrist_menu_row_background(ctx, b, highlighted);
  int note_index = archive_index_for_menu(idx);
  if (note_index < 0 || note_index >= s_note_count) {
    graphics_context_set_text_color(ctx,
      highlighted ? C_ACCENT : GColorDarkGray);
    graphics_draw_text(ctx, "Nothing archived yet.",
      fonts_get_system_font(FONT_KEY_GOTHIC_18),
      b, GTextOverflowModeTrailingEllipsis,
      GTextAlignmentCenter, NULL);
    return;
  }
  WatchNoteEntry *note = &s_note_entries[note_index];
  int x_pad = PBL_IF_ROUND_ELSE(29, 16);
  int dot_x = x_pad + 4;
  graphics_context_set_stroke_color(ctx,
    highlighted ? C_ACCENT : GColorDarkGray);
  graphics_context_set_fill_color(ctx,
    highlighted ? C_ACCENT : GColorLightGray);
  if (note->todo || note->event) {
    graphics_draw_rect(ctx, GRect(dot_x - 4, b.size.h / 2 - 4, 8, 8));
    graphics_draw_line(ctx, GPoint(dot_x - 3, b.size.h / 2), GPoint(dot_x, b.size.h / 2 + 3));
    graphics_draw_line(ctx, GPoint(dot_x, b.size.h / 2 + 3), GPoint(dot_x + 4, b.size.h / 2 - 3));
  }
  int text_x = x_pad + 15;
  graphics_context_set_text_color(ctx,
    highlighted ? C_ACCENT : GColorDarkGray);
  graphics_draw_text(ctx, note->title,
    fonts_get_system_font(FONT_KEY_GOTHIC_18_BOLD),
    GRect(text_x, 2, b.size.w - text_x - 6, 22),
    GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft, NULL);
  graphics_context_set_text_color(ctx,
    highlighted ? GColorDarkGray : C_ACCENT);
  graphics_draw_text(ctx, note->due[0] ? note->due :
                    (note->event ? "Timeline" :
                     (note->todo ? "TODO" : "Note")),
    fonts_get_system_font(FONT_KEY_GOTHIC_14),
    GRect(text_x, 21, b.size.w - text_x - 6, 20),
    GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft, NULL);
}

static void archive_menu_select(MenuLayer *menu, MenuIndex *idx, void *ctx) {
  int note_index = archive_index_for_menu(idx);
  if (note_index < 0 || note_index >= s_note_count) return;
  s_selected_note_index = note_index;
  show_note_actions();
}

static void archive_window_load(Window *window) {
  Layer *root = window_get_root_layer(window);
  GRect b = layer_get_bounds(root);
  window_set_background_color(window, C_BG);
  GRect card = b;
  s_archive_menu_layer =
    menu_layer_create(
      GRect(card.origin.x, card.origin.y + THEME_HEADER_HEIGHT,
            card.size.w, card.size.h - THEME_HEADER_HEIGHT));
  menu_layer_set_callbacks(s_archive_menu_layer, s_archive_menu_layer,
      (MenuLayerCallbacks){
    .get_num_sections = archive_menu_sections,
    .get_num_rows = archive_menu_rows,
    .get_cell_height = archive_menu_cell_height,
    .get_header_height = archive_header_height,
    .draw_header = archive_draw_header,
    .draw_row = archive_menu_draw,
    .select_click = archive_menu_select,
  });
  menu_layer_set_normal_colors(s_archive_menu_layer, C_BG, C_TEXT_LIGHT);
  menu_layer_set_highlight_colors(
    s_archive_menu_layer, C_MENU_HIGHLIGHT, GColorWhite);
  menu_layer_set_click_config_onto_window(s_archive_menu_layer, window);
  scroll_layer_set_shadow_hidden(
    menu_layer_get_scroll_layer(s_archive_menu_layer), true);
  layer_add_child(root, menu_layer_get_layer(s_archive_menu_layer));
  s_archive_bar_layer =
    layer_create(GRect(card.origin.x, card.origin.y,
                       card.size.w, THEME_HEADER_HEIGHT));
  layer_set_update_proc(s_archive_bar_layer, archive_bar_draw);
  layer_add_child(root, s_archive_bar_layer);
}

static void archive_window_unload(Window *window) {
  if (s_archive_bar_layer) {
    layer_destroy(s_archive_bar_layer);
    s_archive_bar_layer = NULL;
  }
  menu_layer_destroy(s_archive_menu_layer);
  s_archive_menu_layer = NULL;
}

static void archive_window_appear(Window *window) {
  if (!s_archive_menu_layer || !s_archive_list_dirty) return;
  MenuIndex selection =
    menu_layer_get_selected_index(s_archive_menu_layer);
  MenuIndex safe_selection = { .section = 0, .row = 0 };
  menu_layer_set_selected_index(s_archive_menu_layer, safe_selection,
                                MenuRowAlignNone, false);
  menu_layer_reload_data(s_archive_menu_layer);
  uint16_t rows = archive_menu_rows(s_archive_menu_layer, 0, NULL);
  if (selection.row >= rows) selection.row = rows - 1;
  menu_layer_set_selected_index(s_archive_menu_layer, selection,
                                MenuRowAlignNone, false);
  s_archive_list_dirty = false;
}

static void show_archive(void) {
  if (!s_archive_window) {
    s_archive_window = window_create();
    window_set_window_handlers(s_archive_window, (WindowHandlers){
      .load = archive_window_load,
      .unload = archive_window_unload,
      .appear = archive_window_appear,
    });
  }
  window_stack_push(s_archive_window, true);
}

// ═══════════════════════════════════════════════════════════════════════════════
// 模型选择子窗口 (MenuLayer)
// ═══════════════════════════════════════════════════════════════════════════════
static uint16_t model_menu_get_num_rows(MenuLayer *menu, uint16_t section, void *ctx) {
  return s_model_count;
}

static int16_t model_menu_cell_height(MenuLayer *menu, MenuIndex *idx,
                                      void *ctx) {
  return 56;
}

static int16_t model_menu_header_height(MenuLayer *menu, uint16_t section,
                                        void *ctx) {
  return 20;
}

static void model_menu_draw_header(GContext *ctx, const Layer *cell_layer,
                                   uint16_t section, void *data) {
  GRect bounds = layer_get_bounds(cell_layer);
  graphics_context_set_text_color(ctx, C_ACCENT);
  graphics_draw_text(ctx, "AVAILABLE MODELS",
    fonts_get_system_font(FONT_KEY_GOTHIC_14_BOLD),
    GRect(PBL_IF_ROUND_ELSE(29, 16), 1,
          bounds.size.w - PBL_IF_ROUND_ELSE(54, 28), 18),
    GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft, NULL);
}

static void model_menu_draw_row(GContext *ctx, const Layer *cell_layer, MenuIndex *idx, void *data) {
  GRect bounds = layer_get_bounds(cell_layer);
  MenuLayer *menu = (MenuLayer *)data;
  MenuIndex selected = menu_layer_get_selected_index(menu);
  bool highlighted =
    selected.section == idx->section && selected.row == idx->row;
  int i = idx->row;
  bool active = (i == s_current_model_index);
  draw_wrist_menu_row_background(ctx, bounds, highlighted);

  int x_offset = PBL_IF_ROUND_ELSE(29, 16);

  const char *display = model_short_name(s_model_names[i]);
  const char *sub = active ? "Currently in use" : "Tap to switch";

  int badge_w = active ? 43 : 0;
  int text_right = active ? badge_w + 18 : 12;
  GRect name_rect = GRect(x_offset, 4,
                          bounds.size.w - x_offset - text_right, 23);
  GRect sub_rect = GRect(x_offset, 28,
                         bounds.size.w - x_offset - text_right, 19);

  graphics_context_set_text_color(
    ctx, highlighted ? C_ACCENT : GColorBlack);
  graphics_draw_text(ctx, display, fonts_get_system_font(FONT_KEY_GOTHIC_18_BOLD),
                     name_rect, GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft, NULL);
  graphics_context_set_text_color(
    ctx, highlighted ? GColorDarkGray :
      (active ? C_MENU_HIGHLIGHT : GColorDarkGray));
  graphics_draw_text(ctx, sub, fonts_get_system_font(FONT_KEY_GOTHIC_14),
                     sub_rect, GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft, NULL);
  if (active) {
    GRect badge = GRect(bounds.size.w - badge_w - 10,
                       bounds.size.h / 2 - 9, badge_w, 18);
    graphics_context_set_text_color(ctx, C_ACCENT);
    graphics_draw_text(ctx, "ACTIVE",
      fonts_get_system_font(FONT_KEY_GOTHIC_14_BOLD), badge,
      GTextOverflowModeTrailingEllipsis, GTextAlignmentCenter, NULL);
  }
}

static void model_menu_select(MenuLayer *menu, MenuIndex *idx, void *ctx) {
  int i = idx->row;
  if (i >= s_model_count) return;

  // 已经是当前模型，直接返回
  if (i == s_current_model_index) {
    window_stack_pop(true);
    return;
  }

  // 发送 SWITCH_MODEL 给手机
  DictionaryIterator *iter;
  if (app_message_outbox_begin(&iter) == APP_MSG_OK) {
    dict_write_cstring(iter, MESSAGE_KEY_SWITCH_MODEL, s_model_names[i]);
    app_message_outbox_send();
  }

  s_current_model_index = i;
  strncpy(s_current_model_display, s_model_names[i], MODEL_NAME_LEN - 1);
  s_current_model_display[MODEL_NAME_LEN - 1] = '\0';

  // 刷新主菜单的模型行
  if (s_menu_layer) {
    menu_layer_reload_data(s_menu_layer);
  }

  window_stack_pop(true);
}

static void model_bar_draw(Layer *layer, GContext *ctx) {
  draw_theme_header(ctx, "Models", layer_get_bounds(layer).size.w);
}

static void model_window_load(Window *window) {
  Layer *root = window_get_root_layer(window);
  GRect bounds = layer_get_bounds(root);

  window_set_background_color(window, C_BG);
  GRect card = bounds;

  s_model_menu_layer =
    menu_layer_create(
      GRect(card.origin.x, card.origin.y + THEME_HEADER_HEIGHT,
            card.size.w, card.size.h - THEME_HEADER_HEIGHT));
  menu_layer_set_callbacks(s_model_menu_layer, s_model_menu_layer, (MenuLayerCallbacks){
    .get_num_rows = model_menu_get_num_rows,
    .get_cell_height = model_menu_cell_height,
    .get_header_height = model_menu_header_height,
    .draw_header = model_menu_draw_header,
    .draw_row = model_menu_draw_row,
    .select_click = model_menu_select,
  });
  menu_layer_set_normal_colors(s_model_menu_layer, C_BG, C_TEXT_LIGHT);
  menu_layer_set_highlight_colors(
    s_model_menu_layer, C_MENU_HIGHLIGHT, GColorWhite);
  menu_layer_set_click_config_onto_window(s_model_menu_layer, window);
  scroll_layer_set_shadow_hidden(
    menu_layer_get_scroll_layer(s_model_menu_layer), true);
  layer_add_child(root, menu_layer_get_layer(s_model_menu_layer));
  s_model_bar_layer =
    layer_create(GRect(card.origin.x, card.origin.y,
                       card.size.w, THEME_HEADER_HEIGHT));
  layer_set_update_proc(s_model_bar_layer, model_bar_draw);
  layer_add_child(root, s_model_bar_layer);
}

static void model_window_unload(Window *window) {
  if (s_model_bar_layer) {
    layer_destroy(s_model_bar_layer);
    s_model_bar_layer = NULL;
  }
  menu_layer_destroy(s_model_menu_layer);
  s_model_menu_layer = NULL;
}

static void show_model_select(void) {
  if (!s_model_window) {
    s_model_window = window_create();
    window_set_window_handlers(s_model_window, (WindowHandlers){
      .load = model_window_load,
      .unload = model_window_unload,
    });
  }
  window_stack_push(s_model_window, true);
}

#if defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_FLINT)
// ═══════════════════════════════════════════════════════════════════════════════
// TTS 音量选择子窗口 (MenuLayer)
// ═══════════════════════════════════════════════════════════════════════════════
// A dedicated Paper control, not a scrolling list of percentages.
static void volume_draw(Layer *layer, GContext *ctx) {
  GRect b = layer_get_bounds(layer);
  graphics_context_set_fill_color(ctx, C_BG);
  graphics_fill_rect(ctx, b, 0, GCornerNone);
  draw_theme_header(ctx, "Volume", b.size.w);
  int x = 12, width = b.size.w - 24;
  graphics_context_set_text_color(ctx, GColorDarkGray);
  graphics_draw_text(ctx, "VOICE AUDIO", fonts_get_system_font(FONT_KEY_GOTHIC_14),
    GRect(x, b.size.h * 22 / 100, width, 20), GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft, NULL);
  char value[8];
  snprintf(value, sizeof(value), "%d%%", s_tts_volume);
  graphics_context_set_text_color(ctx, GColorBlack);
  graphics_draw_text(ctx, value, fonts_get_system_font(FONT_KEY_BITHAM_42_LIGHT),
    GRect(x, b.size.h * 34 / 100, width, 50), GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft, NULL);
  int gap = 4, cell = (width - gap * 9) / 10;
  for (int i = 0; i < 10; i++) {
    graphics_context_set_fill_color(ctx, i < s_tts_volume / 10 ? C_ACCENT : GColorLightGray);
    graphics_fill_rect(ctx, GRect(x + i * (cell + gap), b.size.h * 59 / 100, cell, 22), 0, GCornerNone);
  }
  graphics_context_set_text_color(ctx, GColorDarkGray);
  graphics_draw_text(ctx, "UP / DOWN to adjust", fonts_get_system_font(FONT_KEY_GOTHIC_14),
    GRect(x, b.size.h * 59 / 100 + 28, width, 20), GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft, NULL);
  graphics_draw_text(ctx, "Swipe right to return", fonts_get_system_font(FONT_KEY_GOTHIC_14),
    GRect(x, b.size.h - 25, width, 20), GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft, NULL);
}

static void volume_apply(int value) {
  int next = tts_clamp_volume(value);
  if (next != s_tts_volume) {
    s_tts_volume = next;
    persist_write_int(PERSIST_KEY_TTS_VOLUME, s_tts_volume);
    tts_apply_speaker_volume();
    if (s_tts_player_visible && s_canvas_layer) layer_mark_dirty(s_canvas_layer);
    if (s_settings_menu_layer) menu_layer_reload_data(s_settings_menu_layer);
  }
  if (s_volume_layer) layer_mark_dirty(s_volume_layer);
}

static void volume_commit(ClickRecognizerRef recognizer, void *context) {
  window_stack_pop(true);
}

static void volume_adjust(ClickRecognizerRef recognizer, void *context) {
  int delta = click_recognizer_get_button_id(recognizer) == BUTTON_ID_UP ? TTS_VOLUME_STEP : -TTS_VOLUME_STEP;
  volume_apply(s_tts_volume + delta);
}

static void volume_click_config(void *context) {
  window_single_repeating_click_subscribe(BUTTON_ID_UP, 150, volume_adjust);
  window_single_repeating_click_subscribe(BUTTON_ID_DOWN, 150, volume_adjust);
  window_single_click_subscribe(BUTTON_ID_SELECT, volume_commit);
}

static void volume_window_load(Window *window) {
  Layer *root = window_get_root_layer(window);
  s_tts_volume = tts_clamp_volume(s_tts_volume);
  window_set_background_color(window, C_BG);
  s_volume_layer = layer_create(layer_get_bounds(root));
  layer_set_update_proc(s_volume_layer, volume_draw);
  layer_add_child(root, s_volume_layer);
  window_set_click_config_provider(window, volume_click_config);
}

static void volume_window_unload(Window *window) {
  if (s_volume_layer) layer_destroy(s_volume_layer);
  s_volume_layer = NULL;
}

static void show_volume_select(void) {
  if (!s_volume_window) {
    s_volume_window = window_create();
    window_set_window_handlers(s_volume_window, (WindowHandlers){
      .load = volume_window_load,
      .unload = volume_window_unload,
    });
  }
  window_stack_push(s_volume_window, true);
}
#endif

static const char *s_paper_theme_names[] = {
  "Random", "Orange", "Violet", "Indigo", "Cobalt", "Oxford", "Red", "Deep Gray"
};

static void paper_theme_refresh(void) {
  s_paper_accent = s_fill_palette[s_theme_color >= 0 ?
    s_theme_color : s_paper_random_theme];
  s_bg_color = C_BG;
  // Redraw extant windows as well as Home; no list data or selection changes.
  Window *windows[] = {s_window, s_list_window, s_settings_window,
    s_controls_window, s_notes_window, s_archive_window, s_note_actions_window,
    s_model_window, s_paper_notice_window};
  for (unsigned i = 0; i < ARRAY_LENGTH(windows); i++)
    if (windows[i] && window_is_loaded(windows[i]))
      layer_mark_dirty(window_get_root_layer(windows[i]));
}

static uint16_t paper_notice_rows(MenuLayer *menu, uint16_t section, void *ctx) {
  return s_paper_notice_kind == 5 ? 8 : 2;
}

static int16_t paper_notice_height(MenuLayer *menu, MenuIndex *idx, void *ctx) {
  return 40;
}

static void paper_notice_draw(Layer *layer, GContext *ctx) {
  GRect b = layer_get_bounds(layer);
  graphics_context_set_fill_color(ctx, C_BG);
  graphics_fill_rect(ctx, b, 0, GCornerNone);
  const char *title = s_paper_notice_kind == 1 ? "Delete item?" :
    s_paper_notice_kind == 2 ? "Question kept" :
    s_paper_notice_kind == 3 ? "Voice input" :
    s_paper_notice_kind == 5 ? "Theme" :
    s_paper_notice_kind == 6 ? "Web search" : "Sync status";
  draw_theme_header(ctx, title, b.size.w);
  graphics_context_set_text_color(ctx, GColorBlack);
  graphics_draw_text(ctx, s_paper_notice_text,
    fonts_get_system_font(FONT_KEY_GOTHIC_14),
    GRect(PBL_IF_ROUND_ELSE(28, 12), THEME_HEADER_HEIGHT + 3,
      b.size.w - PBL_IF_ROUND_ELSE(56, 24), 48),
    GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft, NULL);
}

static void paper_notice_row(GContext *ctx, const Layer *cell, MenuIndex *idx, void *data) {
  GRect b = layer_get_bounds(cell);
  MenuIndex sel = menu_layer_get_selected_index(s_paper_notice_menu);
  bool active = sel.row == idx->row;
  draw_wrist_menu_row_background(ctx, b, active);
  const char *label = idx->row == 0 ? "Return" : "Dismiss";
  if (s_paper_notice_kind == 4 && idx->row == 0 &&
      strncmp(s_paper_notice_text, "Completed", 9) == 0) label = "View archive";
  if (s_paper_notice_kind == 1) label = idx->row == 0 ? "Keep item" : "Delete item";
  if (s_paper_notice_kind == 2) label = idx->row == 0 ?
    (s_pending_question && s_paper_can_review_question ? "Review question" : "Record again") : "View details";
  if (s_paper_notice_kind == 3) label = idx->row == 0 ? "Record again" : "Return home";
  if (s_paper_notice_kind == 5) label = s_paper_theme_names[idx->row];
  if (s_paper_notice_kind == 6) label = idx->row == 0 ? "Off" : "On";
  graphics_context_set_text_color(ctx, active ? C_ACCENT : GColorBlack);
  graphics_draw_text(ctx, label, fonts_get_system_font(FONT_KEY_GOTHIC_18_BOLD),
    GRect(PBL_IF_ROUND_ELSE(28, 12), 6, b.size.w - PBL_IF_ROUND_ELSE(56, 24), 26),
    GTextOverflowModeTrailingEllipsis, GTextAlignmentLeft, NULL);
}

static void paper_notice_apply(void *data) {
  s_paper_notice_action_timer = NULL;
  if (window_stack_get_top_window() != s_paper_notice_window) return;
  int kind = s_paper_notice_kind;
  int row = s_paper_notice_selected_row;
  window_stack_pop(false);
  if (kind == 1 && row == 1) {
    // A sync may reorder/shrink Notes while confirmation is visible. Resolve
    // the frozen ID, never a stale row number, before issuing deletion.
    for (int i = 0; i < s_note_count; i++) {
      if (strcmp(s_note_entries[i].id, s_paper_notice_note_id) == 0) {
        s_selected_note_index = i;
        queue_note_command("delete");
        if (window_stack_get_top_window() == s_note_actions_window)
          app_timer_register(10, delayed_pop_timer, NULL);
        break;
      }
    }
  } else if (kind == 4 && row == 0 &&
             strncmp(s_paper_notice_text, "Completed", 9) == 0) {
    show_archive();
  } else if ((kind == 2 || kind == 3) && row == 0) {
    // Always re-enter Review, never silently resubmit a timed-out action.
    if (kind == 2 && s_pending_question && s_paper_can_review_question) set_state(STATE_REVIEW);
    else {
      set_state(STATE_IDLE_READY);
      start_dictation_if_possible();
    }
  } else if (kind == 5 || kind == 6) {
    DictionaryIterator *iter;
    if (kind == 5) {
      s_theme_color = row - 1;
      persist_write_int(PERSIST_KEY_THEME_COLOR, s_theme_color);
      persist_write_int(PERSIST_KEY_PAPER_THEME_PENDING, 1);
      schedule_foreground_sync(5000);
      paper_theme_refresh();
    } else {
      s_web_search = row == 1;
      persist_write_int(PERSIST_KEY_WEB_SEARCH, s_web_search);
    }
    if (app_message_outbox_begin(&iter) == APP_MSG_OK) {
      if (kind == 5) dict_write_int32(iter, MESSAGE_KEY_THEME_COLOR, s_theme_color);
      else dict_write_uint8(iter, MESSAGE_KEY_SWITCH_WEB_SEARCH, s_web_search);
      app_message_outbox_send();
    }
    if (s_settings_menu_layer) menu_layer_reload_data(s_settings_menu_layer);
  }
}

static void paper_notice_select(MenuLayer *menu, MenuIndex *idx, void *ctx) {
  if (s_paper_notice_action_timer ||
      idx->row >= paper_notice_rows(menu, idx->section, ctx)) return;
  s_paper_notice_selected_row = idx->row;
  // Never destroy a MenuLayer while the SDK is dispatching its selection.
  s_paper_notice_action_timer = app_timer_register(20, paper_notice_apply, NULL);
}

static void paper_notice_load(Window *window) {
  Layer *root = window_get_root_layer(window);
  GRect b = layer_get_bounds(root);
  window_set_background_color(window, C_BG);
  int menu_y = THEME_HEADER_HEIGHT + 56;
  s_paper_notice_layer = layer_create(GRect(0, 0, b.size.w, menu_y));
  layer_set_update_proc(s_paper_notice_layer, paper_notice_draw);
  layer_add_child(root, s_paper_notice_layer);
  s_paper_notice_menu = menu_layer_create(GRect(0, menu_y, b.size.w, b.size.h - menu_y));
  menu_layer_set_callbacks(s_paper_notice_menu, NULL, (MenuLayerCallbacks){
    .get_num_rows = paper_notice_rows, .get_cell_height = paper_notice_height,
    .draw_row = paper_notice_row, .select_click = paper_notice_select,
  });
  menu_layer_set_normal_colors(s_paper_notice_menu, C_BG, GColorBlack);
  menu_layer_set_highlight_colors(s_paper_notice_menu, C_BG, GColorBlack);
  menu_layer_set_click_config_onto_window(s_paper_notice_menu, window);
  scroll_layer_set_shadow_hidden(menu_layer_get_scroll_layer(s_paper_notice_menu), true);
  layer_add_child(root, menu_layer_get_layer(s_paper_notice_menu));
  int row = s_paper_notice_kind == 5 ? s_theme_color + 1 :
    s_paper_notice_kind == 6 ? s_web_search : 0;
  menu_layer_set_selected_index(s_paper_notice_menu, (MenuIndex){0, row}, MenuRowAlignCenter, false);
}

static void paper_notice_unload(Window *window) {
  menu_layer_destroy(s_paper_notice_menu);
  s_paper_notice_menu = NULL;
  layer_destroy(s_paper_notice_layer);
  s_paper_notice_layer = NULL;
}

static void paper_notice_open(void *data) {
  s_paper_notice_timer = NULL;
  if (s_paper_notice_kind == 2 && !s_paper_request_failed &&
      s_state != STATE_REVIEW) return;
  if (!s_paper_notice_window) {
    s_paper_notice_window = window_create();
    window_set_window_handlers(s_paper_notice_window, (WindowHandlers){
      .load = paper_notice_load, .unload = paper_notice_unload,
    });
  }
  if (s_paper_notice_window && window_stack_get_top_window() != s_paper_notice_window)
    window_stack_push(s_paper_notice_window, true);
}

static void paper_show_notice(int kind, const char *text) {
  // Background acknowledgements must not turn an existing Keep/Delete or
  // Theme sheet into a different action under the user's finger.
  if (s_paper_notice_window &&
      window_stack_get_top_window() == s_paper_notice_window) return;
  if (s_paper_notice_timer &&
      (s_paper_notice_kind == 1 || s_paper_notice_kind == 5 ||
       s_paper_notice_kind == 6)) return;
  if (kind == 4 && (s_state == STATE_RECORDING || s_state == STATE_REVIEW ||
                   s_state == STATE_SENDING || s_state == STATE_THINKING)) return;
  s_paper_notice_kind = kind;
  utf8_safe_copy(s_paper_notice_text, sizeof(s_paper_notice_text), text);
  if (s_paper_notice_timer) app_timer_cancel(s_paper_notice_timer);
  s_paper_notice_timer = app_timer_register(300, paper_notice_open, NULL);
}

#if PBL_API_EXISTS(touch_service_subscribe)
// ═══════════════════════════════════════════════════════════════════════════════
// Paper choice sheets share the same white surface, text rows and safe
// selection as the rest of the app. Mutations only run on explicit selection.
// TouchService adapter — raw coordinates → shared gesture classifier → the
// same handlers used by physical buttons and MenuLayer callbacks.
// ═══════════════════════════════════════════════════════════════════════════════
static uint32_t touch_now_ms(void) {
  time_t seconds;
  uint16_t milliseconds;
  time_ms(&seconds, &milliseconds);
  return (uint32_t)seconds * 1000U + milliseconds;
}

static ScrollLayer *touch_active_scroll(void) {
  Window *top = window_stack_get_top_window();
  if (top == s_paper_notice_window && s_paper_notice_menu)
    return menu_layer_get_scroll_layer(s_paper_notice_menu);
  if (top == s_window &&
      (s_state == STATE_RESPONSE || s_state == STATE_REVIEW)) {
    return s_scroll_layer;
  }
  if (top == s_list_window && s_menu_layer)
    return menu_layer_get_scroll_layer(s_menu_layer);
  if (top == s_settings_window && s_settings_menu_layer)
    return menu_layer_get_scroll_layer(s_settings_menu_layer);
  if (top == s_controls_window && s_controls_menu_layer)
    return menu_layer_get_scroll_layer(s_controls_menu_layer);
  if (top == s_model_window && s_model_menu_layer)
    return menu_layer_get_scroll_layer(s_model_menu_layer);
  if (top == s_notes_window && s_notes_menu_layer)
    return menu_layer_get_scroll_layer(s_notes_menu_layer);
  if (top == s_archive_window && s_archive_menu_layer)
    return menu_layer_get_scroll_layer(s_archive_menu_layer);
  if (top == s_note_actions_window && s_note_actions_menu_layer)
    return menu_layer_get_scroll_layer(s_note_actions_menu_layer);
#if defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_FLINT)

#endif
  return NULL;
}

static bool touch_set_legacy_tts_scroll_offset(ScrollLayer *scroll, int16_t y) {
  if (!scroll) return false;
  GRect frame = layer_get_frame(scroll_layer_get_layer(scroll));
  GSize content = scroll_layer_get_content_size(scroll);
  int16_t min_y = (int16_t)(frame.size.h - content.h);
  if (min_y > 0) min_y = 0;
  int16_t clamped = y;
  if (clamped > 0) clamped = 0;
  if (clamped < min_y) clamped = min_y;
  GPoint offset = scroll_layer_get_content_offset(scroll);
  bool changed = offset.y != clamped;
  offset.y = clamped;
  scroll_layer_set_content_offset(scroll, offset, false);
  if (scroll == s_scroll_layer) s_user_scrolled = true;
  return changed;
}

static bool touch_set_scroll_offset(ScrollLayer *scroll, int16_t y) {
  if (!scroll) return false;
  GRect frame = layer_get_frame(scroll_layer_get_layer(scroll));
  GSize content = scroll_layer_get_content_size(scroll);
  int16_t min_y = (int16_t)(frame.size.h - content.h);
  if (min_y > 0) min_y = 0;
  int16_t clamped = y;
  if (clamped > 0) clamped = 0;
  if (clamped < min_y) clamped = min_y;
  GPoint offset = scroll_layer_get_content_offset(scroll);
  bool changed = offset.y != clamped;
  if (scroll == s_scroll_layer) s_user_scrolled = true;
  if (!changed) return false;
  // Only the footer page number depends on scrolling. Let ScrollLayer dirty
  // its own viewport; do not also invalidate the entire underlying canvas
  // for every touch sample, especially while the audio pump needs CPU time.
  int page_h = frame.size.h > 0 ? frame.size.h : 1;
  int pages = (content.h + page_h - 1) / page_h;
  int previous_page = offset.y <= min_y ? pages : -offset.y / page_h + 1;
  int next_page = clamped <= min_y ? pages : -clamped / page_h + 1;
  offset.y = clamped;
  scroll_layer_set_content_offset(scroll, offset, false);
  if (scroll == s_scroll_layer && previous_page != next_page) {
    layer_mark_dirty(s_canvas_layer);
  }
  return changed;
}

static void touch_inertia_tick(void *data) {
  s_touch_inertia_timer = NULL;
  ScrollLayer *active = touch_active_scroll();
  if (!active || active != s_touch_scroll_target ||
      s_touch_inertia_elapsed >= 800 ||
      (s_touch_inertia_velocity > -30 && s_touch_inertia_velocity < 30)) {
    s_touch_inertia_velocity = 0;
    return;
  }
#if defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_FLINT)
  if (s_tts_playing || s_tts_loading) {
    s_touch_inertia_velocity = 0;
    return;
  }
#endif
  GPoint offset = scroll_layer_get_content_offset(active);
  int delta = 0;
  s_touch_inertia_motion.velocity = s_touch_inertia_velocity;
  if (!inertia_step(&s_touch_inertia_motion, &delta)) {
    s_touch_inertia_velocity = 0;
    return;
  }
  int16_t next_y = (int16_t)(offset.y + delta);
  // Keep sub-pixel remainder even if this tick produces no whole pixel.
  if (delta && !touch_set_scroll_offset(active, next_y)) {
    s_touch_inertia_velocity = 0;
    return;
  }
  s_touch_inertia_velocity = (int16_t)s_touch_inertia_motion.velocity;
  s_touch_inertia_elapsed += TOUCH_INERTIA_FRAME_MS;
  s_touch_inertia_timer =
    app_timer_register(TOUCH_INERTIA_FRAME_MS, touch_inertia_tick, NULL);
}

static void touch_cancel_motion(void) {
  if (s_touch_inertia_timer) {
    app_timer_cancel(s_touch_inertia_timer);
    s_touch_inertia_timer = NULL;
  }
  if (s_touch_press_timer) {
    app_timer_cancel(s_touch_press_timer);
    s_touch_press_timer = NULL;
  }
  if (s_touch_menu_press_active && s_touch_pressed_menu) {
    menu_layer_set_selected_index(
      s_touch_pressed_menu, s_touch_previous_menu_index,
      MenuRowAlignNone, false);
  }
  s_touch_menu_press_active = false;
  s_touch_pressed_menu = NULL;
  s_touch_pressed_kind = TOUCH_DEFER_NONE;
  s_touch_inertia_velocity = 0;
  inertia_reset(&s_touch_inertia_motion);
  s_touch_inertia_elapsed = 0;
  s_touch_defer_scroll_until_liftoff = false;
}

static void side_exit_animation_stopped(Animation *animation, bool finished,
                                        void *context) {
  if (!s_side_exit_animation) return;
  PropertyAnimation *property = s_side_exit_animation;
  s_side_exit_animation = NULL;
  property_animation_destroy(property);
  if (finished) {
    Window *top = window_stack_get_top_window();
    if (top == s_list_window || top == s_notes_window)
      window_stack_pop(false);
  }
}

static void touch_cancel_side_exit(void) {
  if (!s_side_exit_animation) return;
  animation_unschedule(
    property_animation_get_animation(s_side_exit_animation));
}

static void touch_start_side_exit(Window *window) {
  if (s_side_exit_animation) return;
  Layer *content = NULL;
  bool exit_right = false;
  if (window == s_list_window && s_menu_content_layer) {
    menu_cancel_entry_animation();
    content = s_menu_content_layer;
    exit_right = true;
  } else if (window == s_notes_window && s_notes_content_layer) {
    notes_cancel_entry_animation();
    content = s_notes_content_layer;
  }
  if (!content) {
    window_stack_pop(false);
    return;
  }

  GRect from = layer_get_frame(content);
  GRect to = from;
  to.origin.y = exit_right ? s_height : -from.size.h;
  s_side_exit_animation = side_transition_create(content, from, to);
  if (!s_side_exit_animation) {
    window_stack_pop(false);
    return;
  }
  Animation *animation =
    property_animation_get_animation(s_side_exit_animation);
  animation_set_handlers(animation, (AnimationHandlers){
    .stopped = side_exit_animation_stopped,
  }, NULL);
  animation_schedule(animation);
}

static MenuLayer *touch_menu_for_kind(TouchDeferredKind kind) {
  switch (kind) {
    case TOUCH_DEFER_PAPER_NOTICE: return s_paper_notice_menu;
    case TOUCH_DEFER_MENU: return s_menu_layer;
    case TOUCH_DEFER_SETTINGS: return s_settings_menu_layer;
    case TOUCH_DEFER_CONTROLS: return s_controls_menu_layer;
    case TOUCH_DEFER_MODEL: return s_model_menu_layer;
    case TOUCH_DEFER_NOTES: return s_notes_menu_layer;
    case TOUCH_DEFER_ARCHIVE: return s_archive_menu_layer;
    case TOUCH_DEFER_NOTE_ACTION: return s_note_actions_menu_layer;
#if defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_FLINT)
    case TOUCH_DEFER_VOLUME: return NULL;
#endif
    default: break;
  }
  return NULL;
}

static bool touch_menu_index_at(TouchDeferredKind kind, int16_t screen_y,
                                MenuIndex *index) {
  MenuLayer *menu = touch_menu_for_kind(kind);
  if (!menu || !index) return false;
  Layer *layer = menu_layer_get_layer(menu);
  GRect frame = layer_get_frame(layer);
  int16_t screen_origin_y = frame.origin.y;
  if (screen_y < screen_origin_y ||
      screen_y >= screen_origin_y + frame.size.h) return false;
  ScrollLayer *scroll = menu_layer_get_scroll_layer(menu);
  GPoint offset = scroll_layer_get_content_offset(scroll);
  int content_y = screen_y - screen_origin_y - offset.y;
  if (content_y < 0) return false;

  if (kind == TOUCH_DEFER_MENU) {
    int chat_rows = s_chat_count > 0 ? s_chat_count : 1;
    return wrist_touch_two_section_row_at(
      content_y, 0, menu_fixed_rows(), 48, 20,
      (uint16_t)chat_rows, 48, &index->section, &index->row);
  }
  if (kind == TOUCH_DEFER_NOTES) {
    int active_rows = s_note_active_count > 0 ? s_note_active_count : 1;
    return wrist_touch_two_section_row_at(
      content_y, 20, (uint16_t)active_rows, 48, 0, 1, 48,
      &index->section, &index->row);
  }
  if (kind == TOUCH_DEFER_SETTINGS) {
    int row = content_y / 52;
    if (row < 0 || row >= settings_row_count()) return false;
    index->section = 0;
    index->row = (uint16_t)row;
    return true;
  }
  if (kind == TOUCH_DEFER_PAPER_NOTICE) {
    int row = content_y / 40;
    if (row >= paper_notice_rows(NULL, 0, NULL)) return false;
    index->section = 0;
    index->row = row;
    return true;
  }
  if (kind == TOUCH_DEFER_MODEL) {
    if (content_y < 20) return false;
    int row = (content_y - 20) / 56;
    if (row < 0 || row >= s_model_count) return false;
    index->section = 0;
    index->row = (uint16_t)row;
    return true;
  }
  if (kind == TOUCH_DEFER_ARCHIVE) {
    if (content_y < 20) return false;
    int rows = s_note_count - s_note_active_count;
    if (rows <= 0) rows = 1;
    int row = (content_y - 20) / 52;
    if (row < 0 || row >= rows) return false;
    index->section = 0;
    index->row = (uint16_t)row;
    return true;
  }
  if (kind == TOUCH_DEFER_NOTE_ACTION) {
    int row = content_y < 88 ? 0 : 1 + (content_y - 88) / 52;
    if (row < 0 || row >= 4) return false;
    index->section = 0;
    index->row = (uint16_t)row;
    return true;
  }

  int rows = 0;
  if (kind == TOUCH_DEFER_CONTROLS)
    rows = ARRAY_LENGTH(s_control_titles);
#if defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_FLINT)
  else if (kind == TOUCH_DEFER_VOLUME)
    rows = (TTS_VOLUME_MAX - TTS_VOLUME_MIN) / TTS_VOLUME_STEP + 1;
#endif
  if (rows <= 0) rows = 1;
  int row_height = 44;
#if defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_FLINT)
  if (kind == TOUCH_DEFER_VOLUME) row_height = 48;
#endif
  int row = content_y / row_height;
  if (row < 0 || row >= rows) return false;
  index->section = 0;
  index->row = (uint16_t)row;
  return true;
}

static TouchDeferredKind touch_active_menu_kind(void) {
  Window *top = window_stack_get_top_window();
  if (top == s_paper_notice_window) return TOUCH_DEFER_PAPER_NOTICE;
  if (top == s_list_window) return TOUCH_DEFER_MENU;
  if (top == s_settings_window) return TOUCH_DEFER_SETTINGS;
  if (top == s_controls_window) return TOUCH_DEFER_CONTROLS;
  if (top == s_model_window) return TOUCH_DEFER_MODEL;
  if (top == s_notes_window) return TOUCH_DEFER_NOTES;
  if (top == s_archive_window) return TOUCH_DEFER_ARCHIVE;
  if (top == s_note_actions_window) return TOUCH_DEFER_NOTE_ACTION;
#if defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_FLINT)

#endif
  return TOUCH_DEFER_NONE;
}

static void touch_deferred_action(void *data) {
  s_touch_action_timer = NULL;
  TouchDeferredKind kind = s_touch_deferred_kind;
  MenuIndex index = s_touch_deferred_index;
  s_touch_deferred_kind = TOUCH_DEFER_NONE;
  switch (kind) {
    case TOUCH_DEFER_PAPER_NOTICE:
      if (window_stack_get_top_window() == s_paper_notice_window && s_paper_notice_menu)
        paper_notice_select(s_paper_notice_menu, &index, NULL);
      break;
    case TOUCH_DEFER_MENU:
      if (window_stack_get_top_window() == s_list_window && s_menu_layer)
        menu_select_click(s_menu_layer, &index, NULL);
      break;
    case TOUCH_DEFER_SETTINGS:
      if (window_stack_get_top_window() == s_settings_window &&
          s_settings_menu_layer)
        settings_menu_select(s_settings_menu_layer, &index, NULL);
      break;
    case TOUCH_DEFER_CONTROLS:
      break;  // Controls is reference-only.
    case TOUCH_DEFER_MODEL:
      if (window_stack_get_top_window() == s_model_window &&
          s_model_menu_layer)
        model_menu_select(s_model_menu_layer, &index, NULL);
      break;
    case TOUCH_DEFER_NOTES:
      if (window_stack_get_top_window() == s_notes_window &&
          s_notes_menu_layer)
        notes_select(s_notes_menu_layer, &index, NULL);
      break;
    case TOUCH_DEFER_ARCHIVE:
      if (window_stack_get_top_window() == s_archive_window &&
          s_archive_menu_layer)
        archive_menu_select(s_archive_menu_layer, &index, NULL);
      break;
    case TOUCH_DEFER_NOTE_ACTION:
      if (window_stack_get_top_window() == s_note_actions_window &&
          s_note_actions_menu_layer)
        note_action_select(s_note_actions_menu_layer, &index, NULL);
      break;
#if defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_FLINT)
    case TOUCH_DEFER_VOLUME:
      if (window_stack_get_top_window() == s_volume_window)
        volume_commit(NULL, NULL);
      break;
#endif
    default: break;
  }
}

static void touch_schedule_menu_action(TouchDeferredKind kind,
                                       MenuIndex index,
                                       uint32_t delay_ms) {
  if (s_touch_action_timer) {
    app_timer_cancel(s_touch_action_timer);
    s_touch_action_timer = NULL;
  }
  s_touch_deferred_kind = kind;
  s_touch_deferred_index = index;
  s_touch_action_timer =
    app_timer_register(delay_ms, touch_deferred_action, NULL);
}

static bool touch_in_logo(int16_t x, int16_t y) {
  // Paper has no circular logo. The whole Home content is the voice target;
  // keep the two 28px navigation grips outside the double-tap hit region.
  return x >= 0 && x < s_width && y >= 28 && y < s_height - 28;
}

static bool touch_is_near_last_content_tap(int16_t x, int16_t y) {
  int32_t dx = x - s_last_content_tap_x;
  int32_t dy = y - s_last_content_tap_y;
  return dx * dx + dy * dy <= 24 * 24;
}

static bool touch_is_busy(void) {
  return s_state == STATE_SENDING || s_state == STATE_THINKING ||
    s_state == STATE_SHRINKING || s_state == STATE_EXPANDING;
}

static void touch_go_back(void) {
  Window *top = window_stack_get_top_window();
  WristTouchPage page = top != s_window ? WRIST_TOUCH_PAGE_SECONDARY :
    (touch_is_busy() ? WRIST_TOUCH_PAGE_ROOT_BUSY :
     (s_state == STATE_RESPONSE ? WRIST_TOUCH_PAGE_ROOT_RESPONSE :
      (s_state == STATE_REVIEW ? WRIST_TOUCH_PAGE_ROOT_REVIEW :
       (s_state == STATE_RECORDING ? WRIST_TOUCH_PAGE_ROOT_RECORDING :
        WRIST_TOUCH_PAGE_ROOT_IDLE))));
  switch (wrist_touch_back_route(page)) {
    case WRIST_TOUCH_BACK_POP:
      window_stack_pop(true);
      break;
    case WRIST_TOUCH_BACK_REJECT_BUSY:
      vibes_double_pulse();
      break;
    case WRIST_TOUCH_BACK_RESPONSE_HOME:
      vibes_short_pulse();
      leave_response(false);
      break;
    case WRIST_TOUCH_BACK_CANCEL_REVIEW:
      if (s_pending_question) {
        free(s_pending_question);
        s_pending_question = NULL;
      }
      text_layer_set_text(s_reply_layer, "");
      vibes_short_pulse();
      set_state(STATE_IDLE_READY);
      break;
    default:
      // Root Home never exits through touch. Physical BACK remains the exit.
      vibes_double_pulse();
      break;
  }
}

static void touch_handle_tap(int16_t x, int16_t y, uint32_t now_ms) {
  Window *top = window_stack_get_top_window();
  if (top == s_window) {
    if (touch_is_busy() && touch_in_logo(x, y)) {
      s_last_logo_tap_ms = 0;
      vibes_double_pulse();
      return;
    }
    if ((s_state == STATE_IDLE_READY || s_state == STATE_IDLE_NO_KEY) &&
        touch_in_logo(x, y)) {
      if (wrist_touch_is_double_tap(s_last_logo_tap_ms, now_ms)) {
        s_last_logo_tap_ms = 0;
        if (s_state == STATE_IDLE_READY) {
          vibes_short_pulse();
          s_dictation_interrupt_retry_used = false;
          start_dictation_if_possible();
        } else {
          vibes_double_pulse();
        }
      } else {
        s_last_logo_tap_ms = now_ms;
        s_heartbeat = 2;
        layer_mark_dirty(s_canvas_layer);
      }
      return;
    }
    if (s_state == STATE_RESPONSE) {
#if defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_FLINT)
      if (x >= s_width - 40 && y >= 0 && y < 40) {
        s_last_logo_tap_ms = 0;
        vibes_short_pulse();
        if (s_tts_playing || s_tts_loading) {
          tts_stop_with_reason(TD_USER);
          tts_cancel_remote();
        } else {
          down_long_handler(NULL, NULL);
        }
        layer_mark_dirty(s_canvas_layer);
        return;
      }
#endif
      if (wrist_touch_is_double_tap(s_last_logo_tap_ms, now_ms) &&
          touch_is_near_last_content_tap(x, y)) {
        s_last_logo_tap_ms = 0;
#if defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_FLINT)
        if (s_tts_playing || s_tts_loading) {
          tts_stop_with_reason(TD_NAVIGATION);
          tts_cancel_remote();
        }
#endif
        vibes_short_pulse();
        select_handler(NULL, NULL);
      } else {
        s_last_logo_tap_ms = now_ms;
        s_last_content_tap_x = x;
        s_last_content_tap_y = y;
      }
      return;
    }
    s_last_logo_tap_ms = 0;
    if (s_state == STATE_REVIEW &&
        y >= REVIEW_BUTTON_HIT_TOP && y <= REVIEW_BUTTON_HIT_BOTTOM) {
      vibes_short_pulse();
      if (x < s_width / 2)
        down_handler(NULL, NULL);
      else
        send_pending_question();
      return;
    }
    return;
  }

#if defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_FLINT)
  if (top == s_volume_window) {
    if (y >= s_height - 38) {
      touch_schedule_menu_action(TOUCH_DEFER_VOLUME, (MenuIndex){0, 0}, 1);
    } else if (y >= s_height * 59 / 100 - 12 && y <= s_height * 59 / 100 + 34) {
      int level = (x - 12) * 10 / (s_width - 24) + 1;
      volume_apply(level * 10);
    }
    return;
  }
#endif

  TouchDeferredKind kind = touch_active_menu_kind();
  s_last_logo_tap_ms = 0;
  if (kind != TOUCH_DEFER_NONE && kind == s_touch_pressed_kind) {
    // Do not show a pressed row until Liftoff proves this was a tap. A slow
    // scroll therefore has no accidental highlight, while a tap stays visibly
    // confirmed long enough to explain the page transition that follows.
    MenuLayer *menu = touch_menu_for_kind(kind);
    if (menu) {
      menu_layer_set_selected_index(
        menu, s_touch_pressed_index, MenuRowAlignNone, false);
      touch_schedule_menu_action(kind, s_touch_pressed_index,
                                 TOUCH_MENU_TAP_CONFIRM_MS);
    }
  }
  s_touch_pressed_kind = TOUCH_DEFER_NONE;
}

// Commit navigation outside the raw touch callback. Destination windows own
// their full lifecycle: no temporary preview hierarchy or second handoff.
static void home_drag_cancel(void) {
  if (s_home_navigation_timer) {
    app_timer_cancel(s_home_navigation_timer);
    s_home_navigation_timer = NULL;
  }
  s_home_pull = 0;
  s_touch_gesture.active = false;
}

static void home_navigation_commit(void *data) {
  s_home_navigation_timer = NULL;
  if (window_stack_get_top_window() != s_window ||
      (s_state != STATE_IDLE_READY && s_state != STATE_IDLE_NO_KEY)) return;
  if (data) show_notes_from_left();
  else show_chat_list();
}

static void touch_event_handler(const TouchEvent *event, void *context) {
  if (!event || !s_touch_enabled) return;
#if defined(PBL_PLATFORM_EMERY)
  // Consume the WHOLE player-origin gesture, even if speech completes while
  // the finger is down. No body scrolling, inertia, history pull or redraw.
  if (window_stack_get_top_window() == s_window &&
      (s_tts_player_visible || s_tts_player_touch_active)) {
    if (event->type == TouchEvent_Touchdown) {
      s_tts_player_touch_active = true;
      s_tts_player_touch_start = GPoint(event->x, event->y);
      tts_diag_touch();
    } else if (event->type == TouchEvent_Liftoff && s_tts_player_touch_active) {
      s_tts_player_touch_active = false;
      if (!s_tts_player_visible) return;
      int dx = event->x - s_tts_player_touch_start.x;
      int dy = event->y - s_tts_player_touch_start.y;
      bool tap = abs(dx) < 10 && abs(dy) < 10;
      GRect stop = tts_player_stop_rect(), meter = tts_player_meter_rect();
      if ((dx >= 35 && abs(dy) < dx) ||
          (tap && grect_contains_point(&stop, &s_tts_player_touch_start))) {
        tts_stop_with_reason(TD_USER);
        tts_cancel_remote();
      } else if (tap && grect_contains_point(&meter, &s_tts_player_touch_start)) {
        int level = (s_tts_player_touch_start.x - meter.origin.x) * 10 / meter.size.w + 1;
        volume_apply(level * 10);
      }
    }
    return;
  }
#endif
  // Dictation is a modal Pebble OS surface. Some touch-capable firmware still
  // forwards raw touches to the covered watch app; consume every such event
  // before beginning/classifying a gesture so a swipe cannot reveal Wrist AI,
  // cancel recording, open a menu or leave a stale gesture for the next page.
  if (s_state == STATE_RECORDING || s_dictation_session) {
    s_touch_gesture.active = false;
    s_touch_scroll_target = NULL;
    s_touch_pressed_review_left = false;
    s_touch_pressed_review_right = false;
    s_touch_pressed_tts = false;
    s_touch_menu_press_active = false;
    s_touch_pressed_menu = NULL;
    s_touch_pressed_kind = TOUCH_DEFER_NONE;
    s_touch_defer_scroll_until_liftoff = false;
    s_last_logo_tap_ms = 0;
    return;
  }
  // Give fresh input priority over inertial redraws. Do this before every
  // animation/window guard so a real Touchdown can never sit behind the
  // app-owned scrolling tail.
  if (event->type == TouchEvent_Touchdown &&
      (s_touch_inertia_timer || s_touch_inertia_velocity != 0)) {
    APP_LOG(APP_LOG_LEVEL_INFO,
            "Touchdown interrupted inertia velocity=%d elapsed=%u",
            (int)s_touch_inertia_velocity, (unsigned)s_touch_inertia_elapsed);
    touch_cancel_motion();
  }
  if (s_home_navigation_timer) return;
  uint32_t now_ms = touch_now_ms();
  if (s_side_exit_animation || s_menu_entry_animation ||
      s_notes_entry_animation) return;
  if (event->type == TouchEvent_Touchdown) {
    touch_cancel_motion();
    s_home_pull = 0;
    s_side_grip_pull = 0;
    wrist_touch_begin(&s_touch_gesture, event->x, event->y, now_ms);
    s_touch_scroll_target = touch_active_scroll();
    Window *start_top = window_stack_get_top_window();
    s_touch_side_return = false;
    if (s_touch_scroll_target && (start_top == s_list_window || start_top == s_notes_window)) {
      GPoint offset = scroll_layer_get_content_offset(s_touch_scroll_target);
      GRect frame = layer_get_frame(scroll_layer_get_layer(s_touch_scroll_target));
      GSize size = scroll_layer_get_content_size(s_touch_scroll_target);
      int min_y = frame.size.h - size.h;
      if (min_y > 0) min_y = 0;
      s_touch_side_return = start_top == s_list_window ?
        (event->y < 28 || offset.y == 0) :
        (event->y >= s_height - 28 || offset.y <= min_y);
      if (event->y < 28 && start_top == s_list_window) s_touch_scroll_target = NULL;
      if (event->y >= s_height - 28 && start_top == s_notes_window) s_touch_scroll_target = NULL;
    }
    if (s_touch_scroll_target) {
      s_touch_scroll_start_offset =
        scroll_layer_get_content_offset(s_touch_scroll_target);
    }
    s_touch_defer_scroll_until_liftoff = false;
#if defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_FLINT)
    if (s_touch_scroll_target == s_scroll_layer &&
        s_state == STATE_RESPONSE &&
        (s_tts_playing || s_tts_loading)) {
      s_touch_defer_scroll_until_liftoff = true;
      tts_diag_touch();
    }
#endif
    s_touch_pressed_review_left =
      s_state == STATE_REVIEW &&
      event->y >= REVIEW_BUTTON_HIT_TOP &&
      event->y <= REVIEW_BUTTON_HIT_BOTTOM &&
      event->x < s_width / 2;
    s_touch_pressed_review_right =
      s_state == STATE_REVIEW &&
      event->y >= REVIEW_BUTTON_HIT_TOP &&
      event->y <= REVIEW_BUTTON_HIT_BOTTOM &&
      event->x >= s_width / 2;
#if defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_FLINT)
    s_touch_pressed_tts =
      s_state == STATE_RESPONSE &&
      event->x >= s_width - 40 && event->y >= 0 && event->y < 40;
#endif
    TouchDeferredKind kind = touch_active_menu_kind();
    s_touch_pressed_kind = TOUCH_DEFER_NONE;
    MenuIndex index;
    // The edge strip is exclusively reserved for Back. Do not flash a row
    // highlight while the finger is beginning a navigation gesture.
    bool in_card_return_target =
      (window_stack_get_top_window() == s_list_window && event->y < 28) ||
      (window_stack_get_top_window() == s_notes_window && event->y >= s_height - 28);
    if (!in_card_return_target &&
        kind != TOUCH_DEFER_NONE &&
        touch_menu_index_at(kind, event->y, &index)) {
      MenuLayer *menu = touch_menu_for_kind(kind);
      if (menu) {
        s_touch_pressed_menu = menu;
        s_touch_pressed_kind = kind;
        s_touch_pressed_index = index;
        s_touch_previous_menu_index =
          menu_layer_get_selected_index(menu);
        s_touch_menu_press_active = false;
      }
    }
    layer_mark_dirty(s_canvas_layer);
#if defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_FLINT)
    if (s_tts_control_layer) layer_mark_dirty(s_tts_control_layer);
#endif
    return;
  }

  if (!s_touch_gesture.active) return;

  if (event->type == TouchEvent_PositionUpdate) {
    wrist_touch_update(&s_touch_gesture, event->x, event->y, now_ms);
    if (window_stack_get_top_window() == s_window &&
        (s_state == STATE_IDLE_READY || s_state == STATE_IDLE_NO_KEY) &&
        s_touch_gesture.axis == WRIST_TOUCH_AXIS_VERTICAL) {
      int pull = event->y - s_touch_gesture.start_y;
      s_home_pull = pull > 18 ? 18 : (pull < -18 ? -18 : pull);
      layer_mark_dirty(s_canvas_layer);
    }
    if (s_touch_side_return && s_touch_gesture.axis == WRIST_TOUCH_AXIS_VERTICAL) {
      Window *top = window_stack_get_top_window();
      int delta = event->y - s_touch_gesture.start_y;
      int pull = top == s_notes_window ? -delta : delta;
      s_side_grip_pull = pull < 0 ? 0 : (pull > 18 ? 18 : pull);
      if (top == s_list_window && s_menu_return_layer) layer_mark_dirty(s_menu_return_layer);
      if (top == s_notes_window && s_notes_return_layer) layer_mark_dirty(s_notes_return_layer);
    }
    if (s_touch_scroll_target) {
      int16_t next_y = (int16_t)(
        s_touch_scroll_start_offset.y +
        event->y - s_touch_gesture.start_y);
#if defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_FLINT)
      if (s_touch_scroll_target == s_scroll_layer &&
          s_state == STATE_RESPONSE &&
          (s_tts_playing || s_tts_loading)) {
        s_touch_defer_scroll_until_liftoff = true;
      }
#endif
      if (s_touch_defer_scroll_until_liftoff) {
        // Speech mode: no live tracking or scroll redraws. One page is
        // committed at Liftoff, regardless of drag length or sample count.
      } else if (s_touch_gesture.axis == WRIST_TOUCH_AXIS_VERTICAL) {
        touch_set_scroll_offset(s_touch_scroll_target, next_y);
      }
    }
    if (s_touch_gesture.max_abs_dx > 10 ||
        s_touch_gesture.max_abs_dy > 10) {
      if (s_touch_press_timer) {
        app_timer_cancel(s_touch_press_timer);
        s_touch_press_timer = NULL;
      }
      bool press_visual_changed =
        s_touch_menu_press_active ||
        s_touch_pressed_review_left ||
        s_touch_pressed_review_right ||
        s_touch_pressed_tts;
      if (s_touch_menu_press_active && s_touch_pressed_menu) {
        menu_layer_set_selected_index(
          s_touch_pressed_menu, s_touch_previous_menu_index,
          MenuRowAlignNone, false);
        s_touch_menu_press_active = false;
        s_touch_pressed_menu = NULL;
        s_touch_pressed_kind = TOUCH_DEFER_NONE;
      }
      s_touch_pressed_review_left = false;
      s_touch_pressed_review_right = false;
      s_touch_pressed_tts = false;
      if (press_visual_changed)
        layer_mark_dirty(s_canvas_layer);
#if defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_FLINT)
      if (press_visual_changed && s_tts_control_layer)
        layer_mark_dirty(s_tts_control_layer);
#endif
    }
    return;
  }

  if (event->type != TouchEvent_Liftoff) return;
  if (s_touch_press_timer) {
    app_timer_cancel(s_touch_press_timer);
    s_touch_press_timer = NULL;
  }
  WristTouchAxis axis = s_touch_gesture.axis;
  int16_t velocity_y = wrist_touch_velocity_y(&s_touch_gesture);
  // Match Reader: holding still before release intentionally cancels a fling.
  if (now_ms - s_touch_gesture.last_ms >= 120) velocity_y = 0;
  bool tts_reply_touch = s_touch_defer_scroll_until_liftoff;
  int16_t tts_reply_drag_y =
    (int16_t)(event->y - s_touch_gesture.start_y);
  bool is_home = window_stack_get_top_window() == s_window &&
    (s_state == STATE_IDLE_READY || s_state == STATE_IDLE_NO_KEY);
  bool is_response = window_stack_get_top_window() == s_window &&
    s_state == STATE_RESPONSE;
  bool history_previous_pull = false;
  bool history_next_pull = false;
  if (!tts_reply_touch && is_response && s_touch_scroll_target == s_scroll_layer &&
      !s_history_request_pending) {
    int16_t min_y = reply_scroll_min_offset();
    history_previous_pull = s_touch_scroll_start_offset.y == 0 &&
      wrist_touch_is_response_history_pull(
        &s_touch_gesture, event->x, event->y, now_ms, s_height, true);
    history_next_pull = s_history_turn_offset > 0 &&
      s_touch_scroll_start_offset.y == min_y &&
      wrist_touch_is_response_history_pull(
        &s_touch_gesture, event->x, event->y, now_ms, s_height, false);
  }
  bool classify_home = is_home || is_response ||
    (window_stack_get_top_window() == s_window && touch_is_busy());
  Window *finish_top = window_stack_get_top_window();
  bool is_sheet = finish_top == s_list_window || finish_top == s_notes_window;
  bool card_return = is_sheet && s_touch_side_return &&
    wrist_touch_is_sheet_return(&s_touch_gesture, event->y, now_ms, s_height,
                               finish_top == s_list_window);
  WristTouchAction action = is_home ? wrist_touch_finish_vertical_home(
    &s_touch_gesture, event->x, event->y, now_ms, s_width, s_height) : wrist_touch_finish(
    &s_touch_gesture, event->x, event->y, now_ms,
    s_width, s_height, classify_home);
#if defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_FLINT)
  if (finish_top == s_volume_window && axis == WRIST_TOUCH_AXIS_HORIZONTAL &&
      event->x - s_touch_gesture.start_x >= s_width * 30 / 100 &&
      now_ms - s_touch_gesture.start_ms <= 700) action = WRIST_TOUCH_BACK;
#endif
  action = wrist_touch_resolve_response_action(action, is_response);
  if (is_sheet && action == WRIST_TOUCH_BACK) action = WRIST_TOUCH_NONE;
  s_home_pull = 0;
  s_side_grip_pull = 0;
  if (s_menu_return_layer) layer_mark_dirty(s_menu_return_layer);
  if (s_notes_return_layer) layer_mark_dirty(s_notes_return_layer);
  bool tts_reply_scrolled =
    tts_reply_touch && s_touch_gesture.axis == WRIST_TOUCH_AXIS_VERTICAL &&
    (tts_reply_drag_y <= -18 || tts_reply_drag_y >= 18);
  if (tts_reply_touch && action != WRIST_TOUCH_TAP) {
    APP_LOG(APP_LOG_LEVEL_INFO,
            "TTS touch page-only dy=%d suppressed_action=%d",
            (int)tts_reply_drag_y, (int)action);
    action = WRIST_TOUCH_NONE;
    card_return = false;
  }
  if (history_previous_pull || history_next_pull) {
    // Boundary pulls are transcript navigation, never text inertia or a
    // home/menu gesture. The reply remains visible until the phone confirms
    // the requested turn and begins sending it.
    action = WRIST_TOUCH_NONE;
    card_return = false;
  }
  if (tts_reply_scrolled && s_touch_scroll_target) {
    GRect frame = layer_get_frame(scroll_layer_get_layer(s_touch_scroll_target));
    GSize content = scroll_layer_get_content_size(s_touch_scroll_target);
    GPoint offset = scroll_layer_get_content_offset(s_touch_scroll_target);
    int16_t page_y = wrist_touch_page_offset(offset.y, frame.size.h,
                                           content.h, tts_reply_drag_y);
    if (page_y != offset.y)
      touch_set_legacy_tts_scroll_offset(s_touch_scroll_target, page_y);
  }
  s_touch_defer_scroll_until_liftoff = false;
  if (action != WRIST_TOUCH_TAP) s_last_logo_tap_ms = 0;
  s_touch_pressed_review_left = false;
  s_touch_pressed_review_right = false;
  s_touch_pressed_tts = false;
  s_touch_menu_press_active = false;
  s_touch_pressed_menu = NULL;
  if (action != WRIST_TOUCH_TAP)
    s_touch_pressed_kind = TOUCH_DEFER_NONE;
  layer_mark_dirty(s_canvas_layer);
#if defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_FLINT)
  if (s_tts_control_layer) layer_mark_dirty(s_tts_control_layer);
#endif

  if (card_return) {
    touch_start_side_exit(finish_top);
  } else if (action == WRIST_TOUCH_BACK) {
    touch_go_back();
  } else if (action == WRIST_TOUCH_HOME_MENU) {
    if (touch_is_busy()) vibes_double_pulse();
    else {
#if defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_FLINT)
      if (s_state == STATE_RESPONSE &&
          (s_tts_playing || s_tts_loading)) {
        tts_stop_with_reason(TD_NAVIGATION);
        tts_cancel_remote();
      }
#endif
      if (is_home) s_home_navigation_timer = app_timer_register(1, home_navigation_commit, NULL);
      else show_chat_list();
    }
  } else if (action == WRIST_TOUCH_HOME_NOTES) {
    if (touch_is_busy()) vibes_double_pulse();
    else {
#if defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_FLINT)
      if (s_state == STATE_RESPONSE &&
          (s_tts_playing || s_tts_loading)) {
        tts_stop_with_reason(TD_NAVIGATION);
        tts_cancel_remote();
      }
#endif
      if (is_home) s_home_navigation_timer = app_timer_register(1, home_navigation_commit, (void *)1);
      else show_notes_from_left();
    }
  } else if (action == WRIST_TOUCH_TAP) {
    touch_handle_tap(event->x, event->y, now_ms);
  } else if (history_previous_pull) {
    request_history_turn(s_history_turn_offset + 1);
  } else if (history_next_pull) {
    request_history_turn(s_history_turn_offset - 1);
  } else if (!tts_reply_touch && axis == WRIST_TOUCH_AXIS_VERTICAL &&
             s_touch_scroll_target &&
             (velocity_y <= -80 || velocity_y >= 80)) {
#if defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_FLINT)
    if (!s_tts_playing && !s_tts_loading)
#endif
    {
      s_touch_inertia_velocity = velocity_y;
      inertia_reset(&s_touch_inertia_motion);
      s_touch_inertia_elapsed = 0;
      APP_LOG(APP_LOG_LEVEL_INFO, "Reader inertia start velocity=%d", (int)velocity_y);
      s_touch_inertia_timer =
        app_timer_register(TOUCH_INERTIA_FRAME_MS, touch_inertia_tick, NULL);
    }
  }
}
#endif

// ═══════════════════════════════════════════════════════════════════════════════
// 解析函数
// ═══════════════════════════════════════════════════════════════════════════════

// 解析手机发来的对话列表 "id1|title1\nid2|title2\n..."
static int count_snapshot_rows(const char *data, int fields, int limit) {
  int count = 0;
  while (*data && count < limit) {
    const char *end = strchr(data, '\n');
    if (!end) end = data + strlen(data);
    const char *field = data;
    for (int i = 0; i < fields; i++) {
      const char *bar = memchr(field, '|', (size_t)(end - field));
      if (!bar) return count;
      field = bar + 1;
    }
    count++;
    data = *end ? end + 1 : end;
  }
  return count;
}

static void parse_chat_list(const char *data) {
  int count = count_snapshot_rows(data, 1, MAX_WATCH_CHATS);
  if (!count) {
    free(s_chat_entries);
    s_chat_entries = NULL;
  } else if (count != s_chat_count) {
    WatchChatEntry *entries = realloc(s_chat_entries, count * sizeof(WatchChatEntry));
    if (!entries) return; // Keep the previous list and selected ID on OOM.
    s_chat_entries = entries;
  }
  s_chat_count = 0;
  s_active_chat_index = -1;

  const char *p = data;
  while (*p && s_chat_count < count) {
    // 找 '|' 分隔 id 和 title
    const char *bar = p;
    while (*bar && *bar != '|') bar++;
    if (!*bar) break;

    // 找换行分隔条目
    const char *nl = bar + 1;
    while (*nl && *nl != '\n') nl++;

    int id_len = bar - p;
    int title_len = nl - bar - 1;
    if (id_len >= CHAT_ID_LEN) id_len = CHAT_ID_LEN - 1;
    if (title_len >= CHAT_TITLE_LEN) title_len = CHAT_TITLE_LEN - 1;

    memcpy(s_chat_entries[s_chat_count].id, p, id_len);
    s_chat_entries[s_chat_count].id[id_len] = '\0';

    memcpy(s_chat_entries[s_chat_count].title, bar + 1, title_len);
    s_chat_entries[s_chat_count].title[title_len] = '\0';

    s_chat_count++;
    p = *nl ? nl + 1 : nl;
  }
}

static void copy_note_field(char *dest, size_t size,
                            const char *start, const char *end) {
  if (!size) return;
  size_t len = end > start ? (size_t)(end - start) : 0;
  if (len >= size) {
    len = size - 1;
    while (len > 0 && (((uint8_t)start[len] & 0xC0) == 0x80)) len--;
  }
  memcpy(dest, start, len);
  dest[len] = '\0';
}

static int count_note_rows(const char *data) {
  return count_snapshot_rows(data, 4, MAX_WATCH_NOTES);
}

static void parse_note_list(const char *data) {
  // Count the same valid prefix the parser accepts, capped at 30. Resize only
  // when its length changes; a failed realloc keeps the previous snapshot.
  int count = count_note_rows(data);
  if (!count) {
    free(s_note_entries);
    s_note_entries = NULL;
  } else if (count != s_note_count) {
    WatchNoteEntry *entries = realloc(s_note_entries, count * sizeof(WatchNoteEntry));
    if (!entries) {
      APP_LOG(APP_LOG_LEVEL_WARNING, "Notes resize failed; keeping previous list");
      return;
    }
    s_note_entries = entries;
  }
  s_note_count = 0;
  s_note_active_count = 0;
  const char *line = data;
  while (*line && s_note_count < MAX_WATCH_NOTES) {
    const char *end = strchr(line, '\n');
    if (!end) end = line + strlen(line);
    const char *p1 = strchr(line, '|');
    if (!p1 || p1 >= end) break;
    const char *p2 = strchr(p1 + 1, '|');
    if (!p2 || p2 >= end) break;
    const char *p3 = strchr(p2 + 1, '|');
    if (!p3 || p3 >= end) break;
    const char *p4 = strchr(p3 + 1, '|');
    if (!p4 || p4 >= end) break;
    WatchNoteEntry *note = &s_note_entries[s_note_count++];
    copy_note_field(note->id, sizeof(note->id), line, p1);
    note->done = p1[1] == '1';
    if (!note->done) s_note_active_count++;
    note->todo = p2[1] == 'T';
    note->event = p2[1] == 'E';
    copy_note_field(note->due, sizeof(note->due), p3 + 1, p4);
    const char *p5 = memchr(p4 + 1, '|', (size_t)(end - p4 - 1));
    copy_note_field(note->title, sizeof(note->title), p4 + 1, p5 ? p5 : end);
    note->preview[0] = '\0';
    if (p5) copy_note_field(note->preview, sizeof(note->preview), p5 + 1, end);
    line = *end ? end + 1 : end;
  }
}

// 解析手机发来的模型列表 "idx|model1\nmodel2\nmodel3"
static void parse_model_list(const char *data) {
  s_model_count = 0;
  s_current_model_index = 0;

  // 先解析 idx
  const char *bar = data;
  while (*bar && *bar != '|') bar++;
  if (!*bar) return;

  // 解析当前索引
  char idx_buf[4];
  int idx_len = bar - data;
  if (idx_len >= (int)sizeof(idx_buf)) idx_len = sizeof(idx_buf) - 1;
  memcpy(idx_buf, data, idx_len);
  idx_buf[idx_len] = '\0';
  int32_t model_index = 0;
  if (parse_decimal_int32(idx_buf, &model_index))
    s_current_model_index = (int)model_index;

  // 解析模型名列表
  const char *p = bar + 1;
  while (*p && s_model_count < MAX_MODELS) {
    const char *nl = p;
    while (*nl && *nl != '\n') nl++;

    int name_len = nl - p;
    if (name_len >= MODEL_NAME_LEN) name_len = MODEL_NAME_LEN - 1;
    if (name_len > 0) {
      memcpy(s_model_names[s_model_count], p, name_len);
      s_model_names[s_model_count][name_len] = '\0';
      s_model_count++;
    }

    p = *nl ? nl + 1 : nl;
  }

  // 更新当前模型显示名
  if (s_current_model_index >= 0 && s_current_model_index < s_model_count) {
    strncpy(s_current_model_display, s_model_names[s_current_model_index], MODEL_NAME_LEN - 1);
    s_current_model_display[MODEL_NAME_LEN - 1] = '\0';
  } else if (s_model_count > 0) {
    s_current_model_index = 0;
    strncpy(s_current_model_display, s_model_names[0], MODEL_NAME_LEN - 1);
    s_current_model_display[MODEL_NAME_LEN - 1] = '\0';
  }
}

// ═══════════════════════════════════════════════════════════════════════════════
// App 生命周期
// ═══════════════════════════════════════════════════════════════════════════════
static void init(void) {
#if defined(PBL_PLATFORM_EMERY)
  s_text_storage = calloc(1, sizeof(*s_text_storage));
  if (!s_text_storage) return;
#endif
  // C12 fix: srand 已在 window_load 中调用，此处移除重复调用
  s_note_wakeups = calloc(MAX_NOTE_WAKEUPS, sizeof(NoteWakeupSlot));
  if (s_note_wakeups) {
    for (int i = 0; i < MAX_NOTE_WAKEUPS; i++) {
      int key = PERSIST_NOTE_WAKEUP_BASE + i;
      if (persist_exists(key) &&
          persist_get_size(key) == (int)sizeof(NoteWakeupSlot))
        persist_read_data(key, &s_note_wakeups[i], sizeof(NoteWakeupSlot));
    }
  }
  // v1.5.0 早期测试版曾允许第 8 个 Note Wakeup。该槽现预留给同步；
  // 升级时取消遗留闹钟，避免一个不可管理的旧提醒继续占用 OS 资源。
  if (persist_exists(PERSIST_NOTE_WAKEUP_BASE + MAX_NOTE_WAKEUPS) &&
      persist_get_size(PERSIST_NOTE_WAKEUP_BASE + MAX_NOTE_WAKEUPS) ==
        (int)sizeof(NoteWakeupSlot)) {
    NoteWakeupSlot legacy_slot;
    persist_read_data(PERSIST_NOTE_WAKEUP_BASE + MAX_NOTE_WAKEUPS,
                      &legacy_slot, sizeof(legacy_slot));
    if (legacy_slot.wakeup_id >= 0) wakeup_cancel(legacy_slot.wakeup_id);
    persist_delete(PERSIST_NOTE_WAKEUP_BASE + MAX_NOTE_WAKEUPS);
  }
  if (persist_exists(PERSIST_SYNC_WAKEUP_ID))
    s_sync_wakeup_id = (WakeupId)persist_read_int(PERSIST_SYNC_WAKEUP_ID);
  wakeup_service_subscribe(note_wakeup_handler);

  s_launch_reason = launch_reason();
  s_launch_args = launch_get_args();
  const char *reason_name = "system";
  switch (s_launch_reason) {
    case APP_LAUNCH_USER: reason_name = "user"; break;
    case APP_LAUNCH_PHONE: reason_name = "phone"; break;
    case APP_LAUNCH_WAKEUP: reason_name = "wakeup"; break;
    case APP_LAUNCH_WORKER: reason_name = "worker"; break;
    case APP_LAUNCH_QUICK_LAUNCH: reason_name = "quick_launch"; break;
    case APP_LAUNCH_TIMELINE_ACTION:
      reason_name = "timeline_action";
      s_force_launch_dictation = true;
      break;
    case APP_LAUNCH_SMARTSTRAP: reason_name = "smartstrap"; break;
    default: break;
  }
  // Auto Dictation is a one-shot convenience for deliberate fast entries
  // (Quick Launch shortcut or a Timeline action). A normal open from the app
  // menu/list must not grab the microphone.
  s_quick_launch_entry = (s_launch_reason == APP_LAUNCH_QUICK_LAUNCH ||
                          s_launch_reason == APP_LAUNCH_TIMELINE_ACTION);
  APP_LOG(APP_LOG_LEVEL_INFO,
          "Launch: reason=%s quick_entry=%d force_dict=%d auto_dict(persist)=%d",
          reason_name, (int)s_quick_launch_entry,
          (int)s_force_launch_dictation,
          (int)(persist_exists(PERSIST_KEY_AUTO_DICTATION) ?
                persist_read_int(PERSIST_KEY_AUTO_DICTATION) : 0));
  snprintf(s_launch_context, sizeof(s_launch_context), "%s|%lu",
           reason_name, (unsigned long)s_launch_args);
  if (s_launch_reason == APP_LAUNCH_WAKEUP) {
    WakeupId launch_wakeup_id;
    int32_t launch_cookie;
    if (wakeup_get_launch_event(&launch_wakeup_id, &launch_cookie)) {
      s_launch_args = (uint32_t)launch_cookie;
      snprintf(s_launch_context, sizeof(s_launch_context), "wakeup|%lu",
               (unsigned long)s_launch_args);
      if (launch_cookie == SYNC_WAKEUP_COOKIE) {
        s_sync_wakeup_launch = true;
        utf8_safe_copy(s_sync_status, sizeof(s_sync_status),
                       "Syncing Todoist");
        s_sync_wakeup_id = -1;
        persist_delete(PERSIST_SYNC_WAKEUP_ID);
      } else {
        note_wakeup_alert(launch_cookie);
      }
    }
  }

  // 注册 AppMessage 回调
  app_message_register_inbox_received(inbox_received);
  app_message_register_inbox_dropped(inbox_dropped);
  app_message_register_outbox_sent(outbox_sent);
  app_message_register_outbox_failed(outbox_failed);
  // Incoming Notes/audio need the full inbox, but outgoing voice + bounded
  // Health/context fit in 3072 bytes. Emery's maximum outbox otherwise wastes
  // over 5KB that the speaker/Dictation UI needs. Respect smaller SDK limits.
  uint32_t outbox_size = app_message_outbox_size_maximum();
  if (outbox_size > 3072) outbox_size = 3072;
  app_message_open(app_message_inbox_size_maximum(), outbox_size);
#if defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_FLINT)
  tts_diag_init(tts_diag_snapshot);
#endif
  app_timer_register(2500, clear_startup_message_guard, NULL);
  if (persist_exists(PERSIST_KEY_NOTE_COMMAND)) {
    // Older v1.5.0 test builds could leave a pending Note command in watch
    // persistent storage after a crash/retry. Replaying it during app startup
    // is unsafe on real watches because the phone JS side may not be ready yet,
    // and it can also repeat stale destructive actions. Local note state has
    // already been updated on the watch, so drop the stale command and wait for
    // the phone to resend NOTE_LIST during the normal ready handshake.
    persist_delete(PERSIST_KEY_NOTE_COMMAND);
    s_pending_note_command[0] = '\0';
  }

  // 初始化模型显示名
  s_current_model_display[0] = '\0';

  s_window = window_create();
  window_set_window_handlers(s_window, (WindowHandlers){
    .load = window_load,
    .unload = window_unload,
    .appear = window_appear,
  });
  window_stack_push(s_window, true);

#if PBL_API_EXISTS(touch_service_subscribe)
  touch_service_subscribe(touch_event_handler, NULL);
  s_touch_enabled = touch_service_is_enabled();
  if (s_touch_enabled) {
    s_touch_hint_launches =
      persist_exists(PERSIST_KEY_TOUCH_HINT_COUNT) ?
        persist_read_int(PERSIST_KEY_TOUCH_HINT_COUNT) : 0;
    if (s_touch_hint_launches < 3) {
      persist_write_int(PERSIST_KEY_TOUCH_HINT_COUNT,
                        s_touch_hint_launches + 1);
    }
    if (s_canvas_layer) layer_mark_dirty(s_canvas_layer);
  }
#endif
}

// 清理所有资源（定时器、语音会话、子窗口、主窗口）
static void deinit(void) {
  if (s_paper_notice_action_timer) app_timer_cancel(s_paper_notice_action_timer);
  if (s_paper_notice_timer) app_timer_cancel(s_paper_notice_timer);
  if (s_paper_notice_window) {
    window_stack_remove(s_paper_notice_window, false);
    window_destroy(s_paper_notice_window);
  }
#if PBL_API_EXISTS(touch_service_subscribe)
  home_drag_cancel();
  touch_cancel_motion();
  touch_cancel_side_exit();
  if (s_touch_action_timer) {
    app_timer_cancel(s_touch_action_timer);
    s_touch_action_timer = NULL;
  }
  touch_service_unsubscribe();
  s_touch_enabled = false;
#endif
  stop_anim();
  if (s_thinking_timeout) app_timer_cancel(s_thinking_timeout);
  if (s_auto_dictation_timer) app_timer_cancel(s_auto_dictation_timer);
  if (s_dictation_retry_timer) app_timer_cancel(s_dictation_retry_timer);
  if (s_note_command_timer) app_timer_cancel(s_note_command_timer);
  if (s_sync_wakeup_timer) app_timer_cancel(s_sync_wakeup_timer);
  if (s_foreground_sync_timer) app_timer_cancel(s_foreground_sync_timer);
  if (s_activity_launch_timer) app_timer_cancel(s_activity_launch_timer);
  if (s_dictation_session) dictation_session_destroy(s_dictation_session);
  if (s_pending_question) {
    free(s_pending_question);
    s_pending_question = NULL;
  }
  if (s_note_entries) {
    free(s_note_entries);
    s_note_entries = NULL;
  }
  if (s_note_wakeups) {
    free(s_note_wakeups);
    s_note_wakeups = NULL;
  }
  if (s_health_data) {
    free(s_health_data);
    s_health_data = NULL;
  }
#if defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_FLINT)
  tts_stop_with_reason(TD_APP_EXIT);
#endif

  // C4 fix: 先从 window stack 移除再销毁，防止 stack 上悬空指针导致崩溃
  if (s_model_window) {
    window_stack_remove(s_model_window, false);
    window_destroy(s_model_window);
  }
  if (s_note_actions_window) {
    window_stack_remove(s_note_actions_window, false);
    window_destroy(s_note_actions_window);
  }
  if (s_notes_window) {
    window_stack_remove(s_notes_window, false);
    window_destroy(s_notes_window);
  }
  if (s_archive_window) {
    window_stack_remove(s_archive_window, false);
    window_destroy(s_archive_window);
  }
  if (s_controls_window) {
    window_stack_remove(s_controls_window, false);
    window_destroy(s_controls_window);
  }
  if (s_settings_window) {
    window_stack_remove(s_settings_window, false);
    window_destroy(s_settings_window);
  }
#if defined(PBL_PLATFORM_EMERY) || defined(PBL_PLATFORM_FLINT)
  if (s_volume_window) {
    window_stack_remove(s_volume_window, false);
    window_destroy(s_volume_window);
  }
#endif
  if (s_list_window) {
    window_stack_remove(s_list_window, false);
    window_destroy(s_list_window);
  }
  window_stack_remove(s_window, false);
  window_destroy(s_window);
#if defined(PBL_PLATFORM_EMERY)
  free(s_text_storage);
  s_text_storage = NULL;
#endif
  free(s_chat_entries);
  s_chat_entries = NULL;
#if defined(PBL_PLATFORM_EMERY)
  free(s_active_chat_title);
  s_active_chat_title = NULL;
#endif
#if defined(PBL_PLATFORM_EMERY)
  free(s_reply_glyph_widths);
  s_reply_glyph_widths = NULL;
#endif
}

int main(void) {
  init();
#if defined(PBL_PLATFORM_EMERY)
  if (!s_text_storage) return 1;
#endif
  app_event_loop();
  deinit();
}
