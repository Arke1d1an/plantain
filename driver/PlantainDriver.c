// PlantainDriver.c
// A Core Audio AudioServerPlugIn that publishes four stereo loopback devices:
//
//   Plantain Virtual In     - apps play into it, the mixer records it (virtual strip 1)
//   Plantain Virtual AUX    - apps play into it, the mixer records it (virtual strip 2)
//   Plantain Bus B1         - the mixer plays into it, apps (Zoom, OBS...) record it
//   Plantain Bus B2         - same, second virtual output bus
//
// Each device is a loopback: whatever is written to its output side comes back
// out of its input side ~2 IO buffers later.

#include <CoreAudio/AudioServerPlugIn.h>
#include <mach/mach_time.h>
#include <pthread.h>
#include <stdatomic.h>
#include <string.h>
#include <stdlib.h>
#include <math.h>

#pragma mark - Configuration

#define kManufacturer        "Plantain Audio"
#define kNumDevices          4
#define kChannels            2
#define kRingFrames          16384
#define kBytesPerFrame       (kChannels * sizeof(Float32))

static const char* kDeviceNames[kNumDevices] = {
    "Plantain Virtual In", "Plantain Virtual AUX", "Plantain Bus B1", "Plantain Bus B2"
};
static const char* kDeviceUIDs[kNumDevices] = {
    "PlantainVirtualIn_UID", "PlantainVirtualAUX_UID", "PlantainBusB1_UID", "PlantainBusB2_UID"
};
static const Float64 kSampleRates[] = { 44100.0, 48000.0, 88200.0, 96000.0 };
#define kNumSampleRates (sizeof(kSampleRates) / sizeof(kSampleRates[0]))

// Object IDs. Plug-in is always 1 (kAudioObjectPlugInObject).
// Device d: 10*(d+1), its input stream +1, output stream +2.
#define DEVICE_ID(d)        ((AudioObjectID)(10 * ((d) + 1)))
#define INPUT_STREAM_ID(d)  (DEVICE_ID(d) + 1)
#define OUTPUT_STREAM_ID(d) (DEVICE_ID(d) + 2)

enum { kObjNone, kObjPlugIn, kObjDevice, kObjInputStream, kObjOutputStream };

static int ClassifyObject(AudioObjectID obj, int* outDevice) {
    if (obj == kAudioObjectPlugInObject) { *outDevice = -1; return kObjPlugIn; }
    if (obj < 10) return kObjNone;
    int d = (int)(obj / 10) - 1;
    if (d < 0 || d >= kNumDevices) return kObjNone;
    *outDevice = d;
    switch (obj % 10) {
        case 0: return kObjDevice;
        case 1: return kObjInputStream;
        case 2: return kObjOutputStream;
        default: return kObjNone;
    }
}

#pragma mark - State

typedef struct {
    pthread_mutex_t  mutex;
    Float64          sampleRate;
    Float64          pendingSampleRate;
    UInt32           ioClients;
    Boolean          inputActive;
    Boolean          outputActive;
    // Clock
    Float64          hostTicksPerFrame;
    UInt64           anchorHostTime;
    UInt64           numberTimeStamps;
    // Loopback ring
    Float32*         ring;
    Float64          lastWriteEnd;     // sample time one past the last frame written
    Boolean          hasWritten;
} DeviceState;

static DeviceState                 gDevices[kNumDevices];
static AudioServerPlugInHostRef    gHost = NULL;
static atomic_uint                 gRefCount = 0;
static Float64                     gHostClockFrequency = 0;

#pragma mark - Interface declarations

