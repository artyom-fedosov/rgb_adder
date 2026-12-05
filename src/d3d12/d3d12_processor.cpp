// Direct3D 12 backend (Windows).
//
// D3D12 is explicit like Vulkan: you manage command memory, descriptors,
// resource states (barriers) and CPU/GPU synchronization (fences) yourself.
// The steps map almost one to one onto src/vulkan/vulkan_processor.cpp:
//
//   Vulkan                                   Direct3D 12
//   VkInstance + validation layer            DXGI factory + D3D12 debug layer
//   VkPhysicalDevice                         IDXGIAdapter1 (one GPU)
//   VkDevice                                 ID3D12Device
//   VkQueue                                  ID3D12CommandQueue (type COMPUTE)
//   VkCommandPool + VkCommandBuffer          ID3D12CommandAllocator + ID3D12GraphicsCommandList
//   VkDescriptorSetLayout + VkPipelineLayout ID3D12RootSignature
//   push constants                           root constants (SetComputeRoot32BitConstants)
//   VkPipeline                               ID3D12PipelineState
//   VkDescriptorPool + VkDescriptorSet       ID3D12DescriptorHeap (shader-visible) + a table
//   VkImage + VkDeviceMemory                 ID3D12Resource (committed resource) in a heap type:
//     DEVICE_LOCAL / HOST_VISIBLE              DEFAULT / UPLOAD / READBACK
//   VkImageView                              SRV / UAV descriptor
//   image layout + pipeline barrier          resource state + ResourceBarrier (transition)
//   VkFence                                  ID3D12Fence + a Windows event
//   timestamp query pool                     ID3D12QueryHeap + ResolveQueryData
//
// COM objects are held in ComPtr, which calls Release() automatically.

#ifndef NOMINMAX
#define NOMINMAX  // stop <windows.h> from defining min/max macros
#endif
#include <windows.h>
#include <d3d12.h>
#include <d3dcompiler.h>
#include <dxgi1_4.h>
#include <wrl/client.h>

#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>

#include "../image_processor.h"
#include "add_rgb_hlsl.h"  // generated: HLSL shader source (shaders/add_rgb.hlsl)

using Microsoft::WRL::ComPtr;

namespace {

constexpr UINT kThreadgroupSize = 16;  // must match [numthreads(16, 16, 1)] in the shader
constexpr DXGI_FORMAT kFormat = DXGI_FORMAT_R8G8B8A8_UINT;  // integers 0..255 in the shader

#ifdef NDEBUG
constexpr bool kEnableDebugLayer = false;
#else
constexpr bool kEnableDebugLayer = true;
#endif

// Every D3D call returns an HRESULT; turn failures into exceptions.
void check(HRESULT hr, const char* what) {
    if (FAILED(hr)) {
        char buf[256];
        std::snprintf(buf, sizeof(buf), "%s failed: HRESULT 0x%08lX", what,
                      static_cast<unsigned long>(hr));
        throw std::runtime_error(buf);
    }
}
#define HR_CHECK(call) check((call), #call)

std::string toUtf8(const wchar_t* text) {
    int n = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1) return {};
    std::string out(size_t(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text, -1, out.data(), n, nullptr, nullptr);
    out.resize(size_t(n) - 1);  // drop the terminating zero
    return out;
}

// A committed resource = a resource plus its own memory allocation, like a
// VkImage/VkBuffer with a dedicated VkDeviceMemory. The heap type chooses the
// kind of memory:
//   DEFAULT  - GPU memory, fastest for the GPU, CPU can't touch it
//   UPLOAD   - CPU writes, GPU reads (like HOST_VISIBLE for uploads)
//   READBACK - GPU writes, CPU reads (like HOST_VISIBLE | HOST_CACHED)
ComPtr<ID3D12Resource> createCommitted(ID3D12Device* device, D3D12_HEAP_TYPE heapType,
                                       const D3D12_RESOURCE_DESC& desc,
                                       D3D12_RESOURCE_STATES initialState) {
    D3D12_HEAP_PROPERTIES heap{};
    heap.Type = heapType;
    ComPtr<ID3D12Resource> resource;
    HR_CHECK(device->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE, &desc, initialState,
                                             nullptr, IID_PPV_ARGS(&resource)));
    return resource;
}

