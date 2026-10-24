// The slice of Windows' headers win32_media.c compiles against, for the host (#101): the base
// types, the Media Foundation and WASAPI interfaces it calls (only the methods it calls, with
// mingw-w64's C signatures and COBJMACROS spellings), and their GUIDs with the real values
// (copied from zig's mingw-w64 headers). The vtables here are not Windows' layouts: nothing
// crosses a binary boundary on the host, and the Windows build compiles the same calls against
// the real headers (tests/windows_compile.sh), which is what checks the names and types.
#ifndef FAKE_WIN32_API_H
#define FAKE_WIN32_API_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define WINAPI
#define STDMETHODCALLTYPE

typedef int32_t HRESULT;
typedef uint32_t DWORD;
typedef uint32_t UINT32;
typedef uint64_t UINT64;
typedef uint32_t ULONG;
typedef int32_t LONG;
typedef int64_t LONGLONG;
typedef uint8_t BYTE;
typedef uint8_t UINT8;
typedef uint16_t WORD;
typedef int BOOL;
typedef uint16_t WCHAR;
typedef WCHAR *LPWSTR;
typedef void *HANDLE;
typedef int64_t REFERENCE_TIME;
typedef uintptr_t ULONG_PTR;

typedef struct GUID {
    uint32_t Data1;
    uint16_t Data2;
    uint16_t Data3;
    uint8_t Data4[8];
} GUID;
typedef GUID IID;
typedef const GUID *REFGUID;
typedef const GUID *REFIID;
typedef const GUID *LPCGUID;

#define IsEqualGUID(a, b) (memcmp((a), (b), sizeof(GUID)) == 0)
#define SUCCEEDED(result) ((HRESULT)(result) >= 0)
#define FAILED(result) ((HRESULT)(result) < 0)
#define S_OK ((HRESULT)0)
#define S_FALSE ((HRESULT)1)
#define E_FAIL ((HRESULT)0x80004005)
#define E_NOINTERFACE ((HRESULT)0x80004002)
#define E_OUTOFMEMORY ((HRESULT)0x8007000E)
#define E_INVALIDARG ((HRESULT)0x80070057)

#define FAKE_GUID(name, a, b, c, d0, d1, d2, d3, d4, d5, d6, d7) \
    static const GUID name = {a, b, c, {d0, d1, d2, d3, d4, d5, d6, d7}};
#define FAKE_MEDIA_GUID(name, fourcc) \
    static const GUID name = {fourcc, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};
#define FAKE_FOURCC(a, b, c, d) ((uint32_t)(a) | (uint32_t)(b) << 8 | (uint32_t)(c) << 16 | (uint32_t)(d) << 24)

