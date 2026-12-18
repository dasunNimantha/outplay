#pragma once
/* Posters and artwork: memory (textures, least recently used evicted) → disk cache → network or
 * local file. Decoding and downscaling run on worker threads; textures are made on the main thread
 * in images_pump(). */
#include <stdbool.h>

#include "gfx.h"

typedef enum { IMAGE_LOADING, IMAGE_READY, IMAGE_FAILED } ImageState;

void images_init(const char *data_dir, void (*on_change)(void));
/* source: an http(s) URL or a local path. Requests a load when it isn't loaded yet. */
ImageState image_get(const char *source, const Tex **out);
/* Sources: an http(s) URL, a local picture path, or "frame:<video path>|<mtime>|<size>" for a still
   taken from the video itself. Stills are not made while paused (during playback). */
void images_pause_frames(bool paused);
/* Loads again the images under folder that failed, e.g. stills asked for before a share was mounted there. */
void images_retry_under(const char *folder);
/* Main thread: uploads decoded images; true if any arrived. */
bool images_pump(void);
