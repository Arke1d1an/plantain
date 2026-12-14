// PlantainEngine.c
#include "PlantainEngine.h"
#include "PlantainVBAN.h"
#include <stdatomic.h>
#include <math.h>
#include <string.h>

#define MAX_CHUNK 1024

#pragma mark - Shared state (UI thread <-> IO thread)

static _Atomic float        gStripParams[PE_STRIPS][PE_S_COUNT];
static _Atomic float        gBusParams[PE_BUSES][PE_B_COUNT];
static atomic_uint          gStripVersion[PE_STRIPS];
static _Atomic float        gStripPeak[PE_STRIPS][2];
static _Atomic float        gBusPeak[PE_BUSES][2];
static atomic_ullong        gCycles;
static atomic_int           gParamsInitialized;

static PERouting            gRouting;
static AudioObjectID        gDevice = kAudioObjectUnknown;
static AudioDeviceIOProcID  gProcID = NULL;
static int                  gRunning = 0;

#pragma mark - DSP state (IO thread only)

typedef struct { float b0, b1, b2, a1, a2; } Biquad;
typedef struct { float z1, z2; } BiquadState;

typedef struct {
    unsigned    version;
    Biquad      eq[3];
    BiquadState eqState[3][2];
    float       gateEnv, gateGain;
    float       compEnv;
    float       gainL, gainR;       // smoothed output gains (incl. pan & mute)
} StripDSP;

typedef struct {
    float gain;                     // smoothed
} BusDSP;

static StripDSP gStripDSP[PE_STRIPS];
static BusDSP   gBusDSP[PE_BUSES];
static float    gBusL[PE_BUSES][MAX_CHUNK];
static float    gBusR[PE_BUSES][MAX_CHUNK];
static float    gNetL[MAX_CHUNK], gNetR[MAX_CHUNK];

static inline float dbToLin(float db) { return powf(10.0f, db / 20.0f); }

static void atomicMax(_Atomic float* a, float v) {
    float cur = atomic_load_explicit(a, memory_order_relaxed);
    while (v > cur && !atomic_compare_exchange_weak_explicit(a, &cur, v, memory_order_relaxed, memory_order_relaxed)) {}
}

#pragma mark - Filters (RBJ audio EQ cookbook)

static Biquad makeShelf(double fs, double f0, double gainDb, int high) {
    double A = pow(10.0, gainDb / 40.0);
    double w0 = 2.0 * M_PI * f0 / fs;
    double cw = cos(w0), sw = sin(w0);
    double alpha = sw / 2.0 * sqrt(2.0);   // shelf slope S = 1
    double sA = 2.0 * sqrt(A) * alpha;
    double b0, b1, b2, a0, a1, a2;
    if (!high) {
        b0 = A * ((A + 1) - (A - 1) * cw + sA);
        b1 = 2 * A * ((A - 1) - (A + 1) * cw);
        b2 = A * ((A + 1) - (A - 1) * cw - sA);
        a0 = (A + 1) + (A - 1) * cw + sA;
        a1 = -2 * ((A - 1) + (A + 1) * cw);
        a2 = (A + 1) + (A - 1) * cw - sA;
    } else {
        b0 = A * ((A + 1) + (A - 1) * cw + sA);
        b1 = -2 * A * ((A - 1) + (A + 1) * cw);
        b2 = A * ((A + 1) + (A - 1) * cw - sA);
        a0 = (A + 1) - (A - 1) * cw + sA;
        a1 = 2 * ((A - 1) - (A + 1) * cw);
        a2 = (A + 1) - (A - 1) * cw - sA;
    }
    Biquad q = { (float)(b0 / a0), (float)(b1 / a0), (float)(b2 / a0), (float)(a1 / a0), (float)(a2 / a0) };
    return q;
}

static Biquad makePeak(double fs, double f0, double gainDb, double Q) {
    double A = pow(10.0, gainDb / 40.0);
    double w0 = 2.0 * M_PI * f0 / fs;
    double alpha = sin(w0) / (2.0 * Q);
    double cw = cos(w0);
    double a0 = 1 + alpha / A;
    Biquad q = {
        (float)((1 + alpha * A) / a0), (float)((-2 * cw) / a0), (float)((1 - alpha * A) / a0),
        (float)((-2 * cw) / a0), (float)((1 - alpha / A) / a0)
    };
    return q;
}