FAKE_GUID(MF_MT_MAJOR_TYPE, 0x48eba18e, 0xf8c9, 0x4687, 0xbf, 0x11, 0x0a, 0x74, 0xc9, 0xf9, 0x6a, 0x8f)
FAKE_GUID(MF_MT_SUBTYPE, 0xf7e34c9a, 0x42e8, 0x4714, 0xb7, 0x4b, 0xcb, 0x29, 0xd7, 0x2c, 0x35, 0xe5)
FAKE_GUID(MF_MT_FRAME_SIZE, 0x1652c33d, 0xd6b2, 0x4012, 0xb8, 0x34, 0x72, 0x03, 0x08, 0x49, 0xa3, 0x7d)
FAKE_GUID(MF_MT_INTERLACE_MODE, 0xe2724bb8, 0xe676, 0x4806, 0xb4, 0xb2, 0xa8, 0xd6, 0xef, 0xb4, 0x4c, 0xcd)
FAKE_GUID(MF_MT_AAC_PAYLOAD_TYPE, 0xbfbabe79, 0x7434, 0x4d1c, 0x94, 0xf0, 0x72, 0xa3, 0xb9, 0xe1, 0x71, 0x88)
FAKE_GUID(MF_MT_AAC_AUDIO_PROFILE_LEVEL_INDICATION, 0x7632f0e6, 0x9538, 0x4d61, 0xac, 0xda, 0xea, 0x29, 0xc8, 0xc1, 0x44, 0x56)
FAKE_GUID(MF_MT_USER_DATA, 0xb6bc765f, 0x4c3b, 0x40a4, 0xbd, 0x51, 0x25, 0x35, 0xb6, 0x6f, 0xe0, 0x9d)
FAKE_GUID(MF_MT_AUDIO_SAMPLES_PER_SECOND, 0x5faeeae7, 0x0290, 0x4c31, 0x9e, 0x8a, 0xc5, 0x34, 0xf6, 0x8d, 0x9d, 0xba)
FAKE_GUID(MF_MT_AUDIO_NUM_CHANNELS, 0x37e48bf5, 0x645e, 0x4c5b, 0x89, 0xde, 0xad, 0xa9, 0xe2, 0x9b, 0x69, 0x6a)
FAKE_GUID(MF_MT_AUDIO_BITS_PER_SAMPLE, 0xf2deb57f, 0x40fa, 0x4764, 0xaa, 0x33, 0xed, 0x4f, 0x2d, 0x1f, 0xf6, 0x69)
FAKE_GUID(MF_MT_MINIMUM_DISPLAY_APERTURE, 0xd7388766, 0x18fe, 0x48c6, 0xa1, 0x77, 0xee, 0x89, 0x48, 0x67, 0xc8, 0xc4)
FAKE_GUID(MF_MT_DEFAULT_STRIDE, 0x644b4e48, 0x1e02, 0x4516, 0xb0, 0xeb, 0xc0, 0x1c, 0xa9, 0xd4, 0x9a, 0xc6)
FAKE_GUID(MF_MT_YUV_MATRIX, 0x3e23d450, 0x2c75, 0x4d25, 0xa0, 0x0e, 0xb9, 0x16, 0x70, 0xd1, 0x23, 0x27)
FAKE_GUID(MF_MT_VIDEO_NOMINAL_RANGE, 0xc21b8ee5, 0xb956, 0x4071, 0x8d, 0xaf, 0x32, 0x5e, 0xdf, 0x5c, 0xab, 0x11)
FAKE_GUID(MFMediaType_Video, 0x73646976, 0x0000, 0x0010, 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71)
FAKE_GUID(MFMediaType_Audio, 0x73647561, 0x0000, 0x0010, 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71)
FAKE_GUID(MFT_CATEGORY_VIDEO_DECODER, 0xd6c02d4b, 0x6833, 0x45b4, 0x97, 0x1a, 0x05, 0xa4, 0xb0, 0x4b, 0xab, 0x91)
FAKE_GUID(MFT_CATEGORY_AUDIO_DECODER, 0x9ea73fb4, 0xef7a, 0x4559, 0x8d, 0x5d, 0x71, 0x9d, 0x8f, 0x04, 0x26, 0xc7)
FAKE_GUID(IID_IMFTransform, 0xbf94c121, 0x5b05, 0x4e6f, 0x80, 0x00, 0xba, 0x59, 0x89, 0x61, 0x41, 0x4d)
FAKE_GUID(IID_IMF2DBuffer, 0x7dc9d5f9, 0x9ed9, 0x44ec, 0x9b, 0xbf, 0x06, 0x00, 0xbb, 0x58, 0x9f, 0xbb)
FAKE_GUID(MFT_FRIENDLY_NAME_Attribute, 0x314ffbae, 0x5b41, 0x4c95, 0x9c, 0x19, 0x4e, 0x7d, 0x58, 0x6f, 0xac, 0xe3)
FAKE_GUID(MFSampleExtension_CleanPoint, 0x9cdf01d8, 0xa0f0, 0x43ba, 0xb0, 0x77, 0xea, 0xa0, 0x6c, 0xbd, 0x72, 0x8a)
FAKE_GUID(IID_IAudioClient, 0x1cb9ad4c, 0xdbfa, 0x4c32, 0xb1, 0x78, 0xc2, 0xf5, 0x68, 0xa7, 0x03, 0xb2)
FAKE_GUID(IID_IAudioRenderClient, 0xf294acfc, 0x3146, 0x4483, 0xa7, 0xbf, 0xad, 0xdc, 0xa7, 0xc2, 0x60, 0xe2)
FAKE_GUID(IID_IAudioClock, 0xcd63314f, 0x3fba, 0x4a1b, 0x81, 0x2c, 0xef, 0x96, 0x35, 0x87, 0x28, 0xe7)
FAKE_GUID(CLSID_MMDeviceEnumerator, 0xbcde0395, 0xe52f, 0x467c, 0x8e, 0x3d, 0xc4, 0x57, 0x92, 0x91, 0x69, 0x2e)
FAKE_GUID(IID_IMMDeviceEnumerator, 0xa95664d2, 0x9614, 0x4f35, 0xa7, 0x46, 0xde, 0x8d, 0xb6, 0x36, 0x17, 0xe6)
FAKE_GUID(CODECAPI_AVLowLatencyMode, 0x9c27891a, 0xed7a, 0x40e1, 0x88, 0xe8, 0xb2, 0x27, 0x27, 0xa0, 0x24, 0xee)

