// PlantainVBAN.c
// VBAN network audio (the protocol Voicemeeter uses), UDP port 6980 by default.
// Send: one output bus is streamed to a remote host as 16-bit PCM.
// Receive: one incoming stream feeds any input strip whose source is "Network (VBAN)".

#include "PlantainEngine.h"
#include "PlantainVBAN.h"
#include <arpa/inet.h>
#include <netinet/in.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <unistd.h>
#include <math.h>
#include <time.h>

#define RING 16384                 // frames, power of two
#define PKT_FRAMES 256             // VBAN maximum samples per packet
#define HDR 28

typedef struct {
    float           data[RING * 2];
    atomic_ullong   head;          // written frames
    atomic_ullong   tail;          // read frames
} StereoRing;

static StereoRing   gTx, gRx;

static atomic_int   gTxEnabled, gRxEnabled, gTxBus;
static atomic_int   gNetRunning;
static int          gSock = -1;
static pthread_t    gTxThread, gRxThread;
static struct sockaddr_in gPeer;
static char         gTxName[17], gRxName[17];
static atomic_uint  gTxFrameCounter;
static _Atomic double gEngineRate = 48000;

static atomic_ullong gSent, gRecv, gDropped;
static atomic_int    gRxRate, gRxChannels;
static atomic_uint   gRxSource;

static const int kRates[] = { 6000, 12000, 24000, 48000, 96000, 192000, 384000,
                              8000, 16000, 32000, 64000, 128000, 256000, 512000,
                              11025, 22050, 44100, 88200, 176400, 352800, 705600 };
#define NRATES (int)(sizeof(kRates) / sizeof(kRates[0]))

static int rateIndex(double rate) {
    for (int i = 0; i < NRATES; i++) if (fabs(kRates[i] - rate) < 1) return i;
    return 3;
}

#pragma mark - Ring helpers (single producer, single consumer)

static void ringReset(StereoRing* r) {
    atomic_store(&r->head, 0);
    atomic_store(&r->tail, 0);
}

static unsigned ringPush(StereoRing* r, const float* l, const float* rr, unsigned n, int interleaved) {
    unsigned long long h = atomic_load_explicit(&r->head, memory_order_relaxed);
    unsigned long long t = atomic_load_explicit(&r->tail, memory_order_acquire);
    unsigned space = (unsigned)(RING - (h - t));
    if (n > space) n = space;
    for (unsigned i = 0; i < n; i++) {
        unsigned p = (unsigned)((h + i) & (RING - 1));
        r->data[p * 2]     = interleaved ? l[i * 2]     : l[i];
        r->data[p * 2 + 1] = interleaved ? l[i * 2 + 1] : rr[i];
    }
    atomic_store_explicit(&r->head, h + n, memory_order_release);
    return n;
}

static unsigned ringAvail(StereoRing* r) {
    return (unsigned)(atomic_load_explicit(&r->head, memory_order_acquire) -
                      atomic_load_explicit(&r->tail, memory_order_relaxed));
}

#pragma mark - Called from the audio thread

void vban_tx_push(int bus, const float* l, const float* r, unsigned n) {
    if (!atomic_load_explicit(&gNetRunning, memory_order_relaxed) ||
        !atomic_load_explicit(&gTxEnabled, memory_order_relaxed) ||
        atomic_load_explicit(&gTxBus, memory_order_relaxed) != bus) return;
    if (ringPush(&gTx, l, r, n, 0) < n) atomic_fetch_add(&gDropped, 1);
}

void vban_rx_pull(float* l, float* r, unsigned n) {
    StereoRing* ring = &gRx;
    unsigned avail = ringAvail(ring);
    unsigned long long t = atomic_load_explicit(&ring->tail, memory_order_relaxed);
    // Keep latency bounded: if the sender runs fast (or we fell behind), skip ahead.
    if (avail > 6144) { t += avail - 2048; avail = 2048; }
    unsigned take = avail < n ? avail : n;
    for (unsigned i = 0; i < take; i++) {
        unsigned p = (unsigned)((t + i) & (RING - 1));
        l[i] = ring->data[p * 2];
        r[i] = ring->data[p * 2 + 1];
    }
    for (unsigned i = take; i < n; i++) { l[i] = 0; r[i] = 0; }
    atomic_store_explicit(&ring->tail, t + take, memory_order_release);
}

void vban_set_engine_rate(double rate) { atomic_store(&gEngineRate, rate); }

#pragma mark - Network threads

