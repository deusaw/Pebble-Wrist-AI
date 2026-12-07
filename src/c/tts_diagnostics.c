#include <pebble.h>
#include "tts_diagnostics.h"

_Static_assert(sizeof(TtsDiagEvent)==24, "diagnostic event wire layout");
_Static_assert(sizeof(TtsDiagReport)==212, "diagnostic report wire layout");
_Static_assert(sizeof(TtsDiagReport)<=PERSIST_DATA_MAX_LENGTH, "one bounded persist record");
static TtsDiagReport s_report;
static TtsDiagSnapshotFn s_snapshot;
static AppTimer *s_timer;
static bool s_active, s_pending, s_save_due, s_fault_saved;
static uint32_t s_rx, s_pump, s_write, s_export, s_saved;
static uint8_t s_seen, s_faults, s_idle_attempts;

static uint32_t now_ms(void) {
  time_t sec; uint16_t ms; time_ms(&sec,&ms);
  return (uint32_t)sec*1000u+ms;
}
static void maximum(uint32_t *dest,uint32_t value) {if(value>*dest)*dest=value;}
static TtsDiagSnapshot sample(void) {
  TtsDiagSnapshot p={0}; if(s_snapshot)s_snapshot(&p);
  uint32_t heap=heap_bytes_free();
  if(heap<s_report.min_heap)s_report.min_heap=heap;
  s_report.rx=p.rx;s_report.played=p.played;
  s_report.elapsed=now_ms()-s_report.start_tick;
  if((p.flags&TD_STARTED)&&p.ring<s_report.min_ring)s_report.min_ring=p.ring;
  return p;
}
static void event(uint8_t kind,uint32_t now,TtsDiagSnapshot p) {
  TtsDiagEvent *e=&s_report.events[s_report.event_seq++%TTS_DIAG_EVENTS];
  memset(e,0,sizeof(*e));
  e->at=now-s_report.start_tick;
  e->rx_age=(s_seen&1)?now-s_rx:0;
  e->pump_age=(s_seen&2)?now-s_pump:0;
  e->write_age=(s_seen&4)?now-s_write:0;
  e->ring=p.ring;e->pending=p.pending;
  uint32_t heap=heap_bytes_free();e->heap=heap>65535?65535:(uint16_t)heap;
  e->event=kind;e->flags=p.flags;
  s_pending=true;s_idle_attempts=0;
  if(kind>=TD_RX_GAP&&kind<=TD_LOW_HEAP)s_save_due=true;
}
static void save(void) {
  uint32_t before=now_ms();
  s_report.revision++;
  int result=persist_write_data(TTS_DIAG_KEY,&s_report,sizeof(s_report));
  maximum(&s_report.max_store,now_ms()-before);
  s_saved=now_ms();
  s_save_due=false;
  if(result!=(int)sizeof(s_report))
    APP_LOG(APP_LOG_LEVEL_WARNING,"[TTS-DIAG] save_failed=%d",result);
}
static void poll(void *context) {
  (void)context;s_timer=NULL;
  if(s_active) {
    uint32_t now=now_ms();TtsDiagSnapshot p=sample();uint8_t faults=0;
    if((s_seen&1)&&(p.flags&TD_STARTED)) {
      maximum(&s_report.max_rx_gap,now-s_rx);
      if(!(p.flags&(TD_PAUSED|TD_ALL_SENT))&&p.ring<8000&&now-s_rx>=1500)faults|=1;
    }
    if((s_seen&2)&&(p.flags&TD_PUMP_ARMED)) {
      maximum(&s_report.max_pump_gap,now-s_pump);
      if(now-s_pump>=500)faults|=2;
    }
    if((s_seen&4)&&(p.flags&TD_SPEAKER)&&(p.ring||p.pending)) {
      maximum(&s_report.max_write_gap,now-s_write);
      if(now-s_write>=1500)faults|=4;
    }
    if(heap_bytes_free()<2048)faults|=8;
    uint8_t fresh=faults&~s_faults;
    if(fresh&1)event(TD_RX_GAP,now,p);
    if(fresh&2)event(TD_PUMP_GAP,now,p);
    if(fresh&4)event(TD_WRITE_GAP,now,p);
    if(fresh&8)event(TD_LOW_HEAP,now,p);
    if(s_faults&&!faults)event(TD_RECOVER,now,p);
    s_faults=faults;
    if((fresh||faults||s_save_due)&&(!s_fault_saved||now-s_saved>=5000)) {
      save();s_fault_saved=true;
    }
  } else if(s_pending&&s_idle_attempts++<8) {
    // Outside playback only: send saved/final report without modifying any
    // audio requests or PAUSE/RESUME. Busy outboxes are left untouched.
    TtsDiagSnapshot p={0};if(s_snapshot)s_snapshot(&p);
    if(!(p.flags&(TD_PLAYING|TD_LOADING))) {
      DictionaryIterator *iter;
      if(app_message_outbox_begin(&iter)==APP_MSG_OK) {
        if(dict_write_data(iter,MESSAGE_KEY_TTS_DIAGNOSTICS,(const uint8_t *)&s_report,sizeof(s_report))==DICT_OK&&
           app_message_outbox_send()==APP_MSG_OK)tts_diag_export_queued();
      }
    }
  }
  if(s_active||(s_pending&&s_idle_attempts<8))s_timer=app_timer_register(1000,poll,NULL);
}
static void arm_poll(void) {if(!s_timer)s_timer=app_timer_register(1000,poll,NULL);}
void tts_diag_init(TtsDiagSnapshotFn snapshot) {
  if(s_timer){app_timer_cancel(s_timer);s_timer=NULL;}
  s_active=s_pending=s_save_due=s_fault_saved=false;s_seen=s_faults=s_idle_attempts=0;
  s_snapshot=snapshot;
  memset(&s_report,0,sizeof(s_report));
  if(persist_get_size(TTS_DIAG_KEY)==(int)sizeof(s_report)&&
     persist_read_data(TTS_DIAG_KEY,&s_report,sizeof(s_report))==(int)sizeof(s_report)&&
     s_report.magic==TTS_DIAG_MAGIC){s_pending=true;arm_poll();}
}
void tts_diag_begin(void) {
  memset(&s_report,0,sizeof(s_report));
  s_report.magic=TTS_DIAG_MAGIC;s_report.epoch=(uint32_t)time(NULL);
  s_report.start_tick=now_ms();s_report.min_heap=UINT32_MAX;s_report.min_ring=UINT16_MAX;
  s_seen=s_faults=s_idle_attempts=0;s_rx=s_pump=s_write=0;
  s_active=true;s_save_due=s_fault_saved=false;s_export=0;
  event(TD_START,now_ms(),sample());save();arm_poll();
}
void tts_diag_finish(uint8_t reason) {
  if(!s_active)return;
  TtsDiagSnapshot p=sample();s_report.stop_reason=reason;
  event(TD_STOP,now_ms(),p);s_active=false;save();arm_poll();
}
void tts_diag_rx(void) {
  if(!s_active)return;
  uint32_t now=now_ms();
  if(s_seen&1)maximum(&s_report.max_rx_gap,now-s_rx);
  s_rx=now;s_seen|=1;
}
void tts_diag_pump_armed(void) {
  if(s_active){s_pump=now_ms();s_seen|=2;}
}
void tts_diag_pump(void) {
  if(!s_active)return;
  uint32_t now=now_ms();
  if(s_seen&2) {
    uint32_t gap=now-s_pump;maximum(&s_report.max_pump_gap,gap);
    if(gap>=500)event(TD_PUMP_GAP,now,sample());
  }
  s_pump=now;s_seen|=2;
}
void tts_diag_write(uint32_t accepted) {
  if(!s_active||!accepted)return;
  uint32_t now=now_ms();
  if(s_seen&4)maximum(&s_report.max_write_gap,now-s_write);
  s_write=now;s_seen|=4;
}
uint32_t tts_diag_draw_begin(void) {return s_active?now_ms():0;}
void tts_diag_draw_end(uint32_t started) {
  if(!s_active||!started)return;
  uint32_t now=now_ms(),duration=now-started;maximum(&s_report.max_draw,duration);
  if(duration>=50)event(TD_SLOW_DRAW,now,sample());
}
void tts_diag_touch(void) {
  if(!s_active)return;
  if(s_report.touches++==0){s_report.first_touch=now_ms()-s_report.start_tick;event(TD_TOUCH,now_ms(),sample());}
}
const TtsDiagReport *tts_diag_export(bool force) {
  if(s_report.magic!=TTS_DIAG_MAGIC||(!force&&now_ms()-s_export<5000))return NULL;
  if(s_active)sample();
  s_report.revision++;
  return &s_report;
}
void tts_diag_export_queued(void) {s_export=now_ms();s_pending=false;}