FAKE_MEDIA_GUID(MFVideoFormat_H264, FAKE_FOURCC('H', '2', '6', '4'))
FAKE_MEDIA_GUID(MFVideoFormat_HEVC, FAKE_FOURCC('H', 'E', 'V', 'C'))
FAKE_MEDIA_GUID(MFVideoFormat_VP90, FAKE_FOURCC('V', 'P', '9', '0'))
FAKE_MEDIA_GUID(MFVideoFormat_VP80, FAKE_FOURCC('V', 'P', '8', '0'))
FAKE_MEDIA_GUID(MFVideoFormat_AV1, FAKE_FOURCC('A', 'V', '0', '1'))
FAKE_MEDIA_GUID(MFVideoFormat_NV12, FAKE_FOURCC('N', 'V', '1', '2'))
FAKE_MEDIA_GUID(MFVideoFormat_I420, FAKE_FOURCC('I', '4', '2', '0'))
FAKE_MEDIA_GUID(MFVideoFormat_IYUV, FAKE_FOURCC('I', 'Y', 'U', 'V'))
FAKE_MEDIA_GUID(MFVideoFormat_YV12, FAKE_FOURCC('Y', 'V', '1', '2'))
FAKE_MEDIA_GUID(MFVideoFormat_YUY2, FAKE_FOURCC('Y', 'U', 'Y', '2'))
FAKE_MEDIA_GUID(MFVideoFormat_P010, FAKE_FOURCC('P', '0', '1', '0'))
FAKE_MEDIA_GUID(MFAudioFormat_PCM, 0x0001)
FAKE_MEDIA_GUID(MFAudioFormat_Float, 0x0003)
FAKE_MEDIA_GUID(MFAudioFormat_MP3, 0x0055)
FAKE_MEDIA_GUID(MFAudioFormat_AAC, 0x1610)
FAKE_MEDIA_GUID(MFAudioFormat_FLAC, 0xF1AC)
FAKE_MEDIA_GUID(MFAudioFormat_Opus, 0x704F)

#define MF_VERSION 0x00020070
#define MFSTARTUP_LITE 0x1

enum {
    MFT_ENUM_FLAG_SYNCMFT = 0x1,
    MFT_ENUM_FLAG_ASYNCMFT = 0x2,
    MFT_ENUM_FLAG_HARDWARE = 0x4,
    MFT_ENUM_FLAG_LOCALMFT = 0x10,
    MFT_ENUM_FLAG_SORTANDFILTER = 0x40,
};

typedef enum _MFT_MESSAGE_TYPE {
    MFT_MESSAGE_COMMAND_FLUSH = 0x0,
    MFT_MESSAGE_COMMAND_DRAIN = 0x1,
    MFT_MESSAGE_NOTIFY_BEGIN_STREAMING = 0x10000000,
    MFT_MESSAGE_NOTIFY_START_OF_STREAM = 0x10000003,
} MFT_MESSAGE_TYPE;

enum {
    MFT_OUTPUT_STREAM_PROVIDES_SAMPLES = 0x100,
    MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES = 0x200,
};

