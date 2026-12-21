#pragma once
/* Text subtitles as the viewer set them up (Settings → Subtitles): colour, size and background. The
   player draws them over the video, and Settings draws a sample the same way. */

/* Centred in [left, left + width], the last line ending at `bottom`. */
void subtitle_text_draw(const char *text, float left, float width, float bottom);
/* The same, for a picture of the screen screen_scale times its size (Settings' preview). */
void subtitle_text_draw_scaled(const char *text, float left, float width, float bottom, float screen_scale);
