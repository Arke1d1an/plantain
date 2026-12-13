// PlantainEngine.h
// Realtime mixing engine. Runs entirely in C on the Core Audio IO thread:
// no allocations, no locks, no Objective-C/Swift runtime calls.

#ifndef PLANTAIN_ENGINE_H
#define PLANTAIN_ENGINE_H

#include <CoreAudio/CoreAudio.h>

#define PE_STRIPS 5   // 3 hardware inputs + 2 virtual inputs
#define PE_BUSES  5   // A1, A2, A3 (hardware outs) + B1, B2 (virtual outs)

// Where a channel lives in the IOProc's AudioBufferList. buffer < 0 means "not connected".
typedef struct {
    int buffer;
    int channel;
} PEChanRef;

// A strip input whose buffer is PE_REF_VBAN reads the incoming VBAN network stream (channel 0 = L, 1 = R).
#define PE_REF_VBAN (-2)

typedef struct {
    PEChanRef stripIn[PE_STRIPS][2];   // [strip][L/R]
    PEChanRef busOut[PE_BUSES][2];     // [bus][L/R]
    double    sampleRate;
} PERouting;

enum {
    PE_S_GAIN_DB = 0,   // -60 ... +12
    PE_S_MUTE,          // 0 / 1
    PE_S_PAN,           // -1 ... +1
    PE_S_EQ_LOW,        // dB, -12 ... +12
    PE_S_EQ_MID,
    PE_S_EQ_HIGH,
    PE_S_GATE,          // 0 (off) ... 1
    PE_S_COMP,          // 0 (off) ... 1
    PE_S_ROUTES,        // bitmask: bit 0 = A1 ... bit 4 = B2
    PE_S_MONO,          // 0 / 1 (sum L+R)
    PE_S_SOLO,          // 0 / 1
    PE_S_COUNT
};

enum {
    PE_B_GAIN_DB = 0,
    PE_B_MUTE,
    PE_B_MONO,
    PE_B_COUNT
};

// Helpers for building a routing table from Swift.
void pe_routing_clear(PERouting* r, double sampleRate);
void pe_routing_set_strip(PERouting* r, int strip, int lr, int buffer, int channel);
void pe_routing_set_bus(PERouting* r, int bus, int lr, int buffer, int channel);

// Start mixing on the given (aggregate) device. Returns noErr on success.
OSStatus pe_start(AudioObjectID device, const PERouting* routing);
void     pe_stop(void);
int      pe_is_running(void);

void  pe_set_strip(int strip, int param, float value);
void  pe_set_bus(int bus, int param, float value);

// Peak level (linear) since the last call, then reset.
float pe_take_strip_peak(int strip, int channel);
float pe_take_bus_peak(int bus, int channel);

// Number of IO cycles processed (for a liveness indicator).
unsigned long long pe_cycle_count(void);

// --- VBAN network audio (Voicemeeter's protocol) ---
typedef struct {
    unsigned long long sentPackets, receivedPackets, droppedBlocks;
    int rxSampleRate, rxChannels;
    unsigned rxSourceIPv4;   // network byte order
    int running;
} PEVbanStats;

// Returns 0 on success; -1 bad IP, -2 socket error, -3 port in use.
int  pe_vban_start(const char* peerIP, int port, const char* txName, int txEnabled, int txBus,
                   const char* rxName, int rxEnabled, int rxFromPeerOnly);
void pe_vban_stop(void);
void pe_vban_stats(PEVbanStats* stats);

#endif
