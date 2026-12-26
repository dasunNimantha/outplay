#pragma once
/* Names that moved between the FFmpeg versions Outplay builds with: the TV's bundled one, and the
   laptop's for the tests and preview. */
#include <libavcodec/avcodec.h>

/* FFmpeg 6.1 renamed FF_PROFILE_* to AV_PROFILE_*; 8.0 dropped the old names. */
#ifdef AV_PROFILE_HEVC_MAIN_10
#define PROFILE_HEVC_MAIN_10 AV_PROFILE_HEVC_MAIN_10
#define PROFILE_VP9_2 AV_PROFILE_VP9_2
#define PROFILE_VP9_3 AV_PROFILE_VP9_3
#define PROFILE_AAC_HE AV_PROFILE_AAC_HE
#define PROFILE_AAC_HE_V2 AV_PROFILE_AAC_HE_V2
#else
#define PROFILE_HEVC_MAIN_10 FF_PROFILE_HEVC_MAIN_10
#define PROFILE_VP9_2 FF_PROFILE_VP9_2
#define PROFILE_VP9_3 FF_PROFILE_VP9_3
#define PROFILE_AAC_HE FF_PROFILE_AAC_HE
#define PROFILE_AAC_HE_V2 FF_PROFILE_AAC_HE_V2
#endif

/* FFmpeg 6.1 moved AVFrame.interlaced_frame into flags. */
#ifdef AV_FRAME_FLAG_INTERLACED
#define frame_is_interlaced(frame) (((frame)->flags & AV_FRAME_FLAG_INTERLACED) != 0)
#else
#define frame_is_interlaced(frame) ((frame)->interlaced_frame != 0)
#endif
