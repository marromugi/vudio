// Vudio - macOS Virtual Audio Device
// A Core Audio HAL Plugin that creates a virtual loopback audio device.
// Reference: BlackHole by Existential Audio Inc.

#include <CoreAudio/AudioServerPlugIn.h>
#include <CoreAudio/AudioHardware.h>
#include <CoreFoundation/CoreFoundation.h>
#include <mach/mach_time.h>
#include <os/log.h>
#include <pthread.h>
#include <stdatomic.h>
#include <string.h>

// =============================================================================
// Constants
// =============================================================================

#define kVudio_BundleID         "com.vudio.driver"
#define kVudio_DeviceName       "Vudio"
#define kVudio_DeviceUID        "VudioDevice_UID"
#define kVudio_ModelUID         "VudioModel_UID"
#define kVudio_Manufacturer     "Vudio"

#define kVudio_NumChannels      2
#define kVudio_SampleRate       48000.0
#define kVudio_BitsPerChannel   32
#define kVudio_BytesPerFrame    (kVudio_NumChannels * (kVudio_BitsPerChannel / 8))
#define kVudio_BufferFrameSize  512
#define kVudio_RingBufferFrames 65536

// Object IDs (fixed topology)
enum {
    kObjectID_PlugIn        = kAudioObjectPlugInObject,  // 1
    kObjectID_Device        = 2,
    kObjectID_Stream_Output = 3,
    kObjectID_Stream_Input  = 4,
    kObjectID_Volume_Output = 5,
    kObjectID_Volume_Input  = 6,
};

// =============================================================================
// Forward declarations
// =============================================================================

static HRESULT  Vudio_QueryInterface(void* inDriver, REFIID inUUID, LPVOID* outInterface);
static ULONG    Vudio_AddRef(void* inDriver);
static ULONG    Vudio_Release(void* inDriver);
static OSStatus Vudio_Initialize(AudioServerPlugInDriverRef inDriver, AudioServerPlugInHostRef inHost);
static OSStatus Vudio_CreateDevice(AudioServerPlugInDriverRef inDriver, CFDictionaryRef inDescription, const AudioServerPlugInClientInfo* inClientInfo, AudioObjectID* outDeviceObjectID);
static OSStatus Vudio_DestroyDevice(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID);
static OSStatus Vudio_AddDeviceClient(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, const AudioServerPlugInClientInfo* inClientInfo);
static OSStatus Vudio_RemoveDeviceClient(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, const AudioServerPlugInClientInfo* inClientInfo);
static OSStatus Vudio_PerformDeviceConfigurationChange(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt64 inChangeAction, void* inChangeInfo);
static OSStatus Vudio_AbortDeviceConfigurationChange(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt64 inChangeAction, void* inChangeInfo);
static Boolean  Vudio_HasProperty(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress);
static OSStatus Vudio_IsPropertySettable(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress, Boolean* outIsSettable);
static OSStatus Vudio_GetPropertyDataSize(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress, UInt32 inQualifierDataSize, const void* inQualifierData, UInt32* outDataSize);
static OSStatus Vudio_GetPropertyData(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress, UInt32 inQualifierDataSize, const void* inQualifierData, UInt32 inDataSize, UInt32* outDataSize, void* outData);
static OSStatus Vudio_SetPropertyData(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress, UInt32 inQualifierDataSize, const void* inQualifierData, UInt32 inDataSize, const void* inData);
static OSStatus Vudio_StartIO(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt32 inClientID);
static OSStatus Vudio_StopIO(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt32 inClientID);
static OSStatus Vudio_GetZeroTimeStamp(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt32 inClientID, Float64* outSampleTime, UInt64* outHostTime, UInt64* outSeed);
static OSStatus Vudio_WillDoIOOperation(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt32 inClientID, UInt32 inOperationID, Boolean* outWillDo, Boolean* outWillDoInPlace);
static OSStatus Vudio_BeginIOOperation(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt32 inClientID, UInt32 inOperationID, UInt32 inIOBufferFrameSize, const AudioServerPlugInIOCycleInfo* inIOCycleInfo);
static OSStatus Vudio_DoIOOperation(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, AudioObjectID inStreamObjectID, UInt32 inClientID, UInt32 inOperationID, UInt32 inIOBufferFrameSize, const AudioServerPlugInIOCycleInfo* inIOCycleInfo, void* ioMainBuffer, void* ioSecondaryBuffer);
static OSStatus Vudio_EndIOOperation(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt32 inClientID, UInt32 inOperationID, UInt32 inIOBufferFrameSize, const AudioServerPlugInIOCycleInfo* inIOCycleInfo);

// =============================================================================
// Static vtable and driver ref (BlackHole pattern)
// =============================================================================

// Level 1: The actual vtable struct with all function pointers
static AudioServerPlugInDriverInterface gVudioInterface = {
    NULL,                                       // _reserved
    Vudio_QueryInterface,
    Vudio_AddRef,
    Vudio_Release,
    Vudio_Initialize,
    Vudio_CreateDevice,
    Vudio_DestroyDevice,
    Vudio_AddDeviceClient,
    Vudio_RemoveDeviceClient,
    Vudio_PerformDeviceConfigurationChange,
    Vudio_AbortDeviceConfigurationChange,
    Vudio_HasProperty,
    Vudio_IsPropertySettable,
    Vudio_GetPropertyDataSize,
    Vudio_GetPropertyData,
    Vudio_SetPropertyData,
    Vudio_StartIO,
    Vudio_StopIO,
    Vudio_GetZeroTimeStamp,
    Vudio_WillDoIOOperation,
    Vudio_BeginIOOperation,
    Vudio_DoIOOperation,
    Vudio_EndIOOperation
};

// Level 2: Pointer TO the vtable
static AudioServerPlugInDriverInterface* gVudioInterfacePtr = &gVudioInterface;

// Level 3: Pointer TO the pointer (this is the AudioServerPlugInDriverRef)
static AudioServerPlugInDriverRef gVudioDriverRef = &gVudioInterfacePtr;

// =============================================================================
// Driver state (static globals)
// =============================================================================

static os_log_t     gLog = NULL;
static AudioServerPlugInHostRef gHost = NULL;

static pthread_mutex_t gMutex = PTHREAD_MUTEX_INITIALIZER;
static UInt32          gRefCount = 0;

// IO state
static atomic_bool  gIORunning = false;
static atomic_uint  gIOClientCount = 0;
static UInt64       gIOSampleTime = 0;
static UInt64       gIOHostTime = 0;
static UInt64       gIOSeed = 1;
static pthread_mutex_t gIOMutex = PTHREAD_MUTEX_INITIALIZER;

// Ring buffer for loopback (dynamically allocated)
static Float32* gRingBuffer = NULL;
static UInt64   gRingWritePos = 0;