static HRESULT  Plantain_QueryInterface(void*, REFIID, LPVOID*);
static ULONG    Plantain_AddRef(void*);
static ULONG    Plantain_Release(void*);
static OSStatus Plantain_Initialize(AudioServerPlugInDriverRef, AudioServerPlugInHostRef);
static OSStatus Plantain_CreateDevice(AudioServerPlugInDriverRef, CFDictionaryRef, const AudioServerPlugInClientInfo*, AudioObjectID*);
static OSStatus Plantain_DestroyDevice(AudioServerPlugInDriverRef, AudioObjectID);
static OSStatus Plantain_AddDeviceClient(AudioServerPlugInDriverRef, AudioObjectID, const AudioServerPlugInClientInfo*);
static OSStatus Plantain_RemoveDeviceClient(AudioServerPlugInDriverRef, AudioObjectID, const AudioServerPlugInClientInfo*);
static OSStatus Plantain_PerformDeviceConfigurationChange(AudioServerPlugInDriverRef, AudioObjectID, UInt64, void*);
static OSStatus Plantain_AbortDeviceConfigurationChange(AudioServerPlugInDriverRef, AudioObjectID, UInt64, void*);
static Boolean  Plantain_HasProperty(AudioServerPlugInDriverRef, AudioObjectID, pid_t, const AudioObjectPropertyAddress*);
static OSStatus Plantain_IsPropertySettable(AudioServerPlugInDriverRef, AudioObjectID, pid_t, const AudioObjectPropertyAddress*, Boolean*);
static OSStatus Plantain_GetPropertyDataSize(AudioServerPlugInDriverRef, AudioObjectID, pid_t, const AudioObjectPropertyAddress*, UInt32, const void*, UInt32*);
static OSStatus Plantain_GetPropertyData(AudioServerPlugInDriverRef, AudioObjectID, pid_t, const AudioObjectPropertyAddress*, UInt32, const void*, UInt32, UInt32*, void*);
static OSStatus Plantain_SetPropertyData(AudioServerPlugInDriverRef, AudioObjectID, pid_t, const AudioObjectPropertyAddress*, UInt32, const void*, UInt32, const void*);
static OSStatus Plantain_StartIO(AudioServerPlugInDriverRef, AudioObjectID, UInt32);
static OSStatus Plantain_StopIO(AudioServerPlugInDriverRef, AudioObjectID, UInt32);
static OSStatus Plantain_GetZeroTimeStamp(AudioServerPlugInDriverRef, AudioObjectID, UInt32, Float64*, UInt64*, UInt64*);
static OSStatus Plantain_WillDoIOOperation(AudioServerPlugInDriverRef, AudioObjectID, UInt32, UInt32, Boolean*, Boolean*);
static OSStatus Plantain_BeginIOOperation(AudioServerPlugInDriverRef, AudioObjectID, UInt32, UInt32, UInt32, const AudioServerPlugInIOCycleInfo*);
static OSStatus Plantain_DoIOOperation(AudioServerPlugInDriverRef, AudioObjectID, AudioObjectID, UInt32, UInt32, UInt32, const AudioServerPlugInIOCycleInfo*, void*, void*);
static OSStatus Plantain_EndIOOperation(AudioServerPlugInDriverRef, AudioObjectID, UInt32, UInt32, UInt32, const AudioServerPlugInIOCycleInfo*);

static AudioServerPlugInDriverInterface gInterface = {
    NULL,
    Plantain_QueryInterface, Plantain_AddRef, Plantain_Release,
    Plantain_Initialize, Plantain_CreateDevice, Plantain_DestroyDevice,
    Plantain_AddDeviceClient, Plantain_RemoveDeviceClient,
    Plantain_PerformDeviceConfigurationChange, Plantain_AbortDeviceConfigurationChange,
    Plantain_HasProperty, Plantain_IsPropertySettable, Plantain_GetPropertyDataSize,
    Plantain_GetPropertyData, Plantain_SetPropertyData,
    Plantain_StartIO, Plantain_StopIO, Plantain_GetZeroTimeStamp,
    Plantain_WillDoIOOperation, Plantain_BeginIOOperation, Plantain_DoIOOperation,
    Plantain_EndIOOperation
};
static AudioServerPlugInDriverInterface* gInterfacePtr = &gInterface;
static AudioServerPlugInDriverRef        gDriverRef = &gInterfacePtr;

#pragma mark - Factory

void* PlantainFactory(CFAllocatorRef allocator, CFUUIDRef requestedTypeUUID);
void* PlantainFactory(CFAllocatorRef allocator, CFUUIDRef requestedTypeUUID) {
    (void)allocator;
    if (CFEqual(requestedTypeUUID, kAudioServerPlugInTypeUUID)) {
        return gDriverRef;
    }
    return NULL;
}

#pragma mark - IUnknown

static HRESULT Plantain_QueryInterface(void* inDriver, REFIID inUUID, LPVOID* outInterface) {
    if (inDriver != gDriverRef || outInterface == NULL) return kAudioHardwareIllegalOperationError;
    CFUUIDRef requested = CFUUIDCreateFromUUIDBytes(NULL, inUUID);
    HRESULT result = E_NOINTERFACE;
    if (CFEqual(requested, IUnknownUUID) || CFEqual(requested, kAudioServerPlugInDriverInterfaceUUID)) {
        atomic_fetch_add(&gRefCount, 1);
        *outInterface = gDriverRef;
        result = S_OK;
    }
    CFRelease(requested);
    return result;
}

static ULONG Plantain_AddRef(void* inDriver) {
    if (inDriver != gDriverRef) return 0;
    return atomic_fetch_add(&gRefCount, 1) + 1;
}

static ULONG Plantain_Release(void* inDriver) {
    if (inDriver != gDriverRef) return 0;
    unsigned int old = atomic_load(&gRefCount);
    if (old > 0) old = atomic_fetch_sub(&gRefCount, 1);
    return old > 0 ? old - 1 : 0;
}

#pragma mark - Lifecycle

static void UpdateClock(DeviceState* dev) {
    dev->hostTicksPerFrame = gHostClockFrequency / dev->sampleRate;
}

