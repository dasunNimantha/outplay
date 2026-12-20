#pragma once
/* What tests/fake_pipeline.c can tell a test about its playback. */
#include <stdint.h>

/* The position the fake media server is really at, in ms; -1 when no file is loaded through it. */
int64_t fake_pipeline_media_server_position_ms(void);