static inline float runBiquad(const Biquad* q, BiquadState* s, float x) {
    float y = q->b0 * x + s->z1;
    s->z1 = q->b1 * x - q->a1 * y + s->z2;
    s->z2 = q->b2 * x - q->a2 * y;
    return y;
}

#pragma mark - Parameters

static void initParamsOnce(void) {
    int expected = 0;
    if (!atomic_compare_exchange_strong(&gParamsInitialized, &expected, 1)) return;
    for (int s = 0; s < PE_STRIPS; s++) {
        for (int p = 0; p < PE_S_COUNT; p++) atomic_store(&gStripParams[s][p], 0.0f);
        atomic_store(&gStripParams[s][PE_S_ROUTES], 1.0f); // A1 by default
    }
    for (int b = 0; b < PE_BUSES; b++)
        for (int p = 0; p < PE_B_COUNT; p++) atomic_store(&gBusParams[b][p], 0.0f);
}

void pe_set_strip(int strip, int param, float value) {
    if (strip < 0 || strip >= PE_STRIPS || param < 0 || param >= PE_S_COUNT || !isfinite(value)) return;
    initParamsOnce();
    atomic_store(&gStripParams[strip][param], value);
    atomic_fetch_add(&gStripVersion[strip], 1);
}

void pe_set_bus(int bus, int param, float value) {
    if (bus < 0 || bus >= PE_BUSES || param < 0 || param >= PE_B_COUNT || !isfinite(value)) return;
    initParamsOnce();
    atomic_store(&gBusParams[bus][param], value);
}

float pe_take_strip_peak(int strip, int ch) {
    if (strip < 0 || strip >= PE_STRIPS || ch < 0 || ch > 1) return 0;
    return atomic_exchange(&gStripPeak[strip][ch], 0.0f);
}

float pe_take_bus_peak(int bus, int ch) {
    if (bus < 0 || bus >= PE_BUSES || ch < 0 || ch > 1) return 0;
    return atomic_exchange(&gBusPeak[bus][ch], 0.0f);
}

unsigned long long pe_cycle_count(void) { return atomic_load(&gCycles); }
int pe_is_running(void) { return gRunning; }

#pragma mark - IO

static inline int refValid(const PEChanRef* r, const AudioBufferList* abl) {
    if (r->buffer == PE_REF_VBAN) return 1;
    return abl && r->buffer >= 0 && (UInt32)r->buffer < abl->mNumberBuffers &&
           r->channel >= 0 && (UInt32)r->channel < abl->mBuffers[r->buffer].mNumberChannels &&
           abl->mBuffers[r->buffer].mData != NULL;
}

static UInt32 framesIn(const AudioBufferList* abl) {
    if (!abl) return 0;
    for (UInt32 i = 0; i < abl->mNumberBuffers; i++) {
        const AudioBuffer* b = &abl->mBuffers[i];
        if (b->mNumberChannels > 0 && b->mDataByteSize > 0)
            return b->mDataByteSize / (b->mNumberChannels * sizeof(Float32));
    }
    return 0;
}