enum {
    MFVideoInterlace_Progressive = 2,
    MFVideoInterlace_MixedInterlaceOrProgressive = 7,
};

enum {
    MFVideoTransferMatrix_BT709 = 1,
    MFVideoTransferMatrix_BT601 = 2,
    MFVideoTransferMatrix_BT2020_10 = 4,
    MFVideoTransferMatrix_BT2020_12 = 5,
};

enum {
    MFNominalRange_0_255 = 1,
    MFNominalRange_16_235 = 2,
};

#define MF_E_NOTACCEPTING ((HRESULT)0xc00d36b5)
#define MF_E_TRANSFORM_STREAM_CHANGE ((HRESULT)0xc00d6d61)
#define MF_E_TRANSFORM_NEED_MORE_INPUT ((HRESULT)0xc00d6d72)
#define MF_E_INVALIDMEDIATYPE ((HRESULT)0xc00d36b4)

typedef struct SIZE {
    LONG cx;
    LONG cy;
} SIZE;

typedef struct _MFOffset {
    WORD fract;
    short value;
} MFOffset;

typedef struct _MFVideoArea {
    MFOffset OffsetX;
    MFOffset OffsetY;
    SIZE Area;
} MFVideoArea;

typedef struct _MFT_REGISTER_TYPE_INFO {
    GUID guidMajorType;
    GUID guidSubtype;
} MFT_REGISTER_TYPE_INFO;

typedef struct _MFT_OUTPUT_STREAM_INFO {
    DWORD dwFlags;
    DWORD cbSize;
    DWORD cbAlignment;
} MFT_OUTPUT_STREAM_INFO;

typedef struct IMFActivate IMFActivate;
typedef struct IMFTransform IMFTransform;
typedef struct IMFSample IMFSample;
typedef struct IMFMediaType IMFMediaType;
typedef struct IMFMediaBuffer IMFMediaBuffer;
typedef struct IMF2DBuffer IMF2DBuffer;
typedef struct IMFCollection IMFCollection;
typedef struct IMFAttributes IMFAttributes;
typedef struct IMMDeviceEnumerator IMMDeviceEnumerator;
typedef struct IMMDevice IMMDevice;
typedef struct IAudioClient IAudioClient;
typedef struct IAudioRenderClient IAudioRenderClient;
typedef struct IAudioClock IAudioClock;

typedef struct _MFT_OUTPUT_DATA_BUFFER {
    DWORD dwStreamID;
    IMFSample *pSample;
    DWORD dwStatus;
    IMFCollection *pEvents;
} MFT_OUTPUT_DATA_BUFFER;

// ---- Media Foundation interfaces (the methods win32_media.c calls) ----

typedef struct IMFMediaTypeVtbl {
    ULONG (*Release)(IMFMediaType *This);
    HRESULT (*GetGUID)(IMFMediaType *This, REFGUID key, GUID *value);
    HRESULT (*GetUINT32)(IMFMediaType *This, REFGUID key, UINT32 *value);
    HRESULT (*GetUINT64)(IMFMediaType *This, REFGUID key, UINT64 *value);
    HRESULT (*GetBlob)(IMFMediaType *This, REFGUID key, UINT8 *buffer, UINT32 size, UINT32 *written);
    HRESULT (*SetGUID)(IMFMediaType *This, REFGUID key, REFGUID value);
    HRESULT (*SetUINT32)(IMFMediaType *This, REFGUID key, UINT32 value);
    HRESULT (*SetUINT64)(IMFMediaType *This, REFGUID key, UINT64 value);
    HRESULT (*SetBlob)(IMFMediaType *This, REFGUID key, const UINT8 *buffer, UINT32 size);
} IMFMediaTypeVtbl;
struct IMFMediaType {
    const IMFMediaTypeVtbl *lpVtbl;
};
#define IMFMediaType_Release(This) (This)->lpVtbl->Release(This)
#define IMFMediaType_GetGUID(This, key, value) (This)->lpVtbl->GetGUID(This, key, value)
#define IMFMediaType_GetUINT32(This, key, value) (This)->lpVtbl->GetUINT32(This, key, value)
#define IMFMediaType_GetUINT64(This, key, value) (This)->lpVtbl->GetUINT64(This, key, value)
#define IMFMediaType_GetBlob(This, key, buffer, size, written) (This)->lpVtbl->GetBlob(This, key, buffer, size, written)
#define IMFMediaType_SetGUID(This, key, value) (This)->lpVtbl->SetGUID(This, key, value)
#define IMFMediaType_SetUINT32(This, key, value) (This)->lpVtbl->SetUINT32(This, key, value)
#define IMFMediaType_SetUINT64(This, key, value) (This)->lpVtbl->SetUINT64(This, key, value)
#define IMFMediaType_SetBlob(This, key, buffer, size) (This)->lpVtbl->SetBlob(This, key, buffer, size)

