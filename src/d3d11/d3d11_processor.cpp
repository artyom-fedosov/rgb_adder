// Direct3D 11 backend (Windows).
//
// Same steps as the Vulkan backend. D3D11, like Metal, is a higher-level API:
// the driver handles memory, synchronization and image layouts.
//
//   Vulkan                                   Direct3D 11
//   instance + physical + logical device     D3D11CreateDevice() (default adapter)
//   VkQueue + command buffer recording       ID3D11DeviceContext (commands run in order)
//   VkPipeline (SPIR-V)                      ID3D11ComputeShader (compiled HLSL)
//   VkImage + VkImageView + memory           ID3D11Texture2D + SRV / UAV
//   descriptor sets                          CSSetShaderResources / CSSetUnorderedAccessViews
//   push constants                           constant buffer (CSSetConstantBuffers)
//   staging buffer (HOST_VISIBLE)            texture with D3D11_USAGE_STAGING + Map()
//   barriers + layouts + fence               automatic; Map() waits for the GPU
//   timestamp query pool                     ID3D11Query (TIMESTAMP + TIMESTAMP_DISJOINT)
//
// COM objects are held in ComPtr, which calls Release() automatically.

#ifndef NOMINMAX
#define NOMINMAX  // stop <windows.h> from defining min/max macros
#endif
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi.h>
#include <windows.h>
#include <wrl/client.h>

#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>

#include "../image_processor.h"
#include "add_rgb_hlsl.h"  // generated: HLSL shader source (shaders/add_rgb.hlsl)

using Microsoft::WRL::ComPtr;