static OSStatus Plantain_Initialize(AudioServerPlugInDriverRef inDriver, AudioServerPlugInHostRef inHost) {
    if (inDriver != gDriverRef) return kAudioHardwareBadObjectError;
    gHost = inHost;

    mach_timebase_info_data_t tb;
    mach_timebase_info(&tb);
    gHostClockFrequency = 1.0e9 * (Float64)tb.denom / (Float64)tb.numer;

    for (int d = 0; d < kNumDevices; d++) {
        DeviceState* dev = &gDevices[d];
        pthread_mutex_init(&dev->mutex, NULL);
        dev->sampleRate = 48000.0;
        dev->pendingSampleRate = 48000.0;
        dev->ioClients = 0;
        dev->inputActive = true;
        dev->outputActive = true;
        dev->ring = (Float32*)calloc(kRingFrames * kChannels, sizeof(Float32));
        dev->hasWritten = false;
        dev->lastWriteEnd = 0;
        UpdateClock(dev);
    }
    return 0;
}

static OSStatus Plantain_CreateDevice(AudioServerPlugInDriverRef d, CFDictionaryRef desc, const AudioServerPlugInClientInfo* ci, AudioObjectID* out) {
    (void)d; (void)desc; (void)ci; (void)out;
    return kAudioHardwareUnsupportedOperationError;
}
static OSStatus Plantain_DestroyDevice(AudioServerPlugInDriverRef d, AudioObjectID id) {
    (void)d; (void)id;
    return kAudioHardwareUnsupportedOperationError;
}
static OSStatus Plantain_AddDeviceClient(AudioServerPlugInDriverRef d, AudioObjectID id, const AudioServerPlugInClientInfo* ci) {
    (void)d; (void)id; (void)ci; return 0;
}
static OSStatus Plantain_RemoveDeviceClient(AudioServerPlugInDriverRef d, AudioObjectID id, const AudioServerPlugInClientInfo* ci) {
    (void)d; (void)id; (void)ci; return 0;
}

static OSStatus Plantain_PerformDeviceConfigurationChange(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceID, UInt64 inChangeAction, void* inChangeInfo) {
    (void)inChangeAction; (void)inChangeInfo;
    int d;
    if (inDriver != gDriverRef || ClassifyObject(inDeviceID, &d) != kObjDevice) return kAudioHardwareBadObjectError;
    DeviceState* dev = &gDevices[d];
    pthread_mutex_lock(&dev->mutex);
    dev->sampleRate = dev->pendingSampleRate;
    UpdateClock(dev);
    memset(dev->ring, 0, kRingFrames * kBytesPerFrame);
    dev->hasWritten = false;
    pthread_mutex_unlock(&dev->mutex);
    return 0;
}

static OSStatus Plantain_AbortDeviceConfigurationChange(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceID, UInt64 a, void* i) {
    (void)inDriver; (void)inDeviceID; (void)a; (void)i;
    return 0;
}

#pragma mark - Property helpers

static void FillASBD(AudioStreamBasicDescription* f, Float64 rate) {
    memset(f, 0, sizeof(*f));
    f->mSampleRate = rate;
    f->mFormatID = kAudioFormatLinearPCM;
    f->mFormatFlags = kAudioFormatFlagIsFloat | kAudioFormatFlagsNativeEndian | kAudioFormatFlagIsPacked;
    f->mBytesPerPacket = kBytesPerFrame;
    f->mFramesPerPacket = 1;
    f->mBytesPerFrame = kBytesPerFrame;
    f->mChannelsPerFrame = kChannels;
    f->mBitsPerChannel = 32;
}

static Boolean PlugInHasProperty(const AudioObjectPropertyAddress* a) {
    switch (a->mSelector) {
        case kAudioObjectPropertyBaseClass:
        case kAudioObjectPropertyClass:
        case kAudioObjectPropertyOwner:
        case kAudioObjectPropertyManufacturer:
        case kAudioObjectPropertyOwnedObjects:
        case kAudioPlugInPropertyDeviceList:
        case kAudioPlugInPropertyTranslateUIDToDevice:
        case kAudioPlugInPropertyResourceBundle:
            return true;
    }
    return false;
}

static Boolean DeviceHasProperty(const AudioObjectPropertyAddress* a) {
    switch (a->mSelector) {
        case kAudioObjectPropertyBaseClass:
        case kAudioObjectPropertyClass:
        case kAudioObjectPropertyOwner:
        case kAudioObjectPropertyName:
        case kAudioObjectPropertyManufacturer:
        case kAudioObjectPropertyOwnedObjects:
        case kAudioDevicePropertyDeviceUID:
        case kAudioDevicePropertyModelUID:
        case kAudioDevicePropertyTransportType:
        case kAudioDevicePropertyRelatedDevices:
        case kAudioDevicePropertyClockDomain:
        case kAudioDevicePropertyDeviceIsAlive:
        case kAudioDevicePropertyDeviceIsRunning:
        case kAudioObjectPropertyControlList:
        case kAudioDevicePropertyNominalSampleRate:
        case kAudioDevicePropertyAvailableNominalSampleRates:
        case kAudioDevicePropertyIsHidden:
        case kAudioDevicePropertyZeroTimeStampPeriod:
        case kAudioDevicePropertyStreams:
            return true;
        case kAudioDevicePropertyDeviceCanBeDefaultDevice:
        case kAudioDevicePropertyDeviceCanBeDefaultSystemDevice:
        case kAudioDevicePropertyLatency:
        case kAudioDevicePropertySafetyOffset:
        case kAudioDevicePropertyPreferredChannelsForStereo:
            return a->mScope == kAudioObjectPropertyScopeInput || a->mScope == kAudioObjectPropertyScopeOutput;
    }
    return false;
}