typedef struct IMFMediaBufferVtbl {
    HRESULT (*QueryInterface)(IMFMediaBuffer *This, REFIID riid, void **object);
    ULONG (*Release)(IMFMediaBuffer *This);
    HRESULT (*Lock)(IMFMediaBuffer *This, BYTE **buffer, DWORD *maximum, DWORD *current);
    HRESULT (*Unlock)(IMFMediaBuffer *This);
    HRESULT (*GetCurrentLength)(IMFMediaBuffer *This, DWORD *length);
    HRESULT (*SetCurrentLength)(IMFMediaBuffer *This, DWORD length);
    HRESULT (*GetMaxLength)(IMFMediaBuffer *This, DWORD *length);
} IMFMediaBufferVtbl;
struct IMFMediaBuffer {
    const IMFMediaBufferVtbl *lpVtbl;
};
#define IMFMediaBuffer_QueryInterface(This, riid, object) (This)->lpVtbl->QueryInterface(This, riid, object)
#define IMFMediaBuffer_Release(This) (This)->lpVtbl->Release(This)
#define IMFMediaBuffer_Lock(This, buffer, maximum, current) (This)->lpVtbl->Lock(This, buffer, maximum, current)
#define IMFMediaBuffer_Unlock(This) (This)->lpVtbl->Unlock(This)
#define IMFMediaBuffer_GetCurrentLength(This, length) (This)->lpVtbl->GetCurrentLength(This, length)
#define IMFMediaBuffer_SetCurrentLength(This, length) (This)->lpVtbl->SetCurrentLength(This, length)
#define IMFMediaBuffer_GetMaxLength(This, length) (This)->lpVtbl->GetMaxLength(This, length)

typedef struct IMF2DBufferVtbl {
    ULONG (*Release)(IMF2DBuffer *This);
    HRESULT (*Lock2D)(IMF2DBuffer *This, BYTE **scanline0, LONG *pitch);
    HRESULT (*Unlock2D)(IMF2DBuffer *This);
} IMF2DBufferVtbl;
struct IMF2DBuffer {
    const IMF2DBufferVtbl *lpVtbl;
};
#define IMF2DBuffer_Release(This) (This)->lpVtbl->Release(This)
#define IMF2DBuffer_Lock2D(This, scanline0, pitch) (This)->lpVtbl->Lock2D(This, scanline0, pitch)
#define IMF2DBuffer_Unlock2D(This) (This)->lpVtbl->Unlock2D(This)

