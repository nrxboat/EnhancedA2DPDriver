/*=============================================================================
 * volume_taper.h — endpoint volume level (1/65536 dB) <-> Windows volume
 * slider percentage <-> AVRCP absolute volume (0..127).
 *
 * Windows maps the endpoint volume slider to a nonlinear, audio-tapered dB
 * curve (public Microsoft docs: "Audio-Tapered Volume Controls").  The table
 * below is our own measurement of the Windows 11 26100 curve for the default
 * -96..0 dB endpoint range: slider percent -> dB (stored in 0.01 dB units).
 * The endpoint's hardware volume node advertises that same -96..0 dB range,
 * so the mapping round-trips without relying on Windows internals.
 *===========================================================================*/

#ifndef EAD_VOLUME_TAPER_H
#define EAD_VOLUME_TAPER_H

/* -96 dB .. 0 dB, 0.5 dB step, in 1/65536 dB units. */
#define EAD_VOLUME_MIN_DB         (-96)
#define EAD_VOLUME_MIN_LEVEL      (-96L * 65536L)
#define EAD_VOLUME_MAX_LEVEL      0L
#define EAD_VOLUME_STEP_LEVEL     (32768L)
#define EAD_VOLUME_PERCENT_MAX    100000L   /* 100.000 % */
/* AVRCP volume buttons step the slider like Windows' own volume keys
 * (2% of the taper). */
#define EAD_VOLUME_BUTTON_STEP_PERCENT 2000L

/* Round a level to the nearest 1/65536-dB step announced via
 * BASICSUPPORT, so values derived from AVRCP (0..127 -> level) stay on the
 * grid the audio engine believes we support. */
static inline long ead_volume_snap_level(long Level)
{
    long step = EAD_VOLUME_STEP_LEVEL;
    long rem;

    if (Level < EAD_VOLUME_MIN_LEVEL) {
        return EAD_VOLUME_MIN_LEVEL;
    }
    if (Level > EAD_VOLUME_MAX_LEVEL) {
        return EAD_VOLUME_MAX_LEVEL;
    }
    rem = Level % step;          /* sign follows the dividend */
    if (rem < 0) {
        rem += step;
    }
    Level -= rem;                /* floor to the grid */
    if (rem >= step / 2) {
        Level += step;           /* round to nearest */
    }
    if (Level < EAD_VOLUME_MIN_LEVEL) {
        Level = EAD_VOLUME_MIN_LEVEL;
    }
    if (Level > EAD_VOLUME_MAX_LEVEL) {
        Level = EAD_VOLUME_MAX_LEVEL;
    }
    return Level;
}

static const short g_EadVolumeTaperDb100[101] = {
    -9600,     -6750,     -5817,     -5244,     -4828,     -4502,     -4234,     -4006,     -3808,     -3633,
    -3475,     -3333,     -3203,     -3083,     -2972,     -2868,     -2771,     -2680,     -2594,     -2513,
    -2435,     -2362,     -2292,     -2225,     -2161,     -2099,     -2040,     -1983,     -1928,     -1875,
    -1824,     -1774,     -1726,     -1680,     -1634,     -1591,     -1548,     -1507,     -1466,     -1427,
    -1389,     -1351,     -1315,     -1279,     -1244,     -1210,     -1177,     -1145,     -1113,     -1081,
    -1051,     -1021,     -991,     -963,     -934,     -906,     -879,     -852,     -826,     -800,
    -775,     -750,     -725,     -701,     -677,     -653,     -630,     -607,     -585,     -563,
    -541,     -519,     -498,     -477,     -457,     -436,     -416,     -396,     -377,     -358,
    -338,     -320,     -301,     -283,     -264,     -247,     -229,     -211,     -194,     -177,
    -160,     -143,     -127,     -110,     -94,     -78,     -62,     -46,     -31,     -15,
    0 };