static Boolean StreamHasProperty(const AudioObjectPropertyAddress* a) {
    switch (a->mSelector) {
        case kAudioObjectPropertyBaseClass:
        case kAudioObjectPropertyClass:
        case kAudioObjectPropertyOwner:
        case kAudioObjectPropertyOwnedObjects:
        case kAudioStreamPropertyIsActive:
        case kAudioStreamPropertyDirection:
        case kAudioStreamPropertyTerminalType:
        case kAudioStreamPropertyStartingChannel:
        case kAudioStreamPropertyLatency:
        case kAudioStreamPropertyVirtualFormat:
        case kAudioStreamPropertyPhysicalFormat:
        case kAudioStreamPropertyAvailableVirtualFormats:
        case kAudioStreamPropertyAvailablePhysicalFormats:
            return true;
    }
    return false;
}

static Boolean Plantain_HasProperty(AudioServerPlugInDriverRef inDriver, AudioObjectID obj, pid_t pid, const AudioObjectPropertyAddress* a) {
    (void)pid;
    if (inDriver != gDriverRef || a == NULL) return false;
    int d;
    switch (ClassifyObject(obj, &d)) {
        case kObjPlugIn: return PlugInHasProperty(a);
        case kObjDevice: return DeviceHasProperty(a);
        case kObjInputStream:
        case kObjOutputStream: return StreamHasProperty(a);
    }
    return false;
}

static OSStatus Plantain_IsPropertySettable(AudioServerPlugInDriverRef inDriver, AudioObjectID obj, pid_t pid, const AudioObjectPropertyAddress* a, Boolean* out) {
    if (!Plantain_HasProperty(inDriver, obj, pid, a) || out == NULL) return kAudioHardwareUnknownPropertyError;
    int d;
    int kind = ClassifyObject(obj, &d);
    *out = false;
    if (kind == kObjDevice && a->mSelector == kAudioDevicePropertyNominalSampleRate) *out = true;
    if ((kind == kObjInputStream || kind == kObjOutputStream) &&
        (a->mSelector == kAudioStreamPropertyIsActive ||
         a->mSelector == kAudioStreamPropertyVirtualFormat ||
         a->mSelector == kAudioStreamPropertyPhysicalFormat)) *out = true;
    return 0;
}

// Size and data are computed by one routine: when outData is NULL only the size is produced.
static OSStatus GetProperty(AudioObjectID obj, const AudioObjectPropertyAddress* a,
                            UInt32 qualSize, const void* qual,
                            UInt32 inDataSize, UInt32* outSize, void* outData);

static OSStatus Plantain_GetPropertyDataSize(AudioServerPlugInDriverRef inDriver, AudioObjectID obj, pid_t pid, const AudioObjectPropertyAddress* a, UInt32 qs, const void* q, UInt32* outSize) {
    (void)pid;
    if (inDriver != gDriverRef || a == NULL || outSize == NULL) return kAudioHardwareIllegalOperationError;
    return GetProperty(obj, a, qs, q, UINT32_MAX, outSize, NULL);
}

static OSStatus Plantain_GetPropertyData(AudioServerPlugInDriverRef inDriver, AudioObjectID obj, pid_t pid, const AudioObjectPropertyAddress* a, UInt32 qs, const void* q, UInt32 inDataSize, UInt32* outSize, void* outData) {
    (void)pid;
    if (inDriver != gDriverRef || a == NULL || outSize == NULL || outData == NULL) return kAudioHardwareIllegalOperationError;
    return GetProperty(obj, a, qs, q, inDataSize, outSize, outData);
}

#define PUT_SCALAR(TYPE, VALUE) do {                                   \
        if (inDataSize < sizeof(TYPE)) return kAudioHardwareBadPropertySizeError; \
        *outSize = sizeof(TYPE);                                       \
        if (outData) *(TYPE*)outData = (VALUE);                        \
        return 0;                                                      \
    } while (0)

#define PUT_CFSTRING(CSTR) do {                                        \
        if (inDataSize < sizeof(CFStringRef)) return kAudioHardwareBadPropertySizeError; \
        *outSize = sizeof(CFStringRef);                                \
        if (outData) *(CFStringRef*)outData = CFStringCreateWithCString(NULL, (CSTR), kCFStringEncodingUTF8); \
        return 0;                                                      \
    } while (0)