static void* txMain(void* arg) {
    (void)arg;
    uint8_t pkt[HDR + PKT_FRAMES * 2 * 2];
    while (atomic_load(&gNetRunning)) {
        if (!atomic_load(&gTxEnabled) || ringAvail(&gTx) < PKT_FRAMES) { usleep(1000); continue; }
        unsigned long long t = atomic_load_explicit(&gTx.tail, memory_order_relaxed);
        int16_t* s = (int16_t*)(pkt + HDR);
        for (unsigned i = 0; i < PKT_FRAMES; i++) {
            unsigned p = (unsigned)((t + i) & (RING - 1));
            for (int c = 0; c < 2; c++) {
                float v = gTx.data[p * 2 + c] * 32767.0f;
                if (v > 32767.0f) v = 32767.0f;
                if (v < -32768.0f) v = -32768.0f;
                s[i * 2 + c] = (int16_t)lrintf(v);
            }
        }
        atomic_store_explicit(&gTx.tail, t + PKT_FRAMES, memory_order_release);

        memcpy(pkt, "VBAN", 4);
        pkt[4] = (uint8_t)(rateIndex(atomic_load(&gEngineRate)) & 0x1F);   // audio sub-protocol
        pkt[5] = PKT_FRAMES - 1;
        pkt[6] = 2 - 1;                    // stereo
        pkt[7] = 0x01;                     // INT16, PCM
        memset(pkt + 8, 0, 16);
        memcpy(pkt + 8, gTxName, strnlen(gTxName, 16));
        uint32_t fc = atomic_fetch_add(&gTxFrameCounter, 1);
        memcpy(pkt + 24, &fc, 4);          // little-endian on all Macs
        if (sendto(gSock, pkt, sizeof(pkt), 0, (struct sockaddr*)&gPeer, sizeof(gPeer)) > 0)
            atomic_fetch_add(&gSent, 1);
    }
    return NULL;
}

// Incoming audio is untrusted: NaN/Inf or huge values would poison the mixer's filters.
static inline float safeSample(float v) {
    if (!isfinite(v)) return 0.0f;
    if (v > 4.0f) return 4.0f;
    if (v < -4.0f) return -4.0f;
    return v;
}

// Only stream to/from addresses on a local network (never the open internet).
static int isLocalNetwork(uint32_t addrNetOrder) {
    uint32_t a = ntohl(addrNetOrder);
    return (a >> 24) == 10 ||                      // 10.0.0.0/8
           (a >> 20) == ((172u << 4) | 1) ||       // 172.16.0.0/12
           (a >> 16) == ((192u << 8) | 168) ||     // 192.168.0.0/16
           (a >> 16) == ((169u << 8) | 254) ||     // 169.254.0.0/16 link-local
           (a >> 22) == ((100u << 2) | 1) ||       // 100.64.0.0/10 (Tailscale / CGNAT VPNs)
           (a >> 24) == 127;                       // loopback
}

#define MAX_RX_PACKETS_PER_SEC 4000                // normal stereo 48 kHz is ~190/s

static float sampleAt(const uint8_t* d, int type, int idx) {
    switch (type) {
        case 0x00: return ((int)d[idx] - 128) / 128.0f;                                   // UINT8
        case 0x01: { int16_t v; memcpy(&v, d + idx * 2, 2); return v / 32768.0f; }        // INT16
        case 0x02: { int32_t v = (int32_t)((uint32_t)d[idx*3] << 8 | (uint32_t)d[idx*3+1] << 16 | (uint32_t)d[idx*3+2] << 24);
                     return (float)(v / 2147483648.0); }                                  // INT24
        case 0x03: { int32_t v; memcpy(&v, d + idx * 4, 4); return (float)(v / 2147483648.0); } // INT32
        case 0x04: { float v; memcpy(&v, d + idx * 4, 4); return v; }                    // FLOAT32
        case 0x05: { double v; memcpy(&v, d + idx * 8, 8); return (float)v; }            // FLOAT64
    }
    return 0;
}

