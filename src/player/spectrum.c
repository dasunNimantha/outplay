#include "spectrum.h"

#include <math.h>

#define PI 3.14159265358979f
#define FLOOR_DB (-54.0f)

/* In-place radix-2 FFT of SPECTRUM_SAMPLES complex values. */
static void fft(float *re, float *im) {
    const int n = SPECTRUM_SAMPLES;
    for (int i = 1, j = 0; i < n; i++) { /* bit-reversed order */
        int bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) {
            float t = re[i];
            re[i] = re[j], re[j] = t;
            t = im[i], im[i] = im[j], im[j] = t;
        }
    }
    for (int length = 2; length <= n; length <<= 1) {
        float angle = -2 * PI / length;
        float step_re = cosf(angle), step_im = sinf(angle);
        for (int start = 0; start < n; start += length) {
            float w_re = 1, w_im = 0;
            for (int k = 0; k < length / 2; k++) {
                int a = start + k, b = a + length / 2;
                float t_re = re[b] * w_re - im[b] * w_im, t_im = re[b] * w_im + im[b] * w_re;
                re[b] = re[a] - t_re, im[b] = im[a] - t_im;
                re[a] += t_re, im[a] += t_im;
                float next = w_re * step_re - w_im * step_im;
                w_im = w_re * step_im + w_im * step_re;
                w_re = next;
            }
        }
    }
}

void spectrum_bands(const float *samples, int sample_rate, uint8_t *bands) {
    static float re[SPECTRUM_SAMPLES], im[SPECTRUM_SAMPLES]; /* the player thread is the only caller */
    for (int i = 0; i < SPECTRUM_SAMPLES; i++) {
        float hann = 0.5f - 0.5f * cosf(2 * PI * i / (SPECTRUM_SAMPLES - 1));
        re[i] = samples[i] * hann, im[i] = 0;
    }
    fft(re, im);
    float top = fminf(16000.0f, sample_rate / 2.0f), bin_hz = (float)sample_rate / SPECTRUM_SAMPLES;
    /* a full-scale sine through the Hann window peaks near N/4 */
    float reference = SPECTRUM_SAMPLES / 4.0f;
    for (int band = 0; band < SPECTRUM_BANDS; band++) {
        float low = 40.0f * powf(top / 40.0f, (float)band / SPECTRUM_BANDS);
        float high = 40.0f * powf(top / 40.0f, (float)(band + 1) / SPECTRUM_BANDS);
        int first = (int)(low / bin_hz), last = (int)(high / bin_hz);
        if (last <= first) last = first + 1;
        float loudest = 0;
        for (int bin = first; bin < last && bin < SPECTRUM_SAMPLES / 2; bin++)
            loudest = fmaxf(loudest, sqrtf(re[bin] * re[bin] + im[bin] * im[bin]));
        float db = 20 * log10f(loudest / reference + 1e-9f);
        float level = (db - FLOOR_DB) / -FLOOR_DB;
        bands[band] = (uint8_t)(fminf(1, fmaxf(0, level)) * 255);
    }
}