// Write up to n IDs, respecting the caller's buffer size.
static OSStatus PutIDs(const AudioObjectID* ids, UInt32 n, UInt32 inDataSize, UInt32* outSize, void* outData) {
    UInt32 fit = outData ? (UInt32)(inDataSize / sizeof(AudioObjectID)) : n;
    if (fit > n) fit = n;
    *outSize = fit * (UInt32)sizeof(AudioObjectID);
    if (outData) memcpy(outData, ids, *outSize);
    return 0;
}

static OSStatus GetProperty(AudioObjectID obj, const AudioObjectPropertyAddress* a,
                            UInt32 qualSize, const void* qual,
                            UInt32 inDataSize, UInt32* outSize, void* outData) {
    int d;
    int kind = ClassifyObject(obj, &d);

    if (kind == kObjPlugIn) {
        AudioObjectID ids[kNumDevices];
        for (int i = 0; i < kNumDevices; i++) ids[i] = DEVICE_ID(i);
        switch (a->mSelector) {
            case kAudioObjectPropertyBaseClass: PUT_SCALAR(AudioClassID, kAudioObjectClassID);
            case kAudioObjectPropertyClass:     PUT_SCALAR(AudioClassID, kAudioPlugInClassID);
            case kAudioObjectPropertyOwner:     PUT_SCALAR(AudioObjectID, kAudioObjectUnknown);
            case kAudioObjectPropertyManufacturer: PUT_CFSTRING(kManufacturer);
            case kAudioObjectPropertyOwnedObjects:
            case kAudioPlugInPropertyDeviceList:
                return PutIDs(ids, kNumDevices, inDataSize, outSize, outData);
            case kAudioPlugInPropertyTranslateUIDToDevice: {
                if (inDataSize < sizeof(AudioObjectID)) return kAudioHardwareBadPropertySizeError;
                *outSize = sizeof(AudioObjectID);
                if (!outData) return 0;
                AudioObjectID found = kAudioObjectUnknown;
                if (qualSize == sizeof(CFStringRef) && qual != NULL) {
                    CFStringRef uid = *(const CFStringRef*)qual;
                    for (int i = 0; i < kNumDevices; i++) {
                        CFStringRef mine = CFStringCreateWithCString(NULL, kDeviceUIDs[i], kCFStringEncodingUTF8);
                        if (uid && CFStringCompare(uid, mine, 0) == kCFCompareEqualTo) found = DEVICE_ID(i);
                        CFRelease(mine);
                    }
                }
                *(AudioObjectID*)outData = found;
                return 0;
            }
            case kAudioPlugInPropertyResourceBundle: PUT_CFSTRING("");
        }
        return kAudioHardwareUnknownPropertyError;
    }

    if (kind == kObjDevice) {
        DeviceState* dev = &gDevices[d];
        switch (a->mSelector) {
            case kAudioObjectPropertyBaseClass: PUT_SCALAR(AudioClassID, kAudioObjectClassID);
            case kAudioObjectPropertyClass:     PUT_SCALAR(AudioClassID, kAudioDeviceClassID);
            case kAudioObjectPropertyOwner:     PUT_SCALAR(AudioObjectID, kAudioObjectPlugInObject);
            case kAudioObjectPropertyName:      PUT_CFSTRING(kDeviceNames[d]);
            case kAudioObjectPropertyManufacturer: PUT_CFSTRING(kManufacturer);
            case kAudioDevicePropertyDeviceUID: PUT_CFSTRING(kDeviceUIDs[d]);
            case kAudioDevicePropertyModelUID:  PUT_CFSTRING("PlantainLoopback_ModelUID");
            case kAudioDevicePropertyTransportType: PUT_SCALAR(UInt32, kAudioDeviceTransportTypeVirtual);
            case kAudioDevicePropertyClockDomain:   PUT_SCALAR(UInt32, 0);
            case kAudioDevicePropertyDeviceIsAlive: PUT_SCALAR(UInt32, 1);
            case kAudioDevicePropertyDeviceIsRunning: {
                pthread_mutex_lock(&dev->mutex);
                UInt32 running = dev->ioClients > 0;
                pthread_mutex_unlock(&dev->mutex);
                PUT_SCALAR(UInt32, running);
            }
            case kAudioDevicePropertyDeviceCanBeDefaultDevice:       PUT_SCALAR(UInt32, 1);
            case kAudioDevicePropertyDeviceCanBeDefaultSystemDevice: PUT_SCALAR(UInt32, 1);
            case kAudioDevicePropertyLatency:       PUT_SCALAR(UInt32, 0);
            case kAudioDevicePropertySafetyOffset:  PUT_SCALAR(UInt32, 0);
            case kAudioDevicePropertyIsHidden:      PUT_SCALAR(UInt32, 0);
            case kAudioDevicePropertyZeroTimeStampPeriod: PUT_SCALAR(UInt32, kRingFrames);
            case kAudioDevicePropertyNominalSampleRate: {
                pthread_mutex_lock(&dev->mutex);
                Float64 sr = dev->sampleRate;
                pthread_mutex_unlock(&dev->mutex);
                PUT_SCALAR(Float64, sr);
            }
            case kAudioDevicePropertyAvailableNominalSampleRates: {
                UInt32 fit = outData ? (UInt32)(inDataSize / sizeof(AudioValueRange)) : (UInt32)kNumSampleRates;
                if (fit > kNumSampleRates) fit = kNumSampleRates;
                *outSize = fit * (UInt32)sizeof(AudioValueRange);
                if (outData) {
                    AudioValueRange* r = (AudioValueRange*)outData;
                    for (UInt32 i = 0; i < fit; i++) { r[i].mMinimum = kSampleRates[i]; r[i].mMaximum = kSampleRates[i]; }
                }
                return 0;
            }
            case kAudioDevicePropertyRelatedDevices: {
                AudioObjectID me = obj;
                return PutIDs(&me, 1, inDataSize, outSize, outData);
            }
            case kAudioObjectPropertyControlList:
                *outSize = 0;
                return 0;
            case kAudioObjectPropertyOwnedObjects:
            case kAudioDevicePropertyStreams: {
                AudioObjectID ids[2];
                UInt32 n = 0;
                if (a->mScope == kAudioObjectPropertyScopeGlobal || a->mScope == kAudioObjectPropertyScopeInput) ids[n++] = INPUT_STREAM_ID(d);
                if (a->mScope == kAudioObjectPropertyScopeGlobal || a->mScope == kAudioObjectPropertyScopeOutput) ids[n++] = OUTPUT_STREAM_ID(d);
                return PutIDs(ids, n, inDataSize, outSize, outData);
            }
            case kAudioDevicePropertyPreferredChannelsForStereo: {
                if (inDataSize < 2 * sizeof(UInt32)) return kAudioHardwareBadPropertySizeError;
                *outSize = 2 * sizeof(UInt32);
                if (outData) { ((UInt32*)outData)[0] = 1; ((UInt32*)outData)[1] = 2; }
                return 0;
            }
        }
        return kAudioHardwareUnknownPropertyError;
    }

    if (kind == kObjInputStream || kind == kObjOutputStream) {
        DeviceState* dev = &gDevices[d];
        Boolean isInput = (kind == kObjInputStream);
        switch (a->mSelector) {
            case kAudioObjectPropertyBaseClass: PUT_SCALAR(AudioClassID, kAudioObjectClassID);
            case kAudioObjectPropertyClass:     PUT_SCALAR(AudioClassID, kAudioStreamClassID);
            case kAudioObjectPropertyOwner:     PUT_SCALAR(AudioObjectID, DEVICE_ID(d));
            case kAudioObjectPropertyOwnedObjects: *outSize = 0; return 0;
            case kAudioStreamPropertyIsActive: {
                pthread_mutex_lock(&dev->mutex);
                UInt32 v = isInput ? dev->inputActive : dev->outputActive;
                pthread_mutex_unlock(&dev->mutex);
                PUT_SCALAR(UInt32, v);
            }
            case kAudioStreamPropertyDirection:     PUT_SCALAR(UInt32, isInput ? 1 : 0);
            case kAudioStreamPropertyTerminalType:  PUT_SCALAR(UInt32, isInput ? kAudioStreamTerminalTypeLine : kAudioStreamTerminalTypeSpeaker);
            case kAudioStreamPropertyStartingChannel: PUT_SCALAR(UInt32, 1);
            case kAudioStreamPropertyLatency:       PUT_SCALAR(UInt32, 0);
            case kAudioStreamPropertyVirtualFormat:
            case kAudioStreamPropertyPhysicalFormat: {
                if (inDataSize < sizeof(AudioStreamBasicDescription)) return kAudioHardwareBadPropertySizeError;
                *outSize = sizeof(AudioStreamBasicDescription);
                if (outData) {
                    pthread_mutex_lock(&dev->mutex);
                    FillASBD((AudioStreamBasicDescription*)outData, dev->sampleRate);
                    pthread_mutex_unlock(&dev->mutex);
                }
                return 0;
            }
            case kAudioStreamPropertyAvailableVirtualFormats:
            case kAudioStreamPropertyAvailablePhysicalFormats: {
                UInt32 fit = outData ? (UInt32)(inDataSize / sizeof(AudioStreamRangedDescription)) : (UInt32)kNumSampleRates;
                if (fit > kNumSampleRates) fit = kNumSampleRates;
                *outSize = fit * (UInt32)sizeof(AudioStreamRangedDescription);
                if (outData) {
                    AudioStreamRangedDescription* r = (AudioStreamRangedDescription*)outData;
                    for (UInt32 i = 0; i < fit; i++) {
                        FillASBD(&r[i].mFormat, kSampleRates[i]);
                        r[i].mSampleRateRange.mMinimum = kSampleRates[i];
                        r[i].mSampleRateRange.mMaximum = kSampleRates[i];
                    }
                }
                return 0;
            }
        }
        return kAudioHardwareUnknownPropertyError;
    }

    return kAudioHardwareBadObjectError;
}