typedef struct IMFSampleVtbl {
    ULONG (*Release)(IMFSample *This);
    HRESULT (*SetUINT32)(IMFSample *This, REFGUID key, UINT32 value);
    HRESULT (*AddBuffer)(IMFSample *This, IMFMediaBuffer *buffer);
    HRESULT (*SetSampleTime)(IMFSample *This, LONGLONG time);
    HRESULT (*SetSampleDuration)(IMFSample *This, LONGLONG duration);
    HRESULT (*GetSampleTime)(IMFSample *This, LONGLONG *time);
    HRESULT (*GetSampleDuration)(IMFSample *This, LONGLONG *duration);
    HRESULT (*GetBufferByIndex)(IMFSample *This, DWORD index, IMFMediaBuffer **buffer);
    HRESULT (*ConvertToContiguousBuffer)(IMFSample *This, IMFMediaBuffer **buffer);
} IMFSampleVtbl;
struct IMFSample {
    const IMFSampleVtbl *lpVtbl;
};
#define IMFSample_Release(This) (This)->lpVtbl->Release(This)
#define IMFSample_SetUINT32(This, key, value) (This)->lpVtbl->SetUINT32(This, key, value)
#define IMFSample_AddBuffer(This, buffer) (This)->lpVtbl->AddBuffer(This, buffer)
#define IMFSample_SetSampleTime(This, time) (This)->lpVtbl->SetSampleTime(This, time)
#define IMFSample_SetSampleDuration(This, duration) (This)->lpVtbl->SetSampleDuration(This, duration)
#define IMFSample_GetSampleTime(This, time) (This)->lpVtbl->GetSampleTime(This, time)
#define IMFSample_GetSampleDuration(This, duration) (This)->lpVtbl->GetSampleDuration(This, duration)
#define IMFSample_GetBufferByIndex(This, index, buffer) (This)->lpVtbl->GetBufferByIndex(This, index, buffer)
#define IMFSample_ConvertToContiguousBuffer(This, buffer) (This)->lpVtbl->ConvertToContiguousBuffer(This, buffer)

typedef struct IMFCollectionVtbl {
    ULONG (*Release)(IMFCollection *This);
} IMFCollectionVtbl;
struct IMFCollection {
    const IMFCollectionVtbl *lpVtbl;
};
#define IMFCollection_Release(This) (This)->lpVtbl->Release(This)

typedef struct IMFAttributesVtbl {
    ULONG (*Release)(IMFAttributes *This);
    HRESULT (*SetUINT32)(IMFAttributes *This, REFGUID key, UINT32 value);
} IMFAttributesVtbl;
struct IMFAttributes {
    const IMFAttributesVtbl *lpVtbl;
};
#define IMFAttributes_Release(This) (This)->lpVtbl->Release(This)
#define IMFAttributes_SetUINT32(This, key, value) (This)->lpVtbl->SetUINT32(This, key, value)

typedef struct IMFTransformVtbl {
    ULONG (*Release)(IMFTransform *This);
    HRESULT (*GetAttributes)(IMFTransform *This, IMFAttributes **attributes);
    HRESULT (*GetOutputStreamInfo)(IMFTransform *This, DWORD stream, MFT_OUTPUT_STREAM_INFO *info);
    HRESULT (*GetOutputAvailableType)(IMFTransform *This, DWORD stream, DWORD index, IMFMediaType **type);
    HRESULT (*SetInputType)(IMFTransform *This, DWORD stream, IMFMediaType *type, DWORD flags);
    HRESULT (*SetOutputType)(IMFTransform *This, DWORD stream, IMFMediaType *type, DWORD flags);
    HRESULT (*GetOutputCurrentType)(IMFTransform *This, DWORD stream, IMFMediaType **type);
    HRESULT (*ProcessMessage)(IMFTransform *This, MFT_MESSAGE_TYPE message, ULONG_PTR parameter);
    HRESULT (*ProcessInput)(IMFTransform *This, DWORD stream, IMFSample *sample, DWORD flags);
    HRESULT (*ProcessOutput)(IMFTransform *This, DWORD flags, DWORD count, MFT_OUTPUT_DATA_BUFFER *buffers, DWORD *status);
} IMFTransformVtbl;
struct IMFTransform {
    const IMFTransformVtbl *lpVtbl;
};
#define IMFTransform_Release(This) (This)->lpVtbl->Release(This)
#define IMFTransform_GetAttributes(This, attributes) (This)->lpVtbl->GetAttributes(This, attributes)
#define IMFTransform_GetOutputStreamInfo(This, stream, info) (This)->lpVtbl->GetOutputStreamInfo(This, stream, info)
#define IMFTransform_GetOutputAvailableType(This, stream, index, type) (This)->lpVtbl->GetOutputAvailableType(This, stream, index, type)
#define IMFTransform_SetInputType(This, stream, type, flags) (This)->lpVtbl->SetInputType(This, stream, type, flags)
#define IMFTransform_SetOutputType(This, stream, type, flags) (This)->lpVtbl->SetOutputType(This, stream, type, flags)
#define IMFTransform_GetOutputCurrentType(This, stream, type) (This)->lpVtbl->GetOutputCurrentType(This, stream, type)
#define IMFTransform_ProcessMessage(This, message, parameter) (This)->lpVtbl->ProcessMessage(This, message, parameter)
#define IMFTransform_ProcessInput(This, stream, sample, flags) (This)->lpVtbl->ProcessInput(This, stream, sample, flags)
#define IMFTransform_ProcessOutput(This, flags, count, buffers, status) (This)->lpVtbl->ProcessOutput(This, flags, count, buffers, status)