namespace {

constexpr UINT kThreadgroupSize = 16;  // must match [numthreads(16, 16, 1)] in the shader
constexpr DXGI_FORMAT kFormat = DXGI_FORMAT_R8G8B8A8_UINT;  // integers 0..255 in the shader

// Every D3D call returns an HRESULT; turn failures into exceptions.
void check(HRESULT hr, const char* what) {
    if (FAILED(hr)) {
        char buf[256];
        std::snprintf(buf, sizeof(buf), "%s failed: HRESULT 0x%08lX", what, static_cast<unsigned long>(hr));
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

class D3D11ImageProcessor final : public ImageProcessor {
public:
    D3D11ImageProcessor() {
        createDevice();
        createShader();
        createConstantsAndQueries();
    }

    std::string apiName() const override { return "Direct3D 11"; }
    std::string deviceName() const override { return deviceName_; }
    bool runsOnCpu() const override { return usingWarp_; }

    void setImage(const uint8_t* rgba, uint32_t width, uint32_t height) override {
        if (width == 0 || height == 0 || width > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION ||
            height > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION)
            throw std::runtime_error("Image size " + std::to_string(width) + "x" +
                                     std::to_string(height) + " is not supported (max " +
                                     std::to_string(D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION) +
                                     " per side)");
        width_ = width;
        height_ = height;

        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = width;
        desc.Height = height;
        desc.MipLevels = 1;
        desc.ArraySize = 1;
        desc.Format = kFormat;
        desc.SampleDesc.Count = 1;

        // src: filled once at creation, then only read by the shader.
        // IMMUTABLE + initial data replaces Vulkan's staging buffer + copy + barriers.
        desc.Usage = D3D11_USAGE_IMMUTABLE;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA init{rgba, width * 4u, 0};
        src_.Reset();
        HR_CHECK(device_->CreateTexture2D(&desc, &init, &src_));
        srcView_.Reset();
        HR_CHECK(device_->CreateShaderResourceView(src_.Get(), nullptr, &srcView_));  // t0

        // dst: written by the shader through an unordered access view (UAV).
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
        dst_.Reset();
        HR_CHECK(device_->CreateTexture2D(&desc, nullptr, &dst_));
        dstView_.Reset();
        HR_CHECK(device_->CreateUnorderedAccessView(dst_.Get(), nullptr, &dstView_));  // u0

        // staging: CPU-readable copy of dst.
        desc.Usage = D3D11_USAGE_STAGING;
        desc.BindFlags = 0;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        staging_.Reset();
        HR_CHECK(device_->CreateTexture2D(&desc, nullptr, &staging_));
    }

    double apply(int addR, int addG, int addB, uint8_t* outRgba) override {
        if (!src_) throw std::runtime_error("No image loaded");

        // Parameters go into a constant buffer (D3D11 has no push constants).
        const INT32 offset[4] = {addR, addG, addB, 0};
        context_->UpdateSubresource(constants_.Get(), 0, nullptr, offset, 0, 0);

        // Bind shader + resources. Each Set call is like part of a Vulkan
        // descriptor set; the slot numbers match register(t0), (u0), (b0).
        context_->CSSetShader(shader_.Get(), nullptr, 0);
        context_->CSSetShaderResources(0, 1, srcView_.GetAddressOf());
        context_->CSSetUnorderedAccessViews(0, 1, dstView_.GetAddressOf(), nullptr);
        context_->CSSetConstantBuffers(0, 1, constants_.GetAddressOf());

        context_->Begin(disjoint_.Get());
        context_->End(timeStart_.Get());
        context_->Dispatch((width_ + kThreadgroupSize - 1) / kThreadgroupSize,
                           (height_ + kThreadgroupSize - 1) / kThreadgroupSize, 1);
        context_->End(timeEnd_.Get());
        context_->End(disjoint_.Get());

        // Unbind, so dst_ isn't still attached as a UAV during later operations.
        ID3D11UnorderedAccessView* noUav = nullptr;
        ID3D11ShaderResourceView* noSrv = nullptr;
        context_->CSSetUnorderedAccessViews(0, 1, &noUav, nullptr);
        context_->CSSetShaderResources(0, 1, &noSrv);

        // GPU -> staging copy. D3D11 inserts the needed wait after the dispatch.
        context_->CopyResource(staging_.Get(), dst_.Get());

        // Map() blocks until the GPU has finished the copy (Vulkan's fence wait).
        D3D11_MAPPED_SUBRESOURCE mapped{};
        HR_CHECK(context_->Map(staging_.Get(), 0, D3D11_MAP_READ, 0, &mapped));
        // Rows may be padded (RowPitch >= width*4), so copy row by row.
        const size_t rowBytes = size_t(width_) * 4;
        for (uint32_t y = 0; y < height_; ++y)
            std::memcpy(outRgba + y * rowBytes,
                        static_cast<const uint8_t*>(mapped.pData) + size_t(y) * mapped.RowPitch,
                        rowBytes);
        context_->Unmap(staging_.Get(), 0);

        return readGpuTimeMs();
    }

private:
    void createDevice() {
        UINT flags = 0;
#ifndef NDEBUG
        // The debug layer is D3D's validation layer. It's only present if the
        // Windows "Graphics Tools" optional feature is installed.
        flags |= D3D11_CREATE_DEVICE_DEBUG;
#endif
        const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
        auto create = [&](D3D_DRIVER_TYPE type, UINT f) {
            device_.Reset();
            context_.Reset();
            return D3D11CreateDevice(nullptr, type, nullptr, f, levels, ARRAYSIZE(levels),
                                     D3D11_SDK_VERSION, &device_, nullptr, &context_);
        };

        HRESULT hr = create(D3D_DRIVER_TYPE_HARDWARE, flags);
        if (FAILED(hr) && (flags & D3D11_CREATE_DEVICE_DEBUG)) {
            std::fprintf(stderr, "D3D11 debug layer not available, continuing without it\n");
            flags &= ~UINT(D3D11_CREATE_DEVICE_DEBUG);
            hr = create(D3D_DRIVER_TYPE_HARDWARE, flags);
        }
        if (FAILED(hr)) {
            // WARP = Microsoft's CPU implementation (like llvmpipe for Vulkan).
            hr = create(D3D_DRIVER_TYPE_WARP, flags);
            usingWarp_ = SUCCEEDED(hr);
        }
        check(hr, "D3D11CreateDevice");

        // Ask DXGI (the layer below D3D that knows about adapters) for the GPU name.
        ComPtr<IDXGIDevice> dxgiDevice;
        ComPtr<IDXGIAdapter> adapter;
        DXGI_ADAPTER_DESC desc{};
        if (SUCCEEDED(device_.As(&dxgiDevice)) && SUCCEEDED(dxgiDevice->GetAdapter(&adapter)) &&
            SUCCEEDED(adapter->GetDesc(&desc)))
            deviceName_ = toUtf8(desc.Description);
        else
            deviceName_ = "unknown adapter";
    }

    void createShader() {
        // Compile HLSL at run time with the D3DCompiler DLL that ships with
        // Windows. (Apps usually precompile with fxc.exe or dxc.exe instead.)
        UINT flags = D3DCOMPILE_ENABLE_STRICTNESS;
#ifndef NDEBUG
        flags |= D3DCOMPILE_DEBUG | D3DCOMPILE_SKIP_OPTIMIZATION;
#endif
        ComPtr<ID3DBlob> bytecode, errors;
        HRESULT hr = D3DCompile(add_rgb_hlsl, add_rgb_hlsl_size, "add_rgb.hlsl", nullptr, nullptr,
                                "main", "cs_5_0", flags, 0, &bytecode, &errors);
        if (FAILED(hr)) {
            std::string msg = "HLSL compile failed";
            if (errors)
                msg += ":\n" + std::string(static_cast<const char*>(errors->GetBufferPointer()),
                                           errors->GetBufferSize());
            throw std::runtime_error(msg);
        }
        HR_CHECK(device_->CreateComputeShader(bytecode->GetBufferPointer(),
                                              bytecode->GetBufferSize(), nullptr, &shader_));
    }

    void createConstantsAndQueries() {
        D3D11_BUFFER_DESC cb{};
        cb.ByteWidth = 16;  // int4; constant buffers must be a multiple of 16 bytes
        cb.Usage = D3D11_USAGE_DEFAULT;
        cb.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        HR_CHECK(device_->CreateBuffer(&cb, nullptr, &constants_));

        // Timestamps are only valid inside a "disjoint" query, which also
        // reports the timer frequency.
        D3D11_QUERY_DESC qd{D3D11_QUERY_TIMESTAMP_DISJOINT, 0};
        HR_CHECK(device_->CreateQuery(&qd, &disjoint_));
        qd.Query = D3D11_QUERY_TIMESTAMP;
        HR_CHECK(device_->CreateQuery(&qd, &timeStart_));
        HR_CHECK(device_->CreateQuery(&qd, &timeEnd_));
    }

    double readGpuTimeMs() {
        D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj{};
        UINT64 t0 = 0, t1 = 0;
        // The copy above already waited for the GPU, so these return quickly.
        while (context_->GetData(disjoint_.Get(), &dj, sizeof(dj), 0) == S_FALSE) {}
        while (context_->GetData(timeStart_.Get(), &t0, sizeof(t0), 0) == S_FALSE) {}
        while (context_->GetData(timeEnd_.Get(), &t1, sizeof(t1), 0) == S_FALSE) {}
        if (dj.Disjoint || dj.Frequency == 0) return -1.0;  // timer was unreliable
        return double(t1 - t0) * 1000.0 / double(dj.Frequency);
    }

    ComPtr<ID3D11Device> device_;
    ComPtr<ID3D11DeviceContext> context_;
    ComPtr<ID3D11ComputeShader> shader_;
    ComPtr<ID3D11Buffer> constants_;
    ComPtr<ID3D11Query> disjoint_, timeStart_, timeEnd_;
    std::string deviceName_;
    bool usingWarp_ = false;

    uint32_t width_ = 0, height_ = 0;
    ComPtr<ID3D11Texture2D> src_, dst_, staging_;
    ComPtr<ID3D11ShaderResourceView> srcView_;
    ComPtr<ID3D11UnorderedAccessView> dstView_;
};

}  // namespace

std::unique_ptr<ImageProcessor> createD3D11Processor() {
    return std::make_unique<D3D11ImageProcessor>();
}
