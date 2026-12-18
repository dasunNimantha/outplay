#pragma once
/* Opens a file for FFmpeg wherever it is: a local path or URL as FFmpeg reads it, or a share file
 * (vfs.h) through a reader of our own. Close with media_close, which frees that reader too. */
#include <libavformat/avformat.h>

/* As avformat_open_input: *format may hold an interrupt callback; options may be NULL. 0 or an
   AVERROR. */
int media_open(AVFormatContext **format, const char *location, AVDictionary **options);
void media_close(AVFormatContext **format);