typedef struct IMFActivateVtbl {
    ULONG (*Release)(IMFActivate *This);
    HRESULT (*ActivateObject)(IMFActivate *This, REFIID riid, void **object);
    HRESULT (*ShutdownObject)(IMFActivate *This);
    HRESULT (*GetAllocatedString)(IMFActivate *This, REFGUID key, LPWSTR *value, UINT32 *length);
} IMFActivateVtbl;
struct IMFActivate {
    const IMFActivateVtbl *lpVtbl;
};
#define IMFActivate_Release(This) (This)->lpVtbl->Release(This)
#define IMFActivate_ActivateObject(This, riid, object) (This)->lpVtbl->ActivateObject(This, riid, object)
#define IMFActivate_ShutdownObject(This) (This)->lpVtbl->ShutdownObject(This)
#define IMFActivate_GetAllocatedString(This, key, value, length) (This)->lpVtbl->GetAllocatedString(This, key, value, length)

// ---- WASAPI ----

#define WAVE_FORMAT_IEEE_FLOAT 0x0003
typedef struct tWAVEFORMATEX {
    WORD wFormatTag;
    WORD nChannels;
    DWORD nSamplesPerSec;
    DWORD nAvgBytesPerSec;
    WORD nBlockAlign;
    WORD wBitsPerSample;
    WORD cbSize;
} WAVEFORMATEX;

typedef enum _AUDCLNT_SHAREMODE { AUDCLNT_SHAREMODE_SHARED = 0, AUDCLNT_SHAREMODE_EXCLUSIVE = 1 } AUDCLNT_SHAREMODE;
#define AUDCLNT_STREAMFLAGS_EVENTCALLBACK 0x00040000
#define AUDCLNT_STREAMFLAGS_NOPERSIST 0x00080000
#define AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY 0x08000000
#define AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM 0x80000000
#define AUDCLNT_E_NOT_STOPPED ((HRESULT)0x88890005)
#define AUDCLNT_E_DEVICE_INVALIDATED ((HRESULT)0x88890004)
#define CLSCTX_ALL 0x17

typedef enum EDataFlow { eRender = 0, eCapture = 1 } EDataFlow;
typedef enum ERole { eConsole = 0, eMultimedia = 1 } ERole;
typedef struct PROPVARIANT PROPVARIANT;

typedef struct IMMDeviceEnumeratorVtbl {
    ULONG (*Release)(IMMDeviceEnumerator *This);
    HRESULT (*GetDefaultAudioEndpoint)(IMMDeviceEnumerator *This, EDataFlow flow, ERole role, IMMDevice **device);
} IMMDeviceEnumeratorVtbl;
struct IMMDeviceEnumerator {
    const IMMDeviceEnumeratorVtbl *lpVtbl;
};
#define IMMDeviceEnumerator_Release(This) (This)->lpVtbl->Release(This)
#define IMMDeviceEnumerator_GetDefaultAudioEndpoint(This, flow, role, device) (This)->lpVtbl->GetDefaultAudioEndpoint(This, flow, role, device)

typedef struct IMMDeviceVtbl {
    ULONG (*Release)(IMMDevice *This);
    HRESULT (*Activate)(IMMDevice *This, REFIID iid, DWORD context, PROPVARIANT *parameters, void **object);
} IMMDeviceVtbl;
struct IMMDevice {
    const IMMDeviceVtbl *lpVtbl;
};
#define IMMDevice_Release(This) (This)->lpVtbl->Release(This)
#define IMMDevice_Activate(This, iid, context, parameters, object) (This)->lpVtbl->Activate(This, iid, context, parameters, object)

