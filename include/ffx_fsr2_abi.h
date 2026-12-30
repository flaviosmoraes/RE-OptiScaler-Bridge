#pragma once

#include <cstddef>
#include <cstdint>

// Binary-compatible subset of AMD FidelityFX FSR 2.1.2 C ABI matching
// standard unmodified OptiScaler's `inputs/FSR2_Dx12.cpp` (Fsr212 namespace).

namespace ffx_abi
{
using FfxErrorCode = int32_t;

constexpr FfxErrorCode FFX_OK = 0;
constexpr FfxErrorCode FFX_ERROR_INVALID_POINTER = static_cast<FfxErrorCode>(0x80000000u);
constexpr FfxErrorCode FFX_ERROR_INVALID_ARGUMENT = static_cast<FfxErrorCode>(0x80000001u);
constexpr FfxErrorCode FFX_ERROR_BACKEND_API_ERROR = static_cast<FfxErrorCode>(0x80000008u);

constexpr size_t FFX_FSR2_CONTEXT_SIZE = 16536;

enum FfxFsr2QualityMode : int32_t
{
    FFX_FSR2_QUALITY_MODE_QUALITY = 1,
    FFX_FSR2_QUALITY_MODE_BALANCED = 2,
    FFX_FSR2_QUALITY_MODE_PERFORMANCE = 3,
    FFX_FSR2_QUALITY_MODE_ULTRA_PERFORMANCE = 4,
};

enum FfxFsr2InitializationFlagBits : uint32_t
{
    FFX_FSR2_ENABLE_HIGH_DYNAMIC_RANGE = (1u << 0),
    FFX_FSR2_ENABLE_DISPLAY_RESOLUTION_MOTION_VECTORS = (1u << 1),
    FFX_FSR2_ENABLE_MOTION_VECTORS_JITTER_CANCELLATION = (1u << 2),
    FFX_FSR2_ENABLE_DEPTH_INVERTED = (1u << 3),
    FFX_FSR2_ENABLE_DEPTH_INFINITE = (1u << 4),
    FFX_FSR2_ENABLE_AUTO_EXPOSURE = (1u << 5),
    FFX_FSR2_ENABLE_DYNAMIC_RESOLUTION = (1u << 6),
    FFX_FSR2_ENABLE_TEXTURE1D_USAGE = (1u << 7),
};

enum FfxSurfaceFormat : int32_t
{
    FFX_SURFACE_FORMAT_UNKNOWN = 0,
    FFX_SURFACE_FORMAT_R32G32B32A32_TYPELESS = 1,
    FFX_SURFACE_FORMAT_R32G32B32A32_FLOAT = 2,
    FFX_SURFACE_FORMAT_R16G16B16A16_FLOAT = 3,
    FFX_SURFACE_FORMAT_R16G16B16A16_UNORM = 4,
    FFX_SURFACE_FORMAT_R32G32_FLOAT = 5,
    FFX_SURFACE_FORMAT_R32_UINT = 6,
    FFX_SURFACE_FORMAT_R8G8B8A8_TYPELESS = 7,
    FFX_SURFACE_FORMAT_R8G8B8A8_UNORM = 8,
    FFX_SURFACE_FORMAT_R11G11B10_FLOAT = 9,
    FFX_SURFACE_FORMAT_R16G16_FLOAT = 10,
    FFX_SURFACE_FORMAT_R16G16_UINT = 11,
    FFX_SURFACE_FORMAT_R16_FLOAT = 12,
    FFX_SURFACE_FORMAT_R16_UINT = 13,
    FFX_SURFACE_FORMAT_R16_UNORM = 14,
    FFX_SURFACE_FORMAT_R16_SNORM = 15,
    FFX_SURFACE_FORMAT_R8_UNORM = 16,
    FFX_SURFACE_FORMAT_R8G8_UNORM = 17,
    FFX_SURFACE_FORMAT_R32_FLOAT = 18,
};

enum FfxResourceStates : int32_t
{
    FFX_RESOURCE_STATE_UNORDERED_ACCESS = (1 << 0),
    FFX_RESOURCE_STATE_COMPUTE_READ = (1 << 1),
    FFX_RESOURCE_STATE_COPY_SRC = (1 << 2),
    FFX_RESOURCE_STATE_COPY_DEST = (1 << 3),
    FFX_RESOURCE_STATE_GENERIC_READ = (FFX_RESOURCE_STATE_COPY_SRC | FFX_RESOURCE_STATE_COMPUTE_READ),
};

enum FfxResourceFlags : int32_t
{
    FFX_RESOURCE_FLAGS_NONE = 0,
    FFX_RESOURCE_FLAGS_ALIASABLE = (1 << 0),
};

enum FfxResourceType : int32_t
{
    FFX_RESOURCE_TYPE_BUFFER = 0,
    FFX_RESOURCE_TYPE_TEXTURE1D = 1,
    FFX_RESOURCE_TYPE_TEXTURE2D = 2,
    FFX_RESOURCE_TYPE_TEXTURE3D = 3,
};

using FfxDevice = void*;
using FfxCommandList = void*;

struct FfxDimensions2D
{
    uint32_t width;
    uint32_t height;
};

struct FfxFloatCoords2D
{
    float x;
    float y;
};

struct FfxResourceDescription
{
    FfxResourceType type;
    FfxSurfaceFormat format;
    uint32_t width;
    uint32_t height;
    uint32_t depth;
    uint32_t mipCount;
    FfxResourceFlags flags;
};

struct FfxResource
{
    void* resource;
    wchar_t name[64];
    FfxResourceDescription description;
    FfxResourceStates state;
    bool isDepth;
    uint64_t descriptorData;
};

struct FfxFsr2Interface212
{
    void* fpCreateBackendContext;
    void* fpGetDeviceCapabilities;
    void* fpDestroyBackendContext;
    void* fpCreateResource;
    void* fpRegisterResource;
    void* fpUnregisterResources;
    void* fpGetResourceDescription;
    void* fpDestroyResource;
    void* fpCreatePipeline;
    void* fpDestroyPipeline;
    void* fpScheduleGpuJob;
    void* fpExecuteGpuJobs;
    void* scratchBuffer;
    size_t scratchBufferSize;
};

struct FfxFsr2ContextDescription
{
    uint32_t flags;
    FfxDimensions2D maxRenderSize;
    FfxDimensions2D displaySize;
    FfxFsr2Interface212 callbacks;
    FfxDevice device;
};

struct FfxFsr2DispatchDescription
{
    FfxCommandList commandList;
    FfxResource color;
    FfxResource depth;
    FfxResource motionVectors;
    FfxResource exposure;
    FfxResource reactive;
    FfxResource transparencyAndComposition;
    FfxResource output;
    FfxFloatCoords2D jitterOffset;
    FfxFloatCoords2D motionVectorScale;
    FfxDimensions2D renderSize;
    bool enableSharpening;
    float sharpness;
    float frameTimeDelta;
    float preExposure;
    bool reset;
    float cameraNear;
    float cameraFar;
    float cameraFovAngleVertical;
};

struct FfxFsr2Context
{
    uint32_t data[FFX_FSR2_CONTEXT_SIZE];
};

// Static ABI checks for x64 MSVC
static_assert(sizeof(FfxResourceDescription) == 28);
static_assert(offsetof(FfxResource, resource) == 0);
static_assert(offsetof(FfxResource, name) == 8);
static_assert(offsetof(FfxResource, description) == 136);
static_assert(offsetof(FfxResource, state) == 164);
static_assert(offsetof(FfxResource, isDepth) == 168);
static_assert(offsetof(FfxResource, descriptorData) == 176);
static_assert(sizeof(FfxResource) == 184);

static_assert(sizeof(FfxFsr2Interface212) == 14 * sizeof(void*));
static_assert(offsetof(FfxFsr2ContextDescription, flags) == 0);
static_assert(offsetof(FfxFsr2ContextDescription, maxRenderSize) == 4);
static_assert(offsetof(FfxFsr2ContextDescription, displaySize) == 12);
static_assert(offsetof(FfxFsr2ContextDescription, callbacks) == 24);
static_assert(offsetof(FfxFsr2ContextDescription, device) == 24 + 14 * sizeof(void*));

static_assert(offsetof(FfxFsr2DispatchDescription, commandList) == 0);
static_assert(offsetof(FfxFsr2DispatchDescription, color) == 8);
static_assert(offsetof(FfxFsr2DispatchDescription, output) == 8 + 6 * sizeof(FfxResource));
static_assert(offsetof(FfxFsr2DispatchDescription, jitterOffset) == 8 + 7 * sizeof(FfxResource));
static_assert(offsetof(FfxFsr2DispatchDescription, motionVectorScale) == 16 + 7 * sizeof(FfxResource));
static_assert(offsetof(FfxFsr2DispatchDescription, renderSize) == 24 + 7 * sizeof(FfxResource));
} // namespace ffx_abi