static Boolean IsSupportedRate(Float64 r) {
    for (size_t i = 0; i < kNumSampleRates; i++) if (fabs(kSampleRates[i] - r) < 0.5) return true;
    return false;
}

static OSStatus RequestRateChange(int d, Float64 rate) {
    if (!IsSupportedRate(rate)) return kAudioHardwareIllegalOperationError;
    DeviceState* dev = &gDevices[d];
    pthread_mutex_lock(&dev->mutex);
    Boolean same = fabs(dev->sampleRate - rate) < 0.5;
    if (!same) dev->pendingSampleRate = rate;
    pthread_mutex_unlock(&dev->mutex);
    if (same) return 0;
    // The host calls PerformDeviceConfigurationChange when it is safe.
    return gHost->RequestDeviceConfigurationChange(gHost, DEVICE_ID(d), 0, NULL);
}

static OSStatus Plantain_SetPropertyData(AudioServerPlugInDriverRef inDriver, AudioObjectID obj, pid_t pid, const AudioObjectPropertyAddress* a, UInt32 qs, const void* q, UInt32 inDataSize, const void* inData) {
    (void)pid; (void)qs; (void)q;
    if (inDriver != gDriverRef || a == NULL || inData == NULL) return kAudioHardwareIllegalOperationError;
    int d;
    int kind = ClassifyObject(obj, &d);

    if (kind == kObjDevice && a->mSelector == kAudioDevicePropertyNominalSampleRate) {
        if (inDataSize != sizeof(Float64)) return kAudioHardwareBadPropertySizeError;
        return RequestRateChange(d, *(const Float64*)inData);
    }
    if (kind == kObjInputStream || kind == kObjOutputStream) {
        DeviceState* dev = &gDevices[d];
        if (a->mSelector == kAudioStreamPropertyIsActive) {
            if (inDataSize != sizeof(UInt32)) return kAudioHardwareBadPropertySizeError;
            Boolean v = *(const UInt32*)inData != 0;
            pthread_mutex_lock(&dev->mutex);
            if (kind == kObjInputStream) dev->inputActive = v; else dev->outputActive = v;
            pthread_mutex_unlock(&dev->mutex);
            AudioObjectPropertyAddress changed = { kAudioStreamPropertyIsActive, kAudioObjectPropertyScopeGlobal, kAudioObjectPropertyElementMain };
            gHost->PropertiesChanged(gHost, obj, 1, &changed);
            return 0;
        }
        if (a->mSelector == kAudioStreamPropertyVirtualFormat || a->mSelector == kAudioStreamPropertyPhysicalFormat) {
            if (inDataSize != sizeof(AudioStreamBasicDescription)) return kAudioHardwareBadPropertySizeError;
            const AudioStreamBasicDescription* f = (const AudioStreamBasicDescription*)inData;
            if (f->mFormatID != kAudioFormatLinearPCM || f->mChannelsPerFrame != kChannels || f->mBitsPerChannel != 32 ||
                !(f->mFormatFlags & kAudioFormatFlagIsFloat)) return kAudioDeviceUnsupportedFormatError;
            return RequestRateChange(d, f->mSampleRate);
        }
    }
    return kAudioHardwareUnknownPropertyError;
}