static void processChunk(const AudioBufferList* in, AudioBufferList* out, UInt32 offset, UInt32 n) {
    const float fs = (float)gRouting.sampleRate;
    const float smooth = 1.0f - expf(-1.0f / (0.010f * fs));           // 10 ms gain smoothing
    const float gateOpen = 1.0f - expf(-1.0f / (0.002f * fs));
    const float gateClose = 1.0f - expf(-1.0f / (0.120f * fs));
    const float envRelease = expf(-1.0f / (0.060f * fs));
    const float compAtk = 1.0f - expf(-1.0f / (0.005f * fs));
    const float compRel = 1.0f - expf(-1.0f / (0.150f * fs));

    for (int b = 0; b < PE_BUSES; b++) {
        memset(gBusL[b], 0, n * sizeof(float));
        memset(gBusR[b], 0, n * sizeof(float));
    }

    int netUsed = 0;
    for (int s = 0; s < PE_STRIPS; s++)
        if (gRouting.stripIn[s][0].buffer == PE_REF_VBAN || gRouting.stripIn[s][1].buffer == PE_REF_VBAN) netUsed = 1;
    if (netUsed) vban_rx_pull(gNetL, gNetR, n);

    int anySolo = 0;
    for (int s = 0; s < PE_STRIPS; s++)
        if (atomic_load_explicit(&gStripParams[s][PE_S_SOLO], memory_order_relaxed) > 0.5f) anySolo = 1;

    for (int s = 0; s < PE_STRIPS; s++) {
        StripDSP* d = &gStripDSP[s];
        _Atomic float* P = gStripParams[s];

        unsigned v = atomic_load_explicit(&gStripVersion[s], memory_order_acquire);
        if (v != d->version) {
            d->version = v;
            d->eq[0] = makeShelf(fs, 120.0, atomic_load(&P[PE_S_EQ_LOW]), 0);
            d->eq[1] = makePeak(fs, 1200.0, atomic_load(&P[PE_S_EQ_MID]), 0.8);
            d->eq[2] = makeShelf(fs, 7000.0, atomic_load(&P[PE_S_EQ_HIGH]), 1);
        }

        const PEChanRef* rl = &gRouting.stripIn[s][0];
        const PEChanRef* rr = &gRouting.stripIn[s][1];
        int hasL = refValid(rl, in), hasR = refValid(rr, in);
        if (!hasL && !hasR) continue;

        const float* srcL; const float* srcR; UInt32 strideL, strideR, offL = offset, offR = offset;
        if (rl->buffer == PE_REF_VBAN) { srcL = rl->channel ? gNetR : gNetL; strideL = 1; offL = 0; }
        else { srcL = hasL ? (const float*)in->mBuffers[rl->buffer].mData : NULL; strideL = hasL ? in->mBuffers[rl->buffer].mNumberChannels : 0; }
        if (rr->buffer == PE_REF_VBAN) { srcR = rr->channel ? gNetR : gNetL; strideR = 1; offR = 0; }
        else { srcR = hasR ? (const float*)in->mBuffers[rr->buffer].mData : NULL; strideR = hasR ? in->mBuffers[rr->buffer].mNumberChannels : 0; }
        int vbanL = rl->buffer == PE_REF_VBAN, vbanR = rr->buffer == PE_REF_VBAN;

        float gainDb = atomic_load_explicit(&P[PE_S_GAIN_DB], memory_order_relaxed);
        int   mute   = atomic_load_explicit(&P[PE_S_MUTE], memory_order_relaxed) > 0.5f;
        int   solo   = atomic_load_explicit(&P[PE_S_SOLO], memory_order_relaxed) > 0.5f;
        float pan    = atomic_load_explicit(&P[PE_S_PAN], memory_order_relaxed);
        float gate   = atomic_load_explicit(&P[PE_S_GATE], memory_order_relaxed);
        float comp   = atomic_load_explicit(&P[PE_S_COMP], memory_order_relaxed);
        int   mono   = atomic_load_explicit(&P[PE_S_MONO], memory_order_relaxed) > 0.5f;
        unsigned routes = (unsigned)atomic_load_explicit(&P[PE_S_ROUTES], memory_order_relaxed);
        int eqOn = atomic_load_explicit(&P[PE_S_EQ_LOW], memory_order_relaxed) != 0.0f ||
                   atomic_load_explicit(&P[PE_S_EQ_MID], memory_order_relaxed) != 0.0f ||
                   atomic_load_explicit(&P[PE_S_EQ_HIGH], memory_order_relaxed) != 0.0f;

        float g = (mute || (anySolo && !solo)) ? 0.0f : dbToLin(gainDb);
        float targetL = g * (pan > 0 ? 1.0f - pan : 1.0f);
        float targetR = g * (pan < 0 ? 1.0f + pan : 1.0f);

        float gateThr = gate > 0.0f ? dbToLin(-70.0f + 50.0f * gate) : 0.0f;
        float compThrDb = -6.0f - 24.0f * comp;
        float compRatio = 1.0f + 5.0f * comp;
        float compMakeupDb = -compThrDb * (1.0f - 1.0f / compRatio) * 0.5f;

        float peakL = 0, peakR = 0;
        for (UInt32 i = 0; i < n; i++) {
            float l = hasL ? srcL[(offL + i) * strideL + (vbanL ? 0 : rl->channel)] : 0.0f;
            float r = hasR ? srcR[(offR + i) * strideR + (vbanR ? 0 : rr->channel)] : l;
            if (!hasL) l = r;
            if (mono) { float m = 0.5f * (l + r); l = m; r = m; }

            if (eqOn) {
                for (int k = 0; k < 3; k++) {
                    l = runBiquad(&d->eq[k], &d->eqState[k][0], l);
                    r = runBiquad(&d->eq[k], &d->eqState[k][1], r);
                }
            }

            float lvl = fmaxf(fabsf(l), fabsf(r));

            if (gate > 0.0f) {
                d->gateEnv = lvl > d->gateEnv ? lvl : d->gateEnv * envRelease;
                float tgt = d->gateEnv > gateThr ? 1.0f : 0.0f;
                d->gateGain += (tgt - d->gateGain) * (tgt > d->gateGain ? gateOpen : gateClose);
                l *= d->gateGain; r *= d->gateGain;
            } else {
                d->gateGain = 1.0f;
            }

            if (comp > 0.0f) {
                float lv = fmaxf(fabsf(l), fabsf(r));
                d->compEnv += (lv - d->compEnv) * (lv > d->compEnv ? compAtk : compRel);
                float envDb = 20.0f * log10f(d->compEnv + 1e-9f);
                float grDb = envDb > compThrDb ? (envDb - compThrDb) * (1.0f - 1.0f / compRatio) : 0.0f;
                float cg = dbToLin(compMakeupDb - grDb);
                l *= cg; r *= cg;
            }

            d->gainL += (targetL - d->gainL) * smooth;
            d->gainR += (targetR - d->gainR) * smooth;
            l *= d->gainL; r *= d->gainR;

            float al = fabsf(l), ar = fabsf(r);
            if (al > peakL) peakL = al;
            if (ar > peakR) peakR = ar;

            for (int b = 0; b < PE_BUSES; b++) {
                if (routes & (1u << b)) { gBusL[b][i] += l; gBusR[b][i] += r; }
            }
        }
        atomicMax(&gStripPeak[s][0], peakL);
        atomicMax(&gStripPeak[s][1], peakR);
    }

    for (int b = 0; b < PE_BUSES; b++) {
        BusDSP* d = &gBusDSP[b];
        float gainDb = atomic_load_explicit(&gBusParams[b][PE_B_GAIN_DB], memory_order_relaxed);
        int mute = atomic_load_explicit(&gBusParams[b][PE_B_MUTE], memory_order_relaxed) > 0.5f;
        int mono = atomic_load_explicit(&gBusParams[b][PE_B_MONO], memory_order_relaxed) > 0.5f;
        float target = mute ? 0.0f : dbToLin(gainDb);

        const PEChanRef* ol = &gRouting.busOut[b][0];
        const PEChanRef* orr = &gRouting.busOut[b][1];
        int hasL = refValid(ol, out), hasR = refValid(orr, out);
        float* dstL = hasL ? (float*)out->mBuffers[ol->buffer].mData : NULL;
        float* dstR = hasR ? (float*)out->mBuffers[orr->buffer].mData : NULL;
        UInt32 strideL = hasL ? out->mBuffers[ol->buffer].mNumberChannels : 0;
        UInt32 strideR = hasR ? out->mBuffers[orr->buffer].mNumberChannels : 0;
        // Mono output device: both refs point to the same channel, so fold to mono to avoid doubling.
        int sameChannel = hasL && hasR && ol->buffer == orr->buffer && ol->channel == orr->channel;

        float peakL = 0, peakR = 0;
        for (UInt32 i = 0; i < n; i++) {
            d->gain += (target - d->gain) * smooth;
            float l = gBusL[b][i] * d->gain, r = gBusR[b][i] * d->gain;
            if (mono || sameChannel) { float m = 0.5f * (l + r); l = m; r = m; }
            gBusL[b][i] = l; gBusR[b][i] = r;
            float al = fabsf(l), ar = fabsf(r);
            if (al > peakL) peakL = al;
            if (ar > peakR) peakR = ar;
            UInt32 f = offset + i;
            if (sameChannel) {
                dstL[f * strideL + ol->channel] += l;
            } else {
                if (hasL) dstL[f * strideL + ol->channel] += l;
                if (hasR) dstR[f * strideR + orr->channel] += r;
            }
        }
        atomicMax(&gBusPeak[b][0], peakL);
        atomicMax(&gBusPeak[b][1], peakR);
        vban_tx_push(b, gBusL[b], gBusR[b], n);   // post-fader bus audio (written back below)
    }
}