typedef struct IAudioClientVtbl {
    ULONG (*Release)(IAudioClient *This);
    HRESULT (*Initialize)(IAudioClient *This, AUDCLNT_SHAREMODE mode, DWORD flags, REFERENCE_TIME duration, REFERENCE_TIME periodicity,
                          const WAVEFORMATEX *format, LPCGUID session);
    HRESULT (*GetBufferSize)(IAudioClient *This, UINT32 *frames);
    HRESULT (*GetCurrentPadding)(IAudioClient *This, UINT32 *frames);
    HRESULT (*GetDevicePeriod)(IAudioClient *This, REFERENCE_TIME *period, REFERENCE_TIME *minimum);
    HRESULT (*Start)(IAudioClient *This);
    HRESULT (*Stop)(IAudioClient *This);
    HRESULT (*Reset)(IAudioClient *This);
    HRESULT (*SetEventHandle)(IAudioClient *This, HANDLE event);
    HRESULT (*GetService)(IAudioClient *This, REFIID riid, void **service);
} IAudioClientVtbl;
struct IAudioClient {
    const IAudioClientVtbl *lpVtbl;
};
#define IAudioClient_Release(This) (This)->lpVtbl->Release(This)
#define IAudioClient_Initialize(This, mode, flags, duration, periodicity, format, session) \
    (This)->lpVtbl->Initialize(This, mode, flags, duration, periodicity, format, session)
#define IAudioClient_GetBufferSize(This, frames) (This)->lpVtbl->GetBufferSize(This, frames)
#define IAudioClient_GetCurrentPadding(This, frames) (This)->lpVtbl->GetCurrentPadding(This, frames)
#define IAudioClient_GetDevicePeriod(This, period, minimum) (This)->lpVtbl->GetDevicePeriod(This, period, minimum)
#define IAudioClient_Start(This) (This)->lpVtbl->Start(This)
#define IAudioClient_Stop(This) (This)->lpVtbl->Stop(This)
#define IAudioClient_Reset(This) (This)->lpVtbl->Reset(This)
#define IAudioClient_SetEventHandle(This, event) (This)->lpVtbl->SetEventHandle(This, event)
#define IAudioClient_GetService(This, riid, service) (This)->lpVtbl->GetService(This, riid, service)

typedef struct IAudioRenderClientVtbl {
    ULONG (*Release)(IAudioRenderClient *This);
    HRESULT (*GetBuffer)(IAudioRenderClient *This, UINT32 frames, BYTE **data);
    HRESULT (*ReleaseBuffer)(IAudioRenderClient *This, UINT32 frames, DWORD flags);
} IAudioRenderClientVtbl;
struct IAudioRenderClient {
    const IAudioRenderClientVtbl *lpVtbl;
};
#define IAudioRenderClient_Release(This) (This)->lpVtbl->Release(This)
#define IAudioRenderClient_GetBuffer(This, frames, data) (This)->lpVtbl->GetBuffer(This, frames, data)
#define IAudioRenderClient_ReleaseBuffer(This, frames, flags) (This)->lpVtbl->ReleaseBuffer(This, frames, flags)

typedef struct IAudioClockVtbl {
    ULONG (*Release)(IAudioClock *This);
    HRESULT (*GetFrequency)(IAudioClock *This, UINT64 *frequency);
    HRESULT (*GetPosition)(IAudioClock *This, UINT64 *position, UINT64 *counter);
} IAudioClockVtbl;
struct IAudioClock {
    const IAudioClockVtbl *lpVtbl;
};
#define IAudioClock_Release(This) (This)->lpVtbl->Release(This)
#define IAudioClock_GetFrequency(This, frequency) (This)->lpVtbl->GetFrequency(This, frequency)
#define IAudioClock_GetPosition(This, position, counter) (This)->lpVtbl->GetPosition(This, position, counter)

#endif