#pragma mark - IO

static OSStatus Plantain_StartIO(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceID, UInt32 inClientID) {
    (void)inClientID;
    int d;
    if (inDriver != gDriverRef || ClassifyObject(inDeviceID, &d) != kObjDevice) return kAudioHardwareBadObjectError;
    DeviceState* dev = &gDevices[d];
    pthread_mutex_lock(&dev->mutex);
    if (dev->ioClients == 0) {
        dev->numberTimeStamps = 0;
        dev->anchorHostTime = mach_absolute_time();
        memset(dev->ring, 0, kRingFrames * kBytesPerFrame);
        dev->hasWritten = false;
        dev->lastWriteEnd = 0;
    }
    dev->ioClients++;
    pthread_mutex_unlock(&dev->mutex);
    return 0;
}

static OSStatus Plantain_StopIO(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceID, UInt32 inClientID) {
    (void)inClientID;
    int d;
    if (inDriver != gDriverRef || ClassifyObject(inDeviceID, &d) != kObjDevice) return kAudioHardwareBadObjectError;
    DeviceState* dev = &gDevices[d];
    pthread_mutex_lock(&dev->mutex);
    if (dev->ioClients > 0) dev->ioClients--;
    pthread_mutex_unlock(&dev->mutex);
    return 0;
}