static OSStatus ioProc(AudioObjectID inDevice, const AudioTimeStamp* inNow,
                       const AudioBufferList* inInputData, const AudioTimeStamp* inInputTime,
                       AudioBufferList* outOutputData, const AudioTimeStamp* inOutputTime,
                       void* inClientData) {
    (void)inDevice; (void)inNow; (void)inInputTime; (void)inOutputTime; (void)inClientData;

    if (outOutputData) {
        for (UInt32 i = 0; i < outOutputData->mNumberBuffers; i++)
            if (outOutputData->mBuffers[i].mData)
                memset(outOutputData->mBuffers[i].mData, 0, outOutputData->mBuffers[i].mDataByteSize);
    }

    UInt32 frames = framesIn(outOutputData);
    UInt32 fi = framesIn(inInputData);
    if (frames == 0 || (fi > 0 && fi < frames)) frames = frames == 0 ? fi : (fi < frames ? fi : frames);

    for (UInt32 off = 0; off < frames; off += MAX_CHUNK) {
        UInt32 n = frames - off < MAX_CHUNK ? frames - off : MAX_CHUNK;
        processChunk(inInputData, outOutputData, off, n);
    }
    atomic_fetch_add_explicit(&gCycles, 1, memory_order_relaxed);
    return noErr;
}