D3D12_RESOURCE_DESC bufferDesc(UINT64 size) {
    D3D12_RESOURCE_DESC d{};
    d.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    d.Width = size;
    d.Height = 1;
    d.DepthOrArraySize = 1;
    d.MipLevels = 1;
    d.Format = DXGI_FORMAT_UNKNOWN;
    d.SampleDesc.Count = 1;
    d.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;  // buffers are always row-major
    return d;
}

// A transition barrier: the D3D12 version of a Vulkan image layout
// transition + pipeline barrier. Everything that used the resource in the
// `before` state finishes before anything uses it in the `after` state.
void transition(ID3D12GraphicsCommandList* list, ID3D12Resource* resource,
                D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition.pResource = resource;
    b.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    b.Transition.StateBefore = before;
    b.Transition.StateAfter = after;
    list->ResourceBarrier(1, &b);
}

// WARP can show up as a normal adapter called "Microsoft Basic Render Driver"
// (e.g. on machines or VMs without a GPU driver), without the SOFTWARE flag.
// Its IDs are fixed: vendor 0x1414 (Microsoft), device 0x8C.
bool isSoftwareAdapter(const DXGI_ADAPTER_DESC1& desc) {
    return (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) ||
           (desc.VendorId == 0x1414 && desc.DeviceId == 0x8C);
}

class D3D12ImageProcessor final : public ImageProcessor {
public:
    D3D12ImageProcessor() {
        createDevice();
        createCommandObjects();
        createPipeline();
    }

    ~D3D12ImageProcessor() override {
        // The GPU must be done with everything before the ComPtrs release it.
        if (queue_ && fence_) {
            try { waitForGpu(); } catch (...) {}
        }
        if (fenceEvent_) CloseHandle(fenceEvent_);
    }

    std::string apiName() const override { return "Direct3D 12"; }
    std::string deviceName() const override { return deviceName_; }
    bool runsOnCpu() const override { return usingWarp_; }