static OSStatus Plantain_GetZeroTimeStamp(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceID, UInt32 inClientID, Float64* outSampleTime, UInt64* outHostTime, UInt64* outSeed) {
    (void)inClientID;
    int d;
    if (inDriver != gDriverRef || ClassifyObject(inDeviceID, &d) != kObjDevice) return kAudioHardwareBadObjectError;
    DeviceState* dev = &gDevices[d];
    pthread_mutex_lock(&dev->mutex);
    UInt64 now = mach_absolute_time();
    Float64 ticksPerRing = dev->hostTicksPerFrame * (Float64)kRingFrames;
    UInt64 nextTick = dev->anchorHostTime + (UInt64)((Float64)(dev->numberTimeStamps + 1) * ticksPerRing);
    if (nextTick <= now) dev->numberTimeStamps++;
    *outSampleTime = (Float64)(dev->numberTimeStamps * kRingFrames);
    *outHostTime = dev->anchorHostTime + (UInt64)((Float64)dev->numberTimeStamps * ticksPerRing);
    *outSeed = 1;
    pthread_mutex_unlock(&dev->mutex);
    return 0;
}

static OSStatus Plantain_WillDoIOOperation(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceID, UInt32 inClientID, UInt32 op, Boolean* outWillDo, Boolean* outInPlace) {
    (void)inDriver; (void)inDeviceID; (void)inClientID;
    Boolean will = (op == kAudioServerPlugInIOOperationReadInput || op == kAudioServerPlugInIOOperationWriteMix);
    if (outWillDo) *outWillDo = will;
    if (outInPlace) *outInPlace = true;
    return 0;
}

static OSStatus Plantain_BeginIOOperation(AudioServerPlugInDriverRef a, AudioObjectID b, UInt32 c, UInt32 e, UInt32 f, const AudioServerPlugInIOCycleInfo* g) {
    (void)a; (void)b; (void)c; (void)e; (void)f; (void)g; return 0;
}
static OSStatus Plantain_EndIOOperation(AudioServerPlugInDriverRef a, AudioObjectID b, UInt32 c, UInt32 e, UInt32 f, const AudioServerPlugInIOCycleInfo* g) {
    (void)a; (void)b; (void)c; (void)e; (void)f; (void)g; return 0;
}

static OSStatus Plantain_DoIOOperation(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceID, AudioObjectID inStreamID, UInt32 inClientID, UInt32 op, UInt32 frames, const AudioServerPlugInIOCycleInfo* cycle, void* ioMainBuffer, void* ioSecondaryBuffer) {
    (void)inStreamID; (void)inClientID; (void)ioSecondaryBuffer;
    int d;
    if (inDriver != gDriverRef || ClassifyObject(inDeviceID, &d) != kObjDevice || ioMainBuffer == NULL) return kAudioHardwareBadObjectError;
    DeviceState* dev = &gDevices[d];
    Float32* buf = (Float32*)ioMainBuffer;
    if (frames > kRingFrames) frames = kRingFrames;

    pthread_mutex_lock(&dev->mutex);
    if (op == kAudioServerPlugInIOOperationWriteMix) {
        Float64 start = cycle->mOutputTime.mSampleTime;
        if (start < 0) start = 0;
        // If the writer skipped ahead (paused, then resumed), clear the gap so old audio never leaks out.
        if (dev->hasWritten && start > dev->lastWriteEnd) {
            Float64 gapLo = dev->lastWriteEnd;
            if (start - gapLo > kRingFrames) gapLo = start - kRingFrames;
            for (Float64 t = gapLo; t < start; t += 1.0) {
                UInt64 p = (UInt64)t % kRingFrames;
                for (int c = 0; c < kChannels; c++) dev->ring[p * kChannels + c] = 0.0f;
            }
        }
        UInt64 pos = (UInt64)start % kRingFrames;
        UInt32 first = (UInt32)((kRingFrames - pos) < frames ? (kRingFrames - pos) : frames);
        memcpy(dev->ring + pos * kChannels, buf, first * kBytesPerFrame);
        if (first < frames) memcpy(dev->ring, buf + first * kChannels, (frames - first) * kBytesPerFrame);
        Float64 end = start + frames;
        if (!dev->hasWritten || end > dev->lastWriteEnd) dev->lastWriteEnd = end;
        dev->hasWritten = true;
    } else if (op == kAudioServerPlugInIOOperationReadInput) {
        Float64 start = cycle->mInputTime.mSampleTime;
        // Only frames that were actually written recently are valid; everything else is silence.
        Float64 validLo = dev->lastWriteEnd - kRingFrames;
        Float64 validHi = dev->lastWriteEnd;
        for (UInt32 i = 0; i < frames; i++) {
            Float64 t = start + i;
            Float32* out = buf + i * kChannels;
            if (dev->hasWritten && t >= validLo && t < validHi && t >= 0) {
                UInt64 pos = (UInt64)t % kRingFrames;
                for (int c = 0; c < kChannels; c++) out[c] = dev->ring[pos * kChannels + c];
            } else {
                for (int c = 0; c < kChannels; c++) out[c] = 0.0f;
            }
        }
    }
    pthread_mutex_unlock(&dev->mutex);
    return 0;
}
