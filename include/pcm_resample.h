/*=============================================================================
 * pcm_resample.h — integer decimation helpers shared by the pump, AVDTP
 * negotiation and the user-mode tests.
 *
 * The pump supports exact integer downsampling only: a stream rate that is an
 * integer multiple (2..8) of the codec rate is averaged over each group of
 * `factor` input frames (boxcar) before encoding.  There is no interpolation,
 * no state across frames and no floating point.
 *===========================================================================*/

#ifndef EAD_PCM_RESAMPLE_H
#define EAD_PCM_RESAMPLE_H

#include <stdint.h>
#include <stddef.h>

/* Integer decimation factor when the stream runs faster than the codec rate.
 * Returns 1 for equal rates and 0 when no integer resampling is possible
 * (stream slower than codec, non-multiple ratio, or factor outside 2..8). */
static __inline uint32_t EadDecimationFactor(uint32_t StreamRate,
                                             uint32_t CodecRate)
{
    uint32_t factor;

    if (CodecRate == 0 || StreamRate < CodecRate) {
        return 0;
    }
    if (StreamRate == CodecRate) {
        return 1;
    }
    if ((StreamRate % CodecRate) != 0) {
        return 0;
    }
    factor = StreamRate / CodecRate;
    return (factor >= 2u && factor <= 8u) ? factor : 0;
}

static __inline int32_t EadReadPcmSample(const uint8_t *p, uint32_t Bits)
{
    if (Bits == 16) {
        return (int32_t)(int16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
    }
    if (Bits == 24) {
        return (int32_t)p[0] | ((int32_t)p[1] << 8) |
               ((int32_t)(int8_t)p[2] << 16);
    }
    if (Bits == 32) {
        return (int32_t)p[0] | ((int32_t)p[1] << 8) |
               ((int32_t)p[2] << 16) | ((int32_t)(int8_t)p[3] << 24);
    }
    return 0;
}

static __inline void EadWritePcmSample(uint8_t *p, uint32_t Bits, int32_t v)
{
    if (Bits == 16) {
        p[0] = (uint8_t)(v & 0xFF);
        p[1] = (uint8_t)((v >> 8) & 0xFF);
    } else if (Bits == 24) {
        p[0] = (uint8_t)(v & 0xFF);
        p[1] = (uint8_t)((v >> 8) & 0xFF);
        p[2] = (uint8_t)((v >> 16) & 0xFF);
    } else if (Bits == 32) {
        p[0] = (uint8_t)(v & 0xFF);
        p[1] = (uint8_t)((v >> 8) & 0xFF);
        p[2] = (uint8_t)((v >> 16) & 0xFF);
        p[3] = (uint8_t)((v >> 24) & 0xFF);
    }
}

/* In-place boxcar decimation by Factor (2/4/...).  Safe because output frame
 * f is written at or before the first input frame it reads (f*Factor). */
static __inline void EadDecimatePcm(uint8_t *Pcm, uint32_t OutFrames,
                                    uint32_t Channels, uint32_t Bits,
                                    uint32_t Factor)
{
    uint32_t bytes = Bits / 8u;
    uint32_t f;
    uint32_t c;
    uint32_t k;

    if (Factor <= 1u || bytes == 0 || Channels == 0) {
        return;
    }
    for (f = 0; f < OutFrames; f++) {
        for (c = 0; c < Channels; c++) {
            int64_t sum = 0;

            for (k = 0; k < Factor; k++) {
                size_t inIndex = ((size_t)f * Factor + k) * Channels + c;
                sum += EadReadPcmSample(Pcm + inIndex * bytes, Bits);
            }
            /* Round half away from zero so negative samples do not drift
             * toward zero relative to positive ones. */
            if (sum >= 0) {
                sum += (int64_t)(Factor / 2u);
            } else {
                sum -= (int64_t)(Factor / 2u);
            }
            EadWritePcmSample(Pcm + ((size_t)f * Channels + c) * bytes, Bits,
                              (int32_t)(sum / (int64_t)Factor));
        }
    }
}

#endif /* EAD_PCM_RESAMPLE_H */
