#pragma once
#include <stdbool.h>
#include <stdlib.h>
typedef struct { int velocity,remainder; } Inertia;
static inline void inertia_reset(Inertia *state){state->velocity=state->remainder=0;}
static inline int inertia_limit(int speed){return speed>1000?1000:speed<-1000?-1000:speed;}
static inline void inertia_sample(Inertia *state,int pixels,unsigned elapsed){
  if(!elapsed)return;
  int speed=inertia_limit(pixels*1000/(int)elapsed);
  state->velocity=inertia_limit((state->velocity*2+speed)/3);
}
static inline bool inertia_step(Inertia *state,int *delta){
  if(abs(state->velocity)<30){state->velocity=state->remainder=0;*delta=0;return false;}
  int distance=state->velocity*33+state->remainder;
  *delta=distance/1000;state->remainder=distance%1000;
  state->velocity=state->velocity*80/100;
  return true;
}
