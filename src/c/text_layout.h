#pragma once
#include <stdint.h>
#include <string.h>
typedef int (*TextMeasure)(const char *glyph,void *context);
typedef void (*TextDraw)(const char *glyph,int x,int y,int width,void *context);
// Widths are indexed by UTF-8 byte offset and measured only when a segment or style changes.
static inline int text_layout_run(const char *text,uint8_t *widths,int screen,int line,int para,int space,int origin,int viewport,TextMeasure measure,TextDraw draw,void *context){
  int x=10,y=0;size_t length=strlen(text);int newline=0;
  for(size_t at=0;at<length;){
    if(draw&&origin+y>=viewport)break;
    unsigned char c=text[at];int n=c<0x80?1:(c&0xe0)==0xc0?2:(c&0xf0)==0xe0?3:(c&0xf8)==0xf0?4:1;
    if(at+n>length)break;
    if(c=='\n'){if(!newline){y+=line;x=10;}else y+=para;newline=1;at++;continue;}
    newline=0;char glyph[5]={0};memcpy(glyph,text+at,n);
    int width=widths[at];if(measure){width=measure(glyph,context);if(width<1)width=5;if(width>255)width=255;widths[at]=(uint8_t)width;}
    if(x+width>screen-10&&x>10){y+=line;x=10;}
    if(draw&&origin+y>-line&&origin+y<viewport)draw(glyph,x,origin+y,width,context);
    x+=width+space;at+=n;
  }
  return y+line+1;
}