static inline long ead_volume_clamp_level(long Level)
{
    if (Level < EAD_VOLUME_MIN_LEVEL) {
        return EAD_VOLUME_MIN_LEVEL;
    }
    if (Level > EAD_VOLUME_MAX_LEVEL) {
        return EAD_VOLUME_MAX_LEVEL;
    }
    return Level;
}

/* Slider position (0..100000 = 0..100.000 %) -> level in 1/65536 dB. */
static inline long ead_volume_percent_to_level(long MilliPercent)
{
    long idx;
    long frac;
    long long t0;
    long long t1;
    long long db100_x1000;
    long long level;

    if (MilliPercent <= 0) {
        return EAD_VOLUME_MIN_LEVEL;
    }
    if (MilliPercent >= EAD_VOLUME_PERCENT_MAX) {
        return EAD_VOLUME_MAX_LEVEL;
    }
    idx = MilliPercent / 1000;
    frac = MilliPercent % 1000;
    if (idx >= 100) {
        return EAD_VOLUME_MAX_LEVEL;
    }
    t0 = g_EadVolumeTaperDb100[idx];
    t1 = g_EadVolumeTaperDb100[idx + 1];
    db100_x1000 = t0 * 1000LL + (t1 - t0) * frac;
    level = (db100_x1000 * 65536LL) / 100000LL;
    if (level < EAD_VOLUME_MIN_LEVEL) {
        level = EAD_VOLUME_MIN_LEVEL;
    }
    if (level > EAD_VOLUME_MAX_LEVEL) {
        level = EAD_VOLUME_MAX_LEVEL;
    }
    return (long)level;
}

/* Level in 1/65536 dB -> slider position (0..100000). */
static inline long ead_volume_level_to_percent(long Level)
{
    long lo;
    long hi;
    long mid;
    long long target;
    long long t0;
    long long t1;
    long long milli;

    if (Level <= EAD_VOLUME_MIN_LEVEL) {
        return 0;
    }
    if (Level >= EAD_VOLUME_MAX_LEVEL) {
        return EAD_VOLUME_PERCENT_MAX;
    }
    target = ((long long)Level * 100000LL) / 65536LL;   /* dB * 100000 */
    lo = 0;
    hi = 100;
    while (lo + 1 < hi) {
        mid = (lo + hi) / 2;
        if ((long long)g_EadVolumeTaperDb100[mid] * 1000LL <= target) {
            lo = mid;
        } else {
            hi = mid;
        }
    }
    t0 = (long long)g_EadVolumeTaperDb100[lo] * 1000LL;
    t1 = (long long)g_EadVolumeTaperDb100[lo + 1] * 1000LL;
    milli = (long long)lo * 1000LL;
    if (t1 > t0) {
        milli += ((target - t0) * 1000LL) / (t1 - t0);
    }
    if (milli < 0) {
        milli = 0;
    }
    if (milli > EAD_VOLUME_PERCENT_MAX) {
        milli = EAD_VOLUME_PERCENT_MAX;
    }
    return (long)milli;
}

/* Host endpoint level -> AVRCP absolute volume (0..127). */
static inline unsigned char ead_volume_level_to_avrcp(long Level, int Muted)
{
    long p;
    long v;

    if (Muted) {
        return 0;
    }
    p = ead_volume_level_to_percent(Level);
    v = (p * 127L + 50000L) / 100000L;
    if (v < 0) {
        v = 0;
    }
    if (v > 127) {
        v = 127;
    }
    return (unsigned char)v;
}

/* AVRCP absolute volume (0..127) -> host endpoint level. */
static inline long ead_volume_avrcp_to_level(unsigned char Volume)
{
    long v = (long)(Volume & 0x7Fu);
    long p;

    if (v > 127) {
        v = 127;
    }
    p = (v * 100000L + 63L) / 127L;
    return ead_volume_percent_to_level(p);
}

#endif /* EAD_VOLUME_TAPER_H */
