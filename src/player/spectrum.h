#pragma once
/* Loudness in frequency bands, for the music screen's visualizer. */
#include <stdint.h>

#define SPECTRUM_SAMPLES 1024
#define SPECTRUM_BANDS 48

/* samples: SPECTRUM_SAMPLES mono samples in -1..1. bands: SPECTRUM_BANDS levels 0..255, log-spaced
   from 40 Hz to 16 kHz (or half the sample rate), each the loudest bin in its range, -54..0 dB. */
void spectrum_bands(const float *samples, int sample_rate, uint8_t *bands);