// Device properties
static Float64 gSampleRate = kVudio_SampleRate;
static UInt32  gBufferFrameSize = kVudio_BufferFrameSize;
static Float32 gVolumeOutput = 1.0f;
static Float32 gVolumeInput = 1.0f;

// =============================================================================
// Helper: Convert volume scalar (0.0-1.0) to dB (-96.0 to 0.0)
// =============================================================================

static Float32 VudioVolume_ScalarToDb(Float32 scalar) {
    if (scalar <= 0.0f) return -96.0f;
    if (scalar >= 1.0f) return 0.0f;
    return 20.0f * log10f(scalar);
}

static Float32 VudioVolume_DbToScalar(Float32 db) {
    if (db <= -96.0f) return 0.0f;
    if (db >= 0.0f) return 1.0f;
    return powf(10.0f, db / 20.0f);
}

// =============================================================================
// Helper: host ticks <-> nanoseconds
// =============================================================================

static UInt64 VudioHostTime_NanosToTicks(UInt64 nanos) {
    mach_timebase_info_data_t info;
    mach_timebase_info(&info);
    return (nanos * info.denom) / info.numer;
}

// =============================================================================
// Factory function (entry point declared in Info.plist)
// =============================================================================

void* Vudio_Create(CFAllocatorRef allocator, CFUUIDRef requestedTypeUUID) {
    (void)allocator;

    CFUUIDRef audioServerPlugInTypeUUID =
        CFUUIDGetConstantUUIDWithBytes(NULL,
            0x44, 0x3A, 0xBA, 0xB8, 0xE7, 0xB3, 0x49, 0x1A,
            0xB9, 0x85, 0xBE, 0xB9, 0x18, 0x70, 0x30, 0xDB);

    if (!CFEqual(requestedTypeUUID, audioServerPlugInTypeUUID)) {
        return NULL;
    }

    gLog = os_log_create(kVudio_BundleID, "driver");
    os_log(gLog, "Vudio_Create: returning driver ref");

    return gVudioDriverRef;
}

// =============================================================================
// COM / IUnknown
// =============================================================================

static HRESULT Vudio_QueryInterface(void* inDriver, REFIID inUUID, LPVOID* outInterface) {
    (void)inDriver;

    CFUUIDRef interfaceUUID = CFUUIDCreateFromUUIDBytes(NULL, inUUID);
    CFUUIDRef iunknownUUID = CFUUIDGetConstantUUIDWithBytes(NULL,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46);
    CFUUIDRef driverInterfaceUUID = CFUUIDGetConstantUUIDWithBytes(NULL,
        0xEE, 0xA5, 0x77, 0x3D, 0xCC, 0x43, 0x49, 0xF1,
        0x8E, 0x00, 0x8F, 0x96, 0xE7, 0xD2, 0x3B, 0x17);

    Boolean matches = CFEqual(interfaceUUID, iunknownUUID) || CFEqual(interfaceUUID, driverInterfaceUUID);
    CFRelease(interfaceUUID);

    if (matches) {
        pthread_mutex_lock(&gMutex);
        ++gRefCount;
        pthread_mutex_unlock(&gMutex);
        *outInterface = gVudioDriverRef;
        return S_OK;
    }

    *outInterface = NULL;
    return E_NOINTERFACE;
}

static ULONG Vudio_AddRef(void* inDriver) {
    (void)inDriver;
    pthread_mutex_lock(&gMutex);
    ULONG count = ++gRefCount;
    pthread_mutex_unlock(&gMutex);
    return count;
}

static ULONG Vudio_Release(void* inDriver) {
    (void)inDriver;
    pthread_mutex_lock(&gMutex);
    ULONG count = --gRefCount;
    pthread_mutex_unlock(&gMutex);
    return count;
}

// =============================================================================
// Initialize
// =============================================================================

static OSStatus Vudio_Initialize(AudioServerPlugInDriverRef inDriver, AudioServerPlugInHostRef inHost) {
    (void)inDriver;
    gHost = inHost;

    // Allocate ring buffer
    if (gRingBuffer == NULL) {
        gRingBuffer = (Float32*)calloc(kVudio_RingBufferFrames * kVudio_NumChannels, sizeof(Float32));
    }

    os_log(gLog, "Vudio_Initialize: host registered, ring buffer allocated");
    return noErr;
}

// =============================================================================
// Stubs
// =============================================================================

static OSStatus Vudio_CreateDevice(AudioServerPlugInDriverRef inDriver, CFDictionaryRef inDescription, const AudioServerPlugInClientInfo* inClientInfo, AudioObjectID* outDeviceObjectID) {
    (void)inDriver; (void)inDescription; (void)inClientInfo; (void)outDeviceObjectID;
    return kAudioHardwareUnsupportedOperationError;
}

static OSStatus Vudio_DestroyDevice(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID) {
    (void)inDriver; (void)inDeviceObjectID;
    return kAudioHardwareUnsupportedOperationError;
}

static OSStatus Vudio_AddDeviceClient(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, const AudioServerPlugInClientInfo* inClientInfo) {
    (void)inDriver; (void)inDeviceObjectID; (void)inClientInfo;
    return noErr;
}

static OSStatus Vudio_RemoveDeviceClient(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, const AudioServerPlugInClientInfo* inClientInfo) {
    (void)inDriver; (void)inDeviceObjectID; (void)inClientInfo;
    return noErr;
}

static OSStatus Vudio_PerformDeviceConfigurationChange(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt64 inChangeAction, void* inChangeInfo) {
    (void)inDriver; (void)inDeviceObjectID; (void)inChangeAction; (void)inChangeInfo;
    return noErr;
}

static OSStatus Vudio_AbortDeviceConfigurationChange(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt64 inChangeAction, void* inChangeInfo) {
    (void)inDriver; (void)inDeviceObjectID; (void)inChangeAction; (void)inChangeInfo;
    return noErr;
}

// =============================================================================
// Property helpers
// =============================================================================

#define RETURN_SIZE(type) do { *outDataSize = sizeof(type); return noErr; } while(0)

#define CHECK_SIZE(type) do { \
    if (inDataSize < sizeof(type)) return kAudioHardwareBadPropertySizeError; \
} while(0)

#define WRITE_PROP(type, value) do { \
    CHECK_SIZE(type); \
    *((type*)outData) = (value); \
    *outDataSize = sizeof(type); \
    return noErr; \
} while(0)

// =============================================================================
// Plugin Properties
// =============================================================================