    void setImage(const uint8_t* rgba, uint32_t width, uint32_t height) override {
        if (width == 0 || height == 0 || width > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION ||
            height > D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION)
            throw std::runtime_error("Image size " + std::to_string(width) + "x" +
                                     std::to_string(height) + " is not supported (max " +
                                     std::to_string(D3D12_REQ_TEXTURE2D_U_OR_V_DIMENSION) +
                                     " per side)");
        waitForGpu();  // the old resources may still be in use
        width_ = width;
        height_ = height;

        // --- The two textures, in GPU memory (DEFAULT heap).
        D3D12_RESOURCE_DESC tex{};
        tex.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        tex.Width = width;
        tex.Height = height;
        tex.DepthOrArraySize = 1;
        tex.MipLevels = 1;
        tex.Format = kFormat;
        tex.SampleDesc.Count = 1;
        tex.Layout = D3D12_TEXTURE_LAYOUT_UNKNOWN;  // driver's own (tiled) layout
        // src: first a copy destination, then read by the shader.
        src_ = createCommitted(device_.Get(), D3D12_HEAP_TYPE_DEFAULT, tex,
                               D3D12_RESOURCE_STATE_COPY_DEST);
        // dst: written by the shader through a UAV, so it needs this flag.
        tex.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        dst_ = createCommitted(device_.Get(), D3D12_HEAP_TYPE_DEFAULT, tex,
                               D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

        // --- Copy layout. Copies between buffers and textures need each row
        // to start at a multiple of 256 bytes (D3D12_TEXTURE_DATA_PITCH_ALIGNMENT),
        // so a row in the buffer may be longer than width * 4. The device
        // computes the exact layout ("footprint") for us.
        // Note: only the rows *between* rows are padded; the last row is not,
        // so totalBytes = RowPitch * (height - 1) + width * 4 (plus Offset).
        UINT64 totalBytes = 0;
        device_->GetCopyableFootprints(&tex, 0, 1, 0, &footprint_, nullptr, nullptr, &totalBytes);
        bufferBytes_ = SIZE_T(totalBytes);
        const size_t rowBytes = size_t(width) * 4;

        // --- Upload buffer (UPLOAD heap): CPU writes the pixels, row by row.
        ComPtr<ID3D12Resource> upload = createCommitted(
            device_.Get(), D3D12_HEAP_TYPE_UPLOAD, bufferDesc(totalBytes),
            D3D12_RESOURCE_STATE_GENERIC_READ);  // the required state for UPLOAD heaps
        uint8_t* mapped = nullptr;
        HR_CHECK(upload->Map(0, nullptr, reinterpret_cast<void**>(&mapped)));
        for (uint32_t y = 0; y < height; ++y)
            std::memcpy(mapped + footprint_.Offset + size_t(y) * footprint_.Footprint.RowPitch,
                        rgba + y * rowBytes, rowBytes);
        upload->Unmap(0, nullptr);

        // --- Readback buffer (READBACK heap): GPU writes results, CPU reads them.
        readback_ = createCommitted(device_.Get(), D3D12_HEAP_TYPE_READBACK,
                                    bufferDesc(totalBytes), D3D12_RESOURCE_STATE_COPY_DEST);

        // --- Descriptors: an SRV for src (t0) and a UAV for dst (u0), next to
        // each other in the shader-visible heap, as the root signature's
        // descriptor table expects.
        D3D12_CPU_DESCRIPTOR_HANDLE cpu = descriptorHeap_->GetCPUDescriptorHandleForHeapStart();
        D3D12_SHADER_RESOURCE_VIEW_DESC srv{};
        srv.Format = kFormat;
        srv.ViewDimension = D3D12_SRV_DIMENSION_TEXTURE2D;
        srv.Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
        srv.Texture2D.MipLevels = 1;
        device_->CreateShaderResourceView(src_.Get(), &srv, cpu);
        cpu.ptr += descriptorSize_;
        D3D12_UNORDERED_ACCESS_VIEW_DESC uav{};
        uav.Format = kFormat;
        uav.ViewDimension = D3D12_UAV_DIMENSION_TEXTURE2D;
        device_->CreateUnorderedAccessView(dst_.Get(), nullptr, &uav, cpu);

        // --- Record and run the upload: buffer -> src, then make src readable.
        beginCommands();
        D3D12_TEXTURE_COPY_LOCATION to{};
        to.pResource = src_.Get();
        to.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        to.SubresourceIndex = 0;
        D3D12_TEXTURE_COPY_LOCATION from{};
        from.pResource = upload.Get();
        from.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        from.PlacedFootprint = footprint_;
        list_->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
        transition(list_.Get(), src_.Get(), D3D12_RESOURCE_STATE_COPY_DEST,
                   D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
        submitAndWait();  // `upload` must live until the copy has finished
    }

    double apply(int addR, int addG, int addB, uint8_t* outRgba) override {
        if (!src_) throw std::runtime_error("No image loaded");

        beginCommands();
        // Bind root signature, descriptor heap, and the root arguments:
        //   parameter 0 = the 4 root constants (b0), parameter 1 = the table (t0, u0).
        list_->SetComputeRootSignature(rootSignature_.Get());
        ID3D12DescriptorHeap* heaps[] = {descriptorHeap_.Get()};
        list_->SetDescriptorHeaps(1, heaps);
        const INT32 offset[4] = {addR, addG, addB, 0};
        list_->SetComputeRoot32BitConstants(0, 4, offset, 0);
        list_->SetComputeRootDescriptorTable(1, descriptorHeap_->GetGPUDescriptorHandleForHeapStart());

        list_->EndQuery(queryHeap_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0);
        list_->Dispatch((width_ + kThreadgroupSize - 1) / kThreadgroupSize,
                        (height_ + kThreadgroupSize - 1) / kThreadgroupSize, 1);
        list_->EndQuery(queryHeap_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 1);

        // dst: shader writes must finish before the copy reads it.
        transition(list_.Get(), dst_.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
                   D3D12_RESOURCE_STATE_COPY_SOURCE);
        D3D12_TEXTURE_COPY_LOCATION to{};
        to.pResource = readback_.Get();
        to.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        to.PlacedFootprint = footprint_;
        D3D12_TEXTURE_COPY_LOCATION from{};
        from.pResource = dst_.Get();
        from.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        from.SubresourceIndex = 0;
        list_->CopyTextureRegion(&to, 0, 0, 0, &from, nullptr);
        // Back to UNORDERED_ACCESS, ready for the next apply().
        transition(list_.Get(), dst_.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE,
                   D3D12_RESOURCE_STATE_UNORDERED_ACCESS);

        // Copy the two timestamps into a CPU-readable buffer.
        list_->ResolveQueryData(queryHeap_.Get(), D3D12_QUERY_TYPE_TIMESTAMP, 0, 2,
                                timestampBuffer_.Get(), 0);
        submitAndWait();

        // Read the result, skipping the row padding.
        // The range must stay inside the buffer (its last row has no padding).
        const D3D12_RANGE readRange{0, bufferBytes_};
        const D3D12_RANGE noWrite{0, 0};  // tells D3D the CPU wrote nothing
        uint8_t* mapped = nullptr;
        HR_CHECK(readback_->Map(0, &readRange, reinterpret_cast<void**>(&mapped)));
        const size_t rowBytes = size_t(width_) * 4;
        for (uint32_t y = 0; y < height_; ++y)
            std::memcpy(outRgba + y * rowBytes,
                        mapped + footprint_.Offset + size_t(y) * footprint_.Footprint.RowPitch,
                        rowBytes);
        readback_->Unmap(0, &noWrite);

        return readGpuTimeMs();
    }

private:
    void createDevice() {
        // The debug layer is D3D12's validation layer. It must be enabled
        // before the device is created, and is only present if the Windows
        // "Graphics Tools" optional feature is installed.
        UINT factoryFlags = 0;
        if (kEnableDebugLayer) {
            ComPtr<ID3D12Debug> debug;
            if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug)))) {
                debug->EnableDebugLayer();
                factoryFlags |= DXGI_CREATE_FACTORY_DEBUG;
            } else {
                std::fprintf(stderr, "D3D12 debug layer not available, continuing without it\n");
            }
        }

        // DXGI lists the adapters (GPUs), like vkEnumeratePhysicalDevices.
        ComPtr<IDXGIFactory4> factory;
        HR_CHECK(CreateDXGIFactory2(factoryFlags, IID_PPV_ARGS(&factory)));

        ComPtr<IDXGIAdapter1> adapter;
        for (UINT i = 0; factory->EnumAdapters1(i, &adapter) != DXGI_ERROR_NOT_FOUND; ++i) {
            DXGI_ADAPTER_DESC1 desc{};
            adapter->GetDesc1(&desc);
            if (isSoftwareAdapter(desc)) continue;  // try real GPUs first
            if (SUCCEEDED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0,
                                            IID_PPV_ARGS(&device_)))) {
                deviceName_ = toUtf8(desc.Description);
                break;
            }
        }
        if (!device_) {
            // WARP = Microsoft's CPU implementation of D3D12 (like llvmpipe).
            HR_CHECK(factory->EnumWarpAdapter(IID_PPV_ARGS(&adapter)));
            HR_CHECK(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_11_0,
                                       IID_PPV_ARGS(&device_)));
            DXGI_ADAPTER_DESC1 desc{};
            adapter->GetDesc1(&desc);
            deviceName_ = toUtf8(desc.Description);
            usingWarp_ = true;
        }

        // With the debug layer on, its messages are stored in an info queue;
        // printDebugMessages() shows them after each submission.
        if (kEnableDebugLayer) device_.As(&infoQueue_);
    }

    void createCommandObjects() {
        // A compute queue: runs compute and copy work.
        D3D12_COMMAND_QUEUE_DESC qd{};
        qd.Type = D3D12_COMMAND_LIST_TYPE_COMPUTE;
        HR_CHECK(device_->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue_)));

        // The allocator owns the memory of recorded commands (like a
        // VkCommandPool); the command list records into it.
        HR_CHECK(device_->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_COMPUTE,
                                                 IID_PPV_ARGS(&allocator_)));
        HR_CHECK(device_->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_COMPUTE, allocator_.Get(),
                                            nullptr, IID_PPV_ARGS(&list_)));
        HR_CHECK(list_->Close());  // lists are created open; beginCommands() reopens it

        // The fence is a GPU-side counter. The GPU sets it to a value when it
        // reaches a Signal(); the CPU waits for that value with an event.
        HR_CHECK(device_->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence_)));
        fenceEvent_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!fenceEvent_) throw std::runtime_error("CreateEvent failed");

        // Two GPU timestamps, plus a READBACK buffer to copy them into.
        D3D12_QUERY_HEAP_DESC qh{};
        qh.Type = D3D12_QUERY_HEAP_TYPE_TIMESTAMP;
        qh.Count = 2;
        HR_CHECK(device_->CreateQueryHeap(&qh, IID_PPV_ARGS(&queryHeap_)));
        timestampBuffer_ = createCommitted(device_.Get(), D3D12_HEAP_TYPE_READBACK,
                                           bufferDesc(2 * sizeof(UINT64)),
                                           D3D12_RESOURCE_STATE_COPY_DEST);
    }

    void createPipeline() {
        // Root signature = what the shader expects, and how it's passed
        // (Vulkan: descriptor set layout + pipeline layout in one):
        //   parameter 0: 4 32-bit root constants at register b0 (the `offset`)
        //   parameter 1: a descriptor table with t0 (src SRV) and u0 (dst UAV)
        D3D12_DESCRIPTOR_RANGE ranges[2]{};
        ranges[0].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        ranges[0].NumDescriptors = 1;
        ranges[0].BaseShaderRegister = 0;  // t0
        ranges[0].OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;
        ranges[1].RangeType = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
        ranges[1].NumDescriptors = 1;
        ranges[1].BaseShaderRegister = 0;  // u0
        ranges[1].OffsetInDescriptorsFromTableStart = D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND;

        D3D12_ROOT_PARAMETER params[2]{};
        params[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
        params[0].Constants.ShaderRegister = 0;  // b0
        params[0].Constants.Num32BitValues = 4;
        params[0].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
        params[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
        params[1].DescriptorTable.NumDescriptorRanges = 2;
        params[1].DescriptorTable.pDescriptorRanges = ranges;
        params[1].ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;

        D3D12_ROOT_SIGNATURE_DESC rsDesc{};
        rsDesc.NumParameters = 2;
        rsDesc.pParameters = params;
        ComPtr<ID3DBlob> serialized, errors;
        HRESULT hr = D3D12SerializeRootSignature(&rsDesc, D3D_ROOT_SIGNATURE_VERSION_1,
                                                 &serialized, &errors);
        if (FAILED(hr))
            throw std::runtime_error(
                "Root signature: " +
                (errors ? std::string(static_cast<const char*>(errors->GetBufferPointer()),
                                      errors->GetBufferSize())
                        : std::string("serialization failed")));
        HR_CHECK(device_->CreateRootSignature(0, serialized->GetBufferPointer(),
                                              serialized->GetBufferSize(),
                                              IID_PPV_ARGS(&rootSignature_)));

        // Compile HLSL at run time with the D3DCompiler DLL that ships with
        // Windows (shader model 5.1). Apps often precompile with dxc.exe.
        UINT flags = D3DCOMPILE_ENABLE_STRICTNESS;
        if (kEnableDebugLayer) flags |= D3DCOMPILE_DEBUG | D3DCOMPILE_SKIP_OPTIMIZATION;
        ComPtr<ID3DBlob> bytecode;
        errors.Reset();
        hr = D3DCompile(add_rgb_hlsl, add_rgb_hlsl_size, "add_rgb.hlsl", nullptr, nullptr,
                        "main", "cs_5_1", flags, 0, &bytecode, &errors);
        if (FAILED(hr)) {
            std::string msg = "HLSL compile failed";
            if (errors)
                msg += ":\n" + std::string(static_cast<const char*>(errors->GetBufferPointer()),
                                           errors->GetBufferSize());
            throw std::runtime_error(msg);
        }

        // Pipeline state object = root signature + compiled shader.
        D3D12_COMPUTE_PIPELINE_STATE_DESC pso{};
        pso.pRootSignature = rootSignature_.Get();
        pso.CS = {bytecode->GetBufferPointer(), bytecode->GetBufferSize()};
        HR_CHECK(device_->CreateComputePipelineState(&pso, IID_PPV_ARGS(&pipeline_)));

        // A shader-visible descriptor heap with room for the SRV and the UAV.
        D3D12_DESCRIPTOR_HEAP_DESC hd{};
        hd.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
        hd.NumDescriptors = 2;
        hd.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
        HR_CHECK(device_->CreateDescriptorHeap(&hd, IID_PPV_ARGS(&descriptorHeap_)));
        descriptorSize_ =
            device_->GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    }

    // Start recording. The previous submission has finished (we always wait),
    // so the allocator's memory can be reused.
    void beginCommands() {
        HR_CHECK(allocator_->Reset());
        HR_CHECK(list_->Reset(allocator_.Get(), pipeline_.Get()));
    }

    void submitAndWait() {
        HR_CHECK(list_->Close());
        ID3D12CommandList* lists[] = {list_.Get()};
        queue_->ExecuteCommandLists(1, lists);
        waitForGpu();
        printDebugMessages();
        // If the GPU hit a fatal error (bad command, driver reset...), the
        // device is "removed" and every later call would fail.
        check(device_->GetDeviceRemovedReason(), "GPU work (device removed)");
    }

    void waitForGpu() {
        const UINT64 value = ++fenceValue_;
        HR_CHECK(queue_->Signal(fence_.Get(), value));  // GPU sets the fence when it gets here
        if (fence_->GetCompletedValue() < value) {
            HR_CHECK(fence_->SetEventOnCompletion(value, fenceEvent_));
            WaitForSingleObject(fenceEvent_, INFINITE);
        }
    }

    void printDebugMessages() {
        if (!infoQueue_) return;
        const UINT64 count = infoQueue_->GetNumStoredMessages();
        for (UINT64 i = 0; i < count; ++i) {
            SIZE_T length = 0;
            if (FAILED(infoQueue_->GetMessage(i, nullptr, &length))) continue;
            std::vector<char> storage(length);
            auto* message = reinterpret_cast<D3D12_MESSAGE*>(storage.data());
            if (SUCCEEDED(infoQueue_->GetMessage(i, message, &length)) &&
                message->Severity <= D3D12_MESSAGE_SEVERITY_WARNING)  // corruption/error/warning
                std::fprintf(stderr, "[d3d12 debug] %s\n", message->pDescription);
        }
        infoQueue_->ClearStoredMessages();
    }

    double readGpuTimeMs() {
        UINT64 frequency = 0;  // timestamp ticks per second, for this queue
        if (FAILED(queue_->GetTimestampFrequency(&frequency)) || frequency == 0) return -1.0;
        const D3D12_RANGE readRange{0, 2 * sizeof(UINT64)};
        const D3D12_RANGE noWrite{0, 0};
        UINT64* ticks = nullptr;
        if (FAILED(timestampBuffer_->Map(0, &readRange, reinterpret_cast<void**>(&ticks))))
            return -1.0;
        const double ms = double(ticks[1] - ticks[0]) * 1000.0 / double(frequency);
        timestampBuffer_->Unmap(0, &noWrite);
        return ms;
    }

    // Device-level objects (created once)
    ComPtr<ID3D12Device> device_;
    ComPtr<ID3D12InfoQueue> infoQueue_;  // null without the debug layer
    std::string deviceName_;
    bool usingWarp_ = false;
    ComPtr<ID3D12CommandQueue> queue_;
    ComPtr<ID3D12CommandAllocator> allocator_;
    ComPtr<ID3D12GraphicsCommandList> list_;
    ComPtr<ID3D12Fence> fence_;
    UINT64 fenceValue_ = 0;
    HANDLE fenceEvent_ = nullptr;
    ComPtr<ID3D12QueryHeap> queryHeap_;
    ComPtr<ID3D12Resource> timestampBuffer_;
    ComPtr<ID3D12RootSignature> rootSignature_;
    ComPtr<ID3D12PipelineState> pipeline_;
    ComPtr<ID3D12DescriptorHeap> descriptorHeap_;
    UINT descriptorSize_ = 0;

    // Per-image objects (recreated by setImage)
    uint32_t width_ = 0, height_ = 0;
    ComPtr<ID3D12Resource> src_, dst_, readback_;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint_{};  // row layout in upload/readback buffers
    SIZE_T bufferBytes_ = 0;                          // size of the upload/readback buffers
};

}  // namespace

std::unique_ptr<ImageProcessor> createD3D12Processor() {
    return std::make_unique<D3D12ImageProcessor>();
}