static void* rxMain(void* arg) {
    (void)arg;
    static const int bytesPer[] = { 1, 2, 3, 4, 4, 8 };
    uint8_t buf[2048];
    float l[PKT_FRAMES], r[PKT_FRAMES];
    time_t window = 0; int inWindow = 0;
    while (atomic_load(&gNetRunning)) {
        struct sockaddr_in from; socklen_t fl = sizeof(from);
        ssize_t n = recvfrom(gSock, buf, sizeof(buf), 0, (struct sockaddr*)&from, &fl);
        if (n < HDR || memcmp(buf, "VBAN", 4) != 0) continue;
        if ((buf[4] & 0xE0) != 0x00) continue;                       // audio only
        if (!atomic_load(&gRxEnabled)) continue;
        if (from.sin_addr.s_addr != gPeer.sin_addr.s_addr) continue;  // only the PC you named, always
        time_t now = time(NULL);
        if (now != window) { window = now; inWindow = 0; }
        if (++inWindow > MAX_RX_PACKETS_PER_SEC) continue;            // flood protection
        char name[17] = {0}; memcpy(name, buf + 8, 16);
        if (gRxName[0] && strncasecmp(name, gRxName, 16) != 0) continue;
        int type = buf[7] & 0x07;
        if ((buf[7] & 0xF0) != 0 || type > 5) continue;              // PCM only
        int frames = buf[5] + 1, chans = buf[6] + 1, bps = bytesPer[type];
        if (HDR + frames * chans * bps > n) continue;
        const uint8_t* d = buf + HDR;
        for (int i = 0; i < frames; i++) {
            l[i] = safeSample(sampleAt(d, type, i * chans));
            r[i] = safeSample(sampleAt(d, type, i * chans + (chans > 1 ? 1 : 0)));
        }
        ringPush(&gRx, l, r, (unsigned)frames, 0);
        atomic_fetch_add(&gRecv, 1);
        atomic_store(&gRxRate, kRates[(buf[4] & 0x1F) < NRATES ? (buf[4] & 0x1F) : 3]);
        atomic_store(&gRxChannels, chans);
        atomic_store(&gRxSource, from.sin_addr.s_addr);
    }
    return NULL;
}

#pragma mark - Public control

void pe_vban_stop(void) {
    if (!atomic_load(&gNetRunning)) return;
    atomic_store(&gNetRunning, 0);
    pthread_join(gTxThread, NULL);
    pthread_join(gRxThread, NULL);
    close(gSock);
    gSock = -1;
}

int pe_vban_start(const char* peerIP, int port, const char* txName, int txEnabled, int txBus,
                  const char* rxName, int rxEnabled, int rxFromPeerOnly) {
    pe_vban_stop();
    memset(&gPeer, 0, sizeof(gPeer));
    gPeer.sin_family = AF_INET;
    gPeer.sin_port = htons((uint16_t)port);
    if (inet_pton(AF_INET, peerIP, &gPeer.sin_addr) != 1) return -1;
    if (!isLocalNetwork(gPeer.sin_addr.s_addr)) return -4;
    if (port < 1024 || port > 65535) return -5;
    strlcpy(gTxName, txName ? txName : "", sizeof(gTxName));
    strlcpy(gRxName, rxName ? rxName : "", sizeof(gRxName));
    (void)rxFromPeerOnly;   // kept for API compatibility; the peer-only check is always on

    gSock = socket(AF_INET, SOCK_DGRAM, 0);
    if (gSock < 0) return -2;
    int yes = 1;
    setsockopt(gSock, SOL_SOCKET, SO_REUSEADDR, &yes, sizeof(yes));
    setsockopt(gSock, SOL_SOCKET, SO_REUSEPORT, &yes, sizeof(yes));
    int sndbuf = 1 << 20;
    setsockopt(gSock, SOL_SOCKET, SO_RCVBUF, &sndbuf, sizeof(sndbuf));
    struct timeval tv = { 0, 200000 };
    setsockopt(gSock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    struct sockaddr_in local = { 0 };
    local.sin_family = AF_INET;
    local.sin_port = htons((uint16_t)port);
    local.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(gSock, (struct sockaddr*)&local, sizeof(local)) != 0) { close(gSock); gSock = -1; return -3; }

    ringReset(&gTx); ringReset(&gRx);
    atomic_store(&gTxEnabled, txEnabled);
    atomic_store(&gRxEnabled, rxEnabled);
    atomic_store(&gTxBus, txBus);
    atomic_store(&gSent, 0); atomic_store(&gRecv, 0); atomic_store(&gDropped, 0);
    atomic_store(&gRxRate, 0); atomic_store(&gRxChannels, 0); atomic_store(&gRxSource, 0);
    atomic_store(&gNetRunning, 1);
    pthread_create(&gTxThread, NULL, txMain, NULL);
    pthread_create(&gRxThread, NULL, rxMain, NULL);
    return 0;
}

void pe_vban_stats(PEVbanStats* s) {
    s->sentPackets = atomic_load(&gSent);
    s->receivedPackets = atomic_load(&gRecv);
    s->droppedBlocks = atomic_load(&gDropped);
    s->rxSampleRate = atomic_load(&gRxRate);
    s->rxChannels = atomic_load(&gRxChannels);
    s->rxSourceIPv4 = atomic_load(&gRxSource);
    s->running = atomic_load(&gNetRunning);
}
