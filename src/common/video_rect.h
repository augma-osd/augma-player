#pragma once
#include <stdint.h>
#include <stdio.h>
#include <string.h>
struct video_rect { unsigned x,y,w,h,cw,ch; };
static inline int video_rect_parse(const char *s, struct video_rect *r)
{
	struct video_rect v = {0};
	char tail;
	if (strcmp(s,"VIDEO_RECT RESET") &&
	    (sscanf(s,"VIDEO_RECT %u %u %u %u %u %u %c",&v.x,&v.y,&v.w,&v.h,&v.cw,&v.ch,&tail)!=6 ||
	     !v.w || !v.h || v.x>v.cw || v.y>v.ch || v.w>v.cw-v.x || v.h>v.ch-v.y))
		return 0;
	*r=v;
	return 1;
}
static inline unsigned video_ratio(unsigned src, unsigned dst)
{
	uint64_t ratio=((uint64_t)src<<28)/dst;
	return ratio>UINT32_MAX ? UINT32_MAX : (unsigned)ratio;
}