#pragma mark - Routing helpers

void pe_routing_clear(PERouting* r, double sampleRate) {
    for (int s = 0; s < PE_STRIPS; s++) for (int k = 0; k < 2; k++) { r->stripIn[s][k].buffer = -1; r->stripIn[s][k].channel = 0; }
    for (int b = 0; b < PE_BUSES; b++) for (int k = 0; k < 2; k++) { r->busOut[b][k].buffer = -1; r->busOut[b][k].channel = 0; }
    r->sampleRate = sampleRate;
}

void pe_routing_set_strip(PERouting* r, int strip, int lr, int buffer, int channel) {
    if (strip < 0 || strip >= PE_STRIPS || lr < 0 || lr > 1) return;
    r->stripIn[strip][lr].buffer = buffer; r->stripIn[strip][lr].channel = channel;
}

void pe_routing_set_bus(PERouting* r, int bus, int lr, int buffer, int channel) {
    if (bus < 0 || bus >= PE_BUSES || lr < 0 || lr > 1) return;
    r->busOut[bus][lr].buffer = buffer; r->busOut[bus][lr].channel = channel;
}

#pragma mark - Control

OSStatus pe_start(AudioObjectID device, const PERouting* routing) {
    initParamsOnce();
    pe_stop();
    gRouting = *routing;
    if (gRouting.sampleRate < 8000) gRouting.sampleRate = 48000;
    memset(gStripDSP, 0, sizeof(gStripDSP));
    memset(gBusDSP, 0, sizeof(gBusDSP));
    for (int s = 0; s < PE_STRIPS; s++) gStripDSP[s].version = (unsigned)-1 ^ atomic_load(&gStripVersion[s]);

    OSStatus err = AudioDeviceCreateIOProcID(device, ioProc, NULL, &gProcID);
    if (err != noErr) { gProcID = NULL; return err; }
    gDevice = device;
    err = AudioDeviceStart(device, gProcID);
    if (err != noErr) {
        AudioDeviceDestroyIOProcID(device, gProcID);
        gProcID = NULL;
        gDevice = kAudioObjectUnknown;
        return err;
    }
    gRunning = 1;
    vban_set_engine_rate(gRouting.sampleRate);
    return noErr;
}

void pe_stop(void) {
    if (gProcID && gDevice != kAudioObjectUnknown) {
        AudioDeviceStop(gDevice, gProcID);
        AudioDeviceDestroyIOProcID(gDevice, gProcID);
    }
    gProcID = NULL;
    gDevice = kAudioObjectUnknown;
    gRunning = 0;
}