static Boolean Vudio_HasPlugInProperty(AudioObjectID inObjectID, const AudioObjectPropertyAddress* inAddress) {
    (void)inObjectID;
    switch (inAddress->mSelector) {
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

static OSStatus Vudio_IsPlugInPropertySettable(const AudioObjectPropertyAddress* inAddress, Boolean* outIsSettable) {
    switch (inAddress->mSelector) {
        case kAudioObjectPropertyBaseClass:
        case kAudioObjectPropertyClass:
        case kAudioObjectPropertyOwner:
        case kAudioObjectPropertyManufacturer:
        case kAudioObjectPropertyOwnedObjects:
        case kAudioPlugInPropertyDeviceList:
        case kAudioPlugInPropertyTranslateUIDToDevice:
        case kAudioPlugInPropertyResourceBundle:
            *outIsSettable = false;
            return noErr;
    }
    return kAudioHardwareUnknownPropertyError;
}

static OSStatus Vudio_GetPlugInPropertyDataSize(const AudioObjectPropertyAddress* inAddress, UInt32 inQualifierDataSize, const void* inQualifierData, UInt32* outDataSize) {
    (void)inQualifierDataSize; (void)inQualifierData;
    switch (inAddress->mSelector) {
        case kAudioObjectPropertyBaseClass:      RETURN_SIZE(AudioClassID);
        case kAudioObjectPropertyClass:          RETURN_SIZE(AudioClassID);
        case kAudioObjectPropertyOwner:          RETURN_SIZE(AudioObjectID);
        case kAudioObjectPropertyManufacturer:   RETURN_SIZE(CFStringRef);
        case kAudioObjectPropertyOwnedObjects:   *outDataSize = sizeof(AudioObjectID); return noErr;
        case kAudioPlugInPropertyDeviceList:      *outDataSize = sizeof(AudioObjectID); return noErr;
        case kAudioPlugInPropertyTranslateUIDToDevice: RETURN_SIZE(AudioObjectID);
        case kAudioPlugInPropertyResourceBundle: RETURN_SIZE(CFStringRef);
    }
    return kAudioHardwareUnknownPropertyError;
}

static OSStatus Vudio_GetPlugInPropertyData(const AudioObjectPropertyAddress* inAddress, UInt32 inQualifierDataSize, const void* inQualifierData, UInt32 inDataSize, UInt32* outDataSize, void* outData) {
    (void)inQualifierDataSize;
    switch (inAddress->mSelector) {
        case kAudioObjectPropertyBaseClass:
            WRITE_PROP(AudioClassID, kAudioObjectClassID);
        case kAudioObjectPropertyClass:
            WRITE_PROP(AudioClassID, kAudioPlugInClassID);
        case kAudioObjectPropertyOwner:
            WRITE_PROP(AudioObjectID, kAudioObjectPlugInObject);
        case kAudioObjectPropertyManufacturer: {
            CHECK_SIZE(CFStringRef);
            *((CFStringRef*)outData) = CFSTR(kVudio_Manufacturer);
            *outDataSize = sizeof(CFStringRef);
            return noErr;
        }
        case kAudioObjectPropertyOwnedObjects:
        case kAudioPlugInPropertyDeviceList: {
            CHECK_SIZE(AudioObjectID);
            *((AudioObjectID*)outData) = kObjectID_Device;
            *outDataSize = sizeof(AudioObjectID);
            return noErr;
        }
        case kAudioPlugInPropertyTranslateUIDToDevice: {
            CHECK_SIZE(AudioObjectID);
            CFStringRef uid = *((CFStringRef*)inQualifierData);
            AudioObjectID deviceID = kAudioObjectUnknown;
            if (uid && CFEqual(uid, CFSTR(kVudio_DeviceUID))) {
                deviceID = kObjectID_Device;
            }
            *((AudioObjectID*)outData) = deviceID;
            *outDataSize = sizeof(AudioObjectID);
            return noErr;
        }
        case kAudioPlugInPropertyResourceBundle: {
            CHECK_SIZE(CFStringRef);
            *((CFStringRef*)outData) = CFSTR("");
            *outDataSize = sizeof(CFStringRef);
            return noErr;
        }
    }
    return kAudioHardwareUnknownPropertyError;
}

// =============================================================================
// Device Properties
// =============================================================================

static Boolean Vudio_HasDeviceProperty(AudioObjectID inObjectID, const AudioObjectPropertyAddress* inAddress) {
    (void)inObjectID;
    switch (inAddress->mSelector) {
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
        case kAudioDevicePropertyDeviceCanBeDefaultDevice:
        case kAudioDevicePropertyDeviceCanBeDefaultSystemDevice:
        case kAudioDevicePropertyLatency:
        case kAudioDevicePropertyStreams:
        case kAudioObjectPropertyControlList:
        case kAudioDevicePropertyNominalSampleRate:
        case kAudioDevicePropertyAvailableNominalSampleRates:
        case kAudioDevicePropertySafetyOffset:
        case kAudioDevicePropertyZeroTimeStampPeriod:
        case kAudioDevicePropertyBufferFrameSize:
        case kAudioDevicePropertyBufferFrameSizeRange:
        case kAudioDevicePropertyIsHidden:
        case kAudioDevicePropertyPreferredChannelsForStereo:
            return true;
    }
    return false;
}

static OSStatus Vudio_IsDevicePropertySettable(const AudioObjectPropertyAddress* inAddress, Boolean* outIsSettable) {
    switch (inAddress->mSelector) {
        case kAudioDevicePropertyNominalSampleRate:
        case kAudioDevicePropertyBufferFrameSize:
            *outIsSettable = true;
            return noErr;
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
        case kAudioDevicePropertyDeviceCanBeDefaultDevice:
        case kAudioDevicePropertyDeviceCanBeDefaultSystemDevice:
        case kAudioDevicePropertyLatency:
        case kAudioDevicePropertyStreams:
        case kAudioObjectPropertyControlList:
        case kAudioDevicePropertyAvailableNominalSampleRates:
        case kAudioDevicePropertySafetyOffset:
        case kAudioDevicePropertyZeroTimeStampPeriod:
        case kAudioDevicePropertyBufferFrameSizeRange:
        case kAudioDevicePropertyIsHidden:
        case kAudioDevicePropertyPreferredChannelsForStereo:
            *outIsSettable = false;
            return noErr;
    }
    return kAudioHardwareUnknownPropertyError;
}

static OSStatus Vudio_GetDevicePropertyDataSize(const AudioObjectPropertyAddress* inAddress, UInt32* outDataSize) {
    switch (inAddress->mSelector) {
        case kAudioObjectPropertyBaseClass:        RETURN_SIZE(AudioClassID);
        case kAudioObjectPropertyClass:            RETURN_SIZE(AudioClassID);
        case kAudioObjectPropertyOwner:            RETURN_SIZE(AudioObjectID);
        case kAudioObjectPropertyName:             RETURN_SIZE(CFStringRef);
        case kAudioObjectPropertyManufacturer:     RETURN_SIZE(CFStringRef);
        case kAudioDevicePropertyDeviceUID:        RETURN_SIZE(CFStringRef);
        case kAudioDevicePropertyModelUID:         RETURN_SIZE(CFStringRef);
        case kAudioDevicePropertyTransportType:    RETURN_SIZE(UInt32);
        case kAudioDevicePropertyRelatedDevices:   *outDataSize = sizeof(AudioObjectID); return noErr;
        case kAudioDevicePropertyClockDomain:      RETURN_SIZE(UInt32);
        case kAudioDevicePropertyDeviceIsAlive:    RETURN_SIZE(UInt32);
        case kAudioDevicePropertyDeviceIsRunning:  RETURN_SIZE(UInt32);
        case kAudioDevicePropertyDeviceCanBeDefaultDevice:       RETURN_SIZE(UInt32);
        case kAudioDevicePropertyDeviceCanBeDefaultSystemDevice: RETURN_SIZE(UInt32);
        case kAudioDevicePropertyLatency:          RETURN_SIZE(UInt32);
        case kAudioDevicePropertySafetyOffset:     RETURN_SIZE(UInt32);
        case kAudioDevicePropertyZeroTimeStampPeriod: RETURN_SIZE(UInt32);
        case kAudioDevicePropertyNominalSampleRate: RETURN_SIZE(Float64);
        case kAudioDevicePropertyBufferFrameSize:  RETURN_SIZE(UInt32);
        case kAudioDevicePropertyBufferFrameSizeRange: RETURN_SIZE(AudioValueRange);
        case kAudioDevicePropertyIsHidden: RETURN_SIZE(UInt32);
        case kAudioDevicePropertyPreferredChannelsForStereo: *outDataSize = 2 * sizeof(UInt32); return noErr;

        case kAudioDevicePropertyAvailableNominalSampleRates:
            *outDataSize = 2 * sizeof(AudioValueRange);
            return noErr;

        case kAudioDevicePropertyStreams: {
            UInt32 count = 0;
            if (inAddress->mScope == kAudioObjectPropertyScopeGlobal) count = 2;
            else if (inAddress->mScope == kAudioObjectPropertyScopeInput) count = 1;
            else if (inAddress->mScope == kAudioObjectPropertyScopeOutput) count = 1;
            *outDataSize = count * sizeof(AudioObjectID);
            return noErr;
        }

        case kAudioObjectPropertyOwnedObjects: {
            UInt32 count = 4;
            if (inAddress->mScope == kAudioObjectPropertyScopeInput) count = 2;
            else if (inAddress->mScope == kAudioObjectPropertyScopeOutput) count = 2;
            *outDataSize = count * sizeof(AudioObjectID);
            return noErr;
        }

        case kAudioObjectPropertyControlList:
            *outDataSize = 2 * sizeof(AudioObjectID);
            return noErr;
    }
    return kAudioHardwareUnknownPropertyError;
}

static OSStatus Vudio_GetDevicePropertyData(const AudioObjectPropertyAddress* inAddress, UInt32 inDataSize, UInt32* outDataSize, void* outData) {
    switch (inAddress->mSelector) {
        case kAudioObjectPropertyBaseClass:
            WRITE_PROP(AudioClassID, kAudioObjectClassID);
        case kAudioObjectPropertyClass:
            WRITE_PROP(AudioClassID, kAudioDeviceClassID);
        case kAudioObjectPropertyOwner:
            WRITE_PROP(AudioObjectID, kObjectID_PlugIn);
        case kAudioObjectPropertyName: {
            CHECK_SIZE(CFStringRef);
            *((CFStringRef*)outData) = CFSTR(kVudio_DeviceName);
            *outDataSize = sizeof(CFStringRef);
            return noErr;
        }
        case kAudioObjectPropertyManufacturer: {
            CHECK_SIZE(CFStringRef);
            *((CFStringRef*)outData) = CFSTR(kVudio_Manufacturer);
            *outDataSize = sizeof(CFStringRef);
            return noErr;
        }
        case kAudioDevicePropertyDeviceUID: {
            CHECK_SIZE(CFStringRef);
            *((CFStringRef*)outData) = CFSTR(kVudio_DeviceUID);
            *outDataSize = sizeof(CFStringRef);
            return noErr;
        }
        case kAudioDevicePropertyModelUID: {
            CHECK_SIZE(CFStringRef);
            *((CFStringRef*)outData) = CFSTR(kVudio_ModelUID);
            *outDataSize = sizeof(CFStringRef);
            return noErr;
        }
        case kAudioDevicePropertyTransportType:
            WRITE_PROP(UInt32, kAudioDeviceTransportTypeVirtual);
        case kAudioDevicePropertyRelatedDevices:
            WRITE_PROP(AudioObjectID, kObjectID_Device);
        case kAudioDevicePropertyClockDomain:
            WRITE_PROP(UInt32, 0);
        case kAudioDevicePropertyDeviceIsAlive:
            WRITE_PROP(UInt32, 1);
        case kAudioDevicePropertyDeviceIsRunning:
            WRITE_PROP(UInt32, atomic_load(&gIORunning) ? 1 : 0);
        case kAudioDevicePropertyDeviceCanBeDefaultDevice:
            WRITE_PROP(UInt32, 1);
        case kAudioDevicePropertyDeviceCanBeDefaultSystemDevice:
            WRITE_PROP(UInt32, 1);
        case kAudioDevicePropertyLatency:
            WRITE_PROP(UInt32, 0);
        case kAudioDevicePropertySafetyOffset:
            WRITE_PROP(UInt32, 0);
        case kAudioDevicePropertyNominalSampleRate:
            WRITE_PROP(Float64, gSampleRate);
        case kAudioDevicePropertyBufferFrameSize:
            WRITE_PROP(UInt32, gBufferFrameSize);
        case kAudioDevicePropertyBufferFrameSizeRange: {
            CHECK_SIZE(AudioValueRange);
            AudioValueRange range = { 128, 4096 };
            *((AudioValueRange*)outData) = range;
            *outDataSize = sizeof(AudioValueRange);
            return noErr;
        }
        case kAudioDevicePropertyZeroTimeStampPeriod:
            WRITE_PROP(UInt32, gBufferFrameSize);
        case kAudioDevicePropertyIsHidden:
            WRITE_PROP(UInt32, 0);
        case kAudioDevicePropertyPreferredChannelsForStereo: {
            UInt32 needed = 2 * sizeof(UInt32);
            if (inDataSize < needed) return kAudioHardwareBadPropertySizeError;
            ((UInt32*)outData)[0] = 1;
            ((UInt32*)outData)[1] = 2;
            *outDataSize = needed;
            return noErr;
        }
        case kAudioDevicePropertyAvailableNominalSampleRates: {
            UInt32 needed = 2 * sizeof(AudioValueRange);
            if (inDataSize < needed) return kAudioHardwareBadPropertySizeError;
            AudioValueRange* ranges = (AudioValueRange*)outData;
            ranges[0].mMinimum = 44100.0;
            ranges[0].mMaximum = 44100.0;
            ranges[1].mMinimum = 48000.0;
            ranges[1].mMaximum = 48000.0;
            *outDataSize = needed;
            return noErr;
        }
        case kAudioDevicePropertyStreams: {
            if (inAddress->mScope == kAudioObjectPropertyScopeGlobal) {
                UInt32 needed = 2 * sizeof(AudioObjectID);
                if (inDataSize < needed) return kAudioHardwareBadPropertySizeError;
                AudioObjectID* ids = (AudioObjectID*)outData;
                ids[0] = kObjectID_Stream_Output;
                ids[1] = kObjectID_Stream_Input;
                *outDataSize = needed;
            } else if (inAddress->mScope == kAudioObjectPropertyScopeOutput) {
                WRITE_PROP(AudioObjectID, kObjectID_Stream_Output);
            } else if (inAddress->mScope == kAudioObjectPropertyScopeInput) {
                WRITE_PROP(AudioObjectID, kObjectID_Stream_Input);
            }
            return noErr;
        }
        case kAudioObjectPropertyOwnedObjects: {
            if (inAddress->mScope == kAudioObjectPropertyScopeGlobal) {
                UInt32 needed = 4 * sizeof(AudioObjectID);
                if (inDataSize < needed) return kAudioHardwareBadPropertySizeError;
                AudioObjectID* ids = (AudioObjectID*)outData;
                ids[0] = kObjectID_Stream_Output;
                ids[1] = kObjectID_Stream_Input;
                ids[2] = kObjectID_Volume_Output;
                ids[3] = kObjectID_Volume_Input;
                *outDataSize = needed;
            } else if (inAddress->mScope == kAudioObjectPropertyScopeOutput) {
                UInt32 needed = 2 * sizeof(AudioObjectID);
                if (inDataSize < needed) return kAudioHardwareBadPropertySizeError;
                AudioObjectID* ids = (AudioObjectID*)outData;
                ids[0] = kObjectID_Stream_Output;
                ids[1] = kObjectID_Volume_Output;
                *outDataSize = needed;
            } else if (inAddress->mScope == kAudioObjectPropertyScopeInput) {
                UInt32 needed = 2 * sizeof(AudioObjectID);
                if (inDataSize < needed) return kAudioHardwareBadPropertySizeError;
                AudioObjectID* ids = (AudioObjectID*)outData;
                ids[0] = kObjectID_Stream_Input;
                ids[1] = kObjectID_Volume_Input;
                *outDataSize = needed;
            }
            return noErr;
        }
        case kAudioObjectPropertyControlList: {
            UInt32 needed = 2 * sizeof(AudioObjectID);
            if (inDataSize < needed) return kAudioHardwareBadPropertySizeError;
            AudioObjectID* ids = (AudioObjectID*)outData;
            ids[0] = kObjectID_Volume_Output;
            ids[1] = kObjectID_Volume_Input;
            *outDataSize = needed;
            return noErr;
        }
    }
    return kAudioHardwareUnknownPropertyError;
}

static OSStatus Vudio_SetDevicePropertyData(const AudioObjectPropertyAddress* inAddress, UInt32 inDataSize, const void* inData) {
    switch (inAddress->mSelector) {
        case kAudioDevicePropertyNominalSampleRate: {
            if (inDataSize < sizeof(Float64)) return kAudioHardwareBadPropertySizeError;
            Float64 rate = *((const Float64*)inData);
            if (rate != 44100.0 && rate != 48000.0) return kAudioHardwareIllegalOperationError;
            gSampleRate = rate;
            return noErr;
        }
        case kAudioDevicePropertyBufferFrameSize: {
            if (inDataSize < sizeof(UInt32)) return kAudioHardwareBadPropertySizeError;
            UInt32 size = *((const UInt32*)inData);
            if (size < 128 || size > 4096) return kAudioHardwareIllegalOperationError;
            gBufferFrameSize = size;
            return noErr;
        }
    }
    return kAudioHardwareUnknownPropertyError;
}

// =============================================================================
// Stream Properties
// =============================================================================

static Boolean Vudio_HasStreamProperty(AudioObjectID inObjectID, const AudioObjectPropertyAddress* inAddress) {
    (void)inObjectID;
    switch (inAddress->mSelector) {
        case kAudioObjectPropertyBaseClass:
        case kAudioObjectPropertyClass:
        case kAudioObjectPropertyOwner:
        case kAudioObjectPropertyName:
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

static OSStatus Vudio_IsStreamPropertySettable(const AudioObjectPropertyAddress* inAddress, Boolean* outIsSettable) {
    switch (inAddress->mSelector) {
        case kAudioStreamPropertyIsActive:
        case kAudioStreamPropertyVirtualFormat:
        case kAudioStreamPropertyPhysicalFormat:
            *outIsSettable = true;
            return noErr;
        case kAudioObjectPropertyBaseClass:
        case kAudioObjectPropertyClass:
        case kAudioObjectPropertyOwner:
        case kAudioObjectPropertyName:
        case kAudioStreamPropertyDirection:
        case kAudioStreamPropertyTerminalType:
        case kAudioStreamPropertyStartingChannel:
        case kAudioStreamPropertyLatency:
        case kAudioStreamPropertyAvailableVirtualFormats:
        case kAudioStreamPropertyAvailablePhysicalFormats:
            *outIsSettable = false;
            return noErr;
    }
    return kAudioHardwareUnknownPropertyError;
}

static OSStatus Vudio_GetStreamPropertyDataSize(const AudioObjectPropertyAddress* inAddress, UInt32* outDataSize) {
    switch (inAddress->mSelector) {
        case kAudioObjectPropertyBaseClass:     RETURN_SIZE(AudioClassID);
        case kAudioObjectPropertyClass:         RETURN_SIZE(AudioClassID);
        case kAudioObjectPropertyOwner:         RETURN_SIZE(AudioObjectID);
        case kAudioObjectPropertyName:          RETURN_SIZE(CFStringRef);
        case kAudioStreamPropertyIsActive:      RETURN_SIZE(UInt32);
        case kAudioStreamPropertyDirection:     RETURN_SIZE(UInt32);
        case kAudioStreamPropertyTerminalType:  RETURN_SIZE(UInt32);
        case kAudioStreamPropertyStartingChannel: RETURN_SIZE(UInt32);
        case kAudioStreamPropertyLatency:       RETURN_SIZE(UInt32);
        case kAudioStreamPropertyVirtualFormat: RETURN_SIZE(AudioStreamBasicDescription);
        case kAudioStreamPropertyPhysicalFormat: RETURN_SIZE(AudioStreamBasicDescription);
        case kAudioStreamPropertyAvailableVirtualFormats:
        case kAudioStreamPropertyAvailablePhysicalFormats:
            *outDataSize = 2 * sizeof(AudioStreamRangedDescription);
            return noErr;
    }
    return kAudioHardwareUnknownPropertyError;
}

static AudioStreamBasicDescription Vudio_MakeStreamFormat(Float64 sampleRate) {
    AudioStreamBasicDescription desc = {0};
    desc.mSampleRate       = sampleRate;
    desc.mFormatID         = kAudioFormatLinearPCM;
    desc.mFormatFlags      = kAudioFormatFlagIsFloat | kAudioFormatFlagsNativeEndian | kAudioFormatFlagIsPacked;
    desc.mBitsPerChannel   = kVudio_BitsPerChannel;
    desc.mChannelsPerFrame = kVudio_NumChannels;
    desc.mBytesPerFrame    = kVudio_BytesPerFrame;
    desc.mFramesPerPacket  = 1;
    desc.mBytesPerPacket   = kVudio_BytesPerFrame;
    return desc;
}

static OSStatus Vudio_GetStreamPropertyData(AudioObjectID inObjectID, const AudioObjectPropertyAddress* inAddress, UInt32 inDataSize, UInt32* outDataSize, void* outData) {
    switch (inAddress->mSelector) {
        case kAudioObjectPropertyBaseClass:
            WRITE_PROP(AudioClassID, kAudioObjectClassID);
        case kAudioObjectPropertyClass:
            WRITE_PROP(AudioClassID, kAudioStreamClassID);
        case kAudioObjectPropertyOwner:
            WRITE_PROP(AudioObjectID, kObjectID_Device);
        case kAudioObjectPropertyName: {
            CHECK_SIZE(CFStringRef);
            if (inObjectID == kObjectID_Stream_Output)
                *((CFStringRef*)outData) = CFSTR("Vudio Output");
            else
                *((CFStringRef*)outData) = CFSTR("Vudio Input");
            *outDataSize = sizeof(CFStringRef);
            return noErr;
        }
        case kAudioStreamPropertyIsActive:
            WRITE_PROP(UInt32, 1);
        case kAudioStreamPropertyDirection:
            WRITE_PROP(UInt32, (inObjectID == kObjectID_Stream_Output) ? 0 : 1);
        case kAudioStreamPropertyTerminalType:
            WRITE_PROP(UInt32, (inObjectID == kObjectID_Stream_Output) ? kAudioStreamTerminalTypeSpeaker : kAudioStreamTerminalTypeMicrophone);
        case kAudioStreamPropertyStartingChannel:
            WRITE_PROP(UInt32, 1);
        case kAudioStreamPropertyLatency:
            WRITE_PROP(UInt32, 0);
        case kAudioStreamPropertyVirtualFormat:
        case kAudioStreamPropertyPhysicalFormat: {
            CHECK_SIZE(AudioStreamBasicDescription);
            *((AudioStreamBasicDescription*)outData) = Vudio_MakeStreamFormat(gSampleRate);
            *outDataSize = sizeof(AudioStreamBasicDescription);
            return noErr;
        }
        case kAudioStreamPropertyAvailableVirtualFormats:
        case kAudioStreamPropertyAvailablePhysicalFormats: {
            UInt32 needed = 2 * sizeof(AudioStreamRangedDescription);
            if (inDataSize < needed) return kAudioHardwareBadPropertySizeError;
            AudioStreamRangedDescription* descs = (AudioStreamRangedDescription*)outData;
            descs[0].mFormat = Vudio_MakeStreamFormat(44100.0);
            descs[0].mSampleRateRange.mMinimum = 44100.0;
            descs[0].mSampleRateRange.mMaximum = 44100.0;
            descs[1].mFormat = Vudio_MakeStreamFormat(48000.0);
            descs[1].mSampleRateRange.mMinimum = 48000.0;
            descs[1].mSampleRateRange.mMaximum = 48000.0;
            *outDataSize = needed;
            return noErr;
        }
    }
    return kAudioHardwareUnknownPropertyError;
}

static OSStatus Vudio_SetStreamPropertyData(const AudioObjectPropertyAddress* inAddress, UInt32 inDataSize, const void* inData) {
    switch (inAddress->mSelector) {
        case kAudioStreamPropertyIsActive:
            return noErr;
        case kAudioStreamPropertyVirtualFormat:
        case kAudioStreamPropertyPhysicalFormat: {
            if (inDataSize < sizeof(AudioStreamBasicDescription)) return kAudioHardwareBadPropertySizeError;
            const AudioStreamBasicDescription* desc = (const AudioStreamBasicDescription*)inData;
            if (desc->mSampleRate == 44100.0 || desc->mSampleRate == 48000.0) {
                gSampleRate = desc->mSampleRate;
            }
            return noErr;
        }
    }
    return kAudioHardwareUnknownPropertyError;
}

// =============================================================================
// Volume Control Properties
// =============================================================================

static Boolean Vudio_HasControlProperty(AudioObjectID inObjectID, const AudioObjectPropertyAddress* inAddress) {
    (void)inObjectID;
    switch (inAddress->mSelector) {
        case kAudioObjectPropertyBaseClass:
        case kAudioObjectPropertyClass:
        case kAudioObjectPropertyOwner:
        case kAudioObjectPropertyOwnedObjects:
        case kAudioLevelControlPropertyScalarValue:
        case kAudioLevelControlPropertyDecibelValue:
        case kAudioLevelControlPropertyDecibelRange:
        case kAudioControlPropertyScope:
        case kAudioControlPropertyElement:
            return true;
    }
    return false;
}

static OSStatus Vudio_IsControlPropertySettable(const AudioObjectPropertyAddress* inAddress, Boolean* outIsSettable) {
    switch (inAddress->mSelector) {
        case kAudioLevelControlPropertyScalarValue:
        case kAudioLevelControlPropertyDecibelValue:
            *outIsSettable = true;
            return noErr;
        case kAudioObjectPropertyBaseClass:
        case kAudioObjectPropertyClass:
        case kAudioObjectPropertyOwner:
        case kAudioObjectPropertyOwnedObjects:
        case kAudioLevelControlPropertyDecibelRange:
        case kAudioControlPropertyScope:
        case kAudioControlPropertyElement:
            *outIsSettable = false;
            return noErr;
    }
    return kAudioHardwareUnknownPropertyError;
}

static OSStatus Vudio_GetControlPropertyDataSize(const AudioObjectPropertyAddress* inAddress, UInt32* outDataSize) {
    switch (inAddress->mSelector) {
        case kAudioObjectPropertyBaseClass:     RETURN_SIZE(AudioClassID);
        case kAudioObjectPropertyClass:         RETURN_SIZE(AudioClassID);
        case kAudioObjectPropertyOwner:         RETURN_SIZE(AudioObjectID);
        case kAudioObjectPropertyOwnedObjects:  *outDataSize = 0; return noErr;
        case kAudioLevelControlPropertyScalarValue:  RETURN_SIZE(Float32);
        case kAudioLevelControlPropertyDecibelValue: RETURN_SIZE(Float32);
        case kAudioLevelControlPropertyDecibelRange: RETURN_SIZE(AudioValueRange);
        case kAudioControlPropertyScope:        RETURN_SIZE(AudioObjectPropertyScope);
        case kAudioControlPropertyElement:      RETURN_SIZE(AudioObjectPropertyElement);
    }
    return kAudioHardwareUnknownPropertyError;
}

static OSStatus Vudio_GetControlPropertyData(AudioObjectID inObjectID, const AudioObjectPropertyAddress* inAddress, UInt32 inDataSize, UInt32* outDataSize, void* outData) {
    Float32* volume = (inObjectID == kObjectID_Volume_Output) ? &gVolumeOutput : &gVolumeInput;
    (void)inDataSize;

    switch (inAddress->mSelector) {
        case kAudioObjectPropertyBaseClass:
            WRITE_PROP(AudioClassID, kAudioControlClassID);
        case kAudioObjectPropertyClass:
            WRITE_PROP(AudioClassID, kAudioVolumeControlClassID);
        case kAudioObjectPropertyOwner:
            WRITE_PROP(AudioObjectID, kObjectID_Device);
        case kAudioObjectPropertyOwnedObjects:
            *outDataSize = 0;
            return noErr;
        case kAudioLevelControlPropertyScalarValue:
            WRITE_PROP(Float32, *volume);
        case kAudioLevelControlPropertyDecibelValue:
            WRITE_PROP(Float32, VudioVolume_ScalarToDb(*volume));
        case kAudioLevelControlPropertyDecibelRange: {
            CHECK_SIZE(AudioValueRange);
            AudioValueRange range = { -96.0, 0.0 };
            *((AudioValueRange*)outData) = range;
            *outDataSize = sizeof(AudioValueRange);
            return noErr;
        }
        case kAudioControlPropertyScope:
            WRITE_PROP(AudioObjectPropertyScope,
                (inObjectID == kObjectID_Volume_Output) ? kAudioObjectPropertyScopeOutput : kAudioObjectPropertyScopeInput);
        case kAudioControlPropertyElement:
            WRITE_PROP(AudioObjectPropertyElement, kAudioObjectPropertyElementMain);
    }
    return kAudioHardwareUnknownPropertyError;
}

static OSStatus Vudio_SetControlPropertyData(AudioObjectID inObjectID, const AudioObjectPropertyAddress* inAddress, UInt32 inDataSize, const void* inData) {
    Float32* volume = (inObjectID == kObjectID_Volume_Output) ? &gVolumeOutput : &gVolumeInput;

    switch (inAddress->mSelector) {
        case kAudioLevelControlPropertyScalarValue: {
            if (inDataSize < sizeof(Float32)) return kAudioHardwareBadPropertySizeError;
            Float32 val = *((const Float32*)inData);
            if (val < 0.0f) val = 0.0f;
            if (val > 1.0f) val = 1.0f;
            *volume = val;
            return noErr;
        }
        case kAudioLevelControlPropertyDecibelValue: {
            if (inDataSize < sizeof(Float32)) return kAudioHardwareBadPropertySizeError;
            Float32 db = *((const Float32*)inData);
            *volume = VudioVolume_DbToScalar(db);
            return noErr;
        }
    }
    return kAudioHardwareUnknownPropertyError;
}

// =============================================================================
// Property dispatch
// =============================================================================

static Boolean Vudio_HasProperty(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress) {
    (void)inDriver; (void)inClientProcessID;
    switch (inObjectID) {
        case kObjectID_PlugIn:        return Vudio_HasPlugInProperty(inObjectID, inAddress);
        case kObjectID_Device:        return Vudio_HasDeviceProperty(inObjectID, inAddress);
        case kObjectID_Stream_Output:
        case kObjectID_Stream_Input:  return Vudio_HasStreamProperty(inObjectID, inAddress);
        case kObjectID_Volume_Output:
        case kObjectID_Volume_Input:  return Vudio_HasControlProperty(inObjectID, inAddress);
    }
    return false;
}

static OSStatus Vudio_IsPropertySettable(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress, Boolean* outIsSettable) {
    (void)inDriver; (void)inClientProcessID;
    switch (inObjectID) {
        case kObjectID_PlugIn:        return Vudio_IsPlugInPropertySettable(inAddress, outIsSettable);
        case kObjectID_Device:        return Vudio_IsDevicePropertySettable(inAddress, outIsSettable);
        case kObjectID_Stream_Output:
        case kObjectID_Stream_Input:  return Vudio_IsStreamPropertySettable(inAddress, outIsSettable);
        case kObjectID_Volume_Output:
        case kObjectID_Volume_Input:  return Vudio_IsControlPropertySettable(inAddress, outIsSettable);
    }
    return kAudioHardwareUnknownPropertyError;
}

static OSStatus Vudio_GetPropertyDataSize(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress, UInt32 inQualifierDataSize, const void* inQualifierData, UInt32* outDataSize) {
    (void)inDriver; (void)inClientProcessID;
    switch (inObjectID) {
        case kObjectID_PlugIn:        return Vudio_GetPlugInPropertyDataSize(inAddress, inQualifierDataSize, inQualifierData, outDataSize);
        case kObjectID_Device:        return Vudio_GetDevicePropertyDataSize(inAddress, outDataSize);
        case kObjectID_Stream_Output:
        case kObjectID_Stream_Input:  return Vudio_GetStreamPropertyDataSize(inAddress, outDataSize);
        case kObjectID_Volume_Output:
        case kObjectID_Volume_Input:  return Vudio_GetControlPropertyDataSize(inAddress, outDataSize);
    }
    return kAudioHardwareUnknownPropertyError;
}

static OSStatus Vudio_GetPropertyData(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress, UInt32 inQualifierDataSize, const void* inQualifierData, UInt32 inDataSize, UInt32* outDataSize, void* outData) {
    (void)inDriver; (void)inClientProcessID;
    switch (inObjectID) {
        case kObjectID_PlugIn:        return Vudio_GetPlugInPropertyData(inAddress, inQualifierDataSize, inQualifierData, inDataSize, outDataSize, outData);
        case kObjectID_Device:        return Vudio_GetDevicePropertyData(inAddress, inDataSize, outDataSize, outData);
        case kObjectID_Stream_Output:
        case kObjectID_Stream_Input:  return Vudio_GetStreamPropertyData(inObjectID, inAddress, inDataSize, outDataSize, outData);
        case kObjectID_Volume_Output:
        case kObjectID_Volume_Input:  return Vudio_GetControlPropertyData(inObjectID, inAddress, inDataSize, outDataSize, outData);
    }
    return kAudioHardwareUnknownPropertyError;
}

static OSStatus Vudio_SetPropertyData(AudioServerPlugInDriverRef inDriver, AudioObjectID inObjectID, pid_t inClientProcessID, const AudioObjectPropertyAddress* inAddress, UInt32 inQualifierDataSize, const void* inQualifierData, UInt32 inDataSize, const void* inData) {
    (void)inDriver; (void)inClientProcessID; (void)inQualifierDataSize; (void)inQualifierData;
    switch (inObjectID) {
        case kObjectID_Device:        return Vudio_SetDevicePropertyData(inAddress, inDataSize, inData);
        case kObjectID_Stream_Output:
        case kObjectID_Stream_Input:  return Vudio_SetStreamPropertyData(inAddress, inDataSize, inData);
        case kObjectID_Volume_Output:
        case kObjectID_Volume_Input:  return Vudio_SetControlPropertyData(inObjectID, inAddress, inDataSize, inData);
    }
    return kAudioHardwareUnknownPropertyError;
}

// =============================================================================
// IO Operations
// =============================================================================

static OSStatus Vudio_StartIO(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt32 inClientID) {
    (void)inDriver; (void)inDeviceObjectID; (void)inClientID;

    pthread_mutex_lock(&gIOMutex);

    unsigned int prevCount = atomic_fetch_add(&gIOClientCount, 1);
    if (prevCount == 0) {
        gIOSampleTime = 0;
        gIOHostTime = mach_absolute_time();
        gIOSeed++;
        gRingWritePos = 0;
        if (gRingBuffer) {
            memset(gRingBuffer, 0, kVudio_RingBufferFrames * kVudio_NumChannels * sizeof(Float32));
        }
        atomic_store(&gIORunning, true);
        os_log(gLog, "Vudio: IO started");
    }

    pthread_mutex_unlock(&gIOMutex);
    return noErr;
}

static OSStatus Vudio_StopIO(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt32 inClientID) {
    (void)inDriver; (void)inDeviceObjectID; (void)inClientID;

    pthread_mutex_lock(&gIOMutex);

    unsigned int prevCount = atomic_fetch_sub(&gIOClientCount, 1);
    if (prevCount == 1) {
        atomic_store(&gIORunning, false);
        os_log(gLog, "Vudio: IO stopped");
    }

    pthread_mutex_unlock(&gIOMutex);
    return noErr;
}

static OSStatus Vudio_GetZeroTimeStamp(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt32 inClientID, Float64* outSampleTime, UInt64* outHostTime, UInt64* outSeed) {
    (void)inDriver; (void)inDeviceObjectID; (void)inClientID;

    UInt64 currentHostTime = mach_absolute_time();
    Float64 sampleRate = gSampleRate;
    UInt32 period = gBufferFrameSize;

    // Calculate how many periods have elapsed since IO started
    Float64 hostTicksPerPeriod = VudioHostTime_NanosToTicks((UInt64)((Float64)period / sampleRate * 1000000000.0));
    UInt64 elapsed = currentHostTime - gIOHostTime;
    UInt64 periodsElapsed = (UInt64)((Float64)elapsed / hostTicksPerPeriod);

    *outSampleTime = (Float64)(periodsElapsed * period);
    *outHostTime = gIOHostTime + (UInt64)(periodsElapsed * hostTicksPerPeriod);
    *outSeed = gIOSeed;

    return noErr;
}

static OSStatus Vudio_WillDoIOOperation(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt32 inClientID, UInt32 inOperationID, Boolean* outWillDo, Boolean* outWillDoInPlace) {
    (void)inDriver; (void)inDeviceObjectID; (void)inClientID;

    switch (inOperationID) {
        case kAudioServerPlugInIOOperationWriteMix:
            *outWillDo = true;
            *outWillDoInPlace = true;
            return noErr;
        case kAudioServerPlugInIOOperationReadInput:
            *outWillDo = true;
            *outWillDoInPlace = true;
            return noErr;
        default:
            *outWillDo = false;
            *outWillDoInPlace = true;
            return noErr;
    }
}

static OSStatus Vudio_BeginIOOperation(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt32 inClientID, UInt32 inOperationID, UInt32 inIOBufferFrameSize, const AudioServerPlugInIOCycleInfo* inIOCycleInfo) {
    (void)inDriver; (void)inDeviceObjectID; (void)inClientID; (void)inOperationID; (void)inIOBufferFrameSize; (void)inIOCycleInfo;
    return noErr;
}

static OSStatus Vudio_DoIOOperation(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, AudioObjectID inStreamObjectID, UInt32 inClientID, UInt32 inOperationID, UInt32 inIOBufferFrameSize, const AudioServerPlugInIOCycleInfo* inIOCycleInfo, void* ioMainBuffer, void* ioSecondaryBuffer) {
    (void)inDriver; (void)inDeviceObjectID; (void)inStreamObjectID; (void)inClientID; (void)inIOCycleInfo; (void)ioSecondaryBuffer;

    if (!gRingBuffer) return noErr;

    UInt32 sampleCount = inIOBufferFrameSize * kVudio_NumChannels;
    Float32* buffer = (Float32*)ioMainBuffer;

    switch (inOperationID) {
        case kAudioServerPlugInIOOperationWriteMix: {
            // Output: write audio data into ring buffer
            UInt64 writePos = gRingWritePos;
            Float32 vol = gVolumeOutput;
            for (UInt32 i = 0; i < sampleCount; i++) {
                UInt64 idx = (writePos + i) % (kVudio_RingBufferFrames * kVudio_NumChannels);
                gRingBuffer[idx] = buffer[i] * vol;
            }
            gRingWritePos = (writePos + sampleCount) % (kVudio_RingBufferFrames * kVudio_NumChannels);
            break;
        }
        case kAudioServerPlugInIOOperationReadInput: {
            // Input: read audio data from ring buffer
            UInt64 totalSamples = kVudio_RingBufferFrames * kVudio_NumChannels;
            UInt64 readPos = (gRingWritePos + totalSamples - sampleCount) % totalSamples;
            Float32 vol = gVolumeInput;
            for (UInt32 i = 0; i < sampleCount; i++) {
                UInt64 idx = (readPos + i) % totalSamples;
                buffer[i] = gRingBuffer[idx] * vol;
            }
            break;
        }
    }

    return noErr;
}

static OSStatus Vudio_EndIOOperation(AudioServerPlugInDriverRef inDriver, AudioObjectID inDeviceObjectID, UInt32 inClientID, UInt32 inOperationID, UInt32 inIOBufferFrameSize, const AudioServerPlugInIOCycleInfo* inIOCycleInfo) {
    (void)inDriver; (void)inDeviceObjectID; (void)inClientID; (void)inOperationID; (void)inIOBufferFrameSize; (void)inIOCycleInfo;
    return noErr;
}
