// The original executable retains these Windows ABI signatures. This module
// supplies CPU-side resource bookkeeping, with no renderer or graphics imports.
#define CINTERFACE
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <initguid.h>
#include <d3d9.h>
// The legacy umbrella header contains C++ font helpers that cannot compile in
// CINTERFACE mode. Only the shader and effect ABI declarations are needed.
#define __D3DX9_H__
#define D3DXINLINE __forceinline
#include <d3dx9math.h>
struct ID3DXBuffer;
using LPD3DXBUFFER = ID3DXBuffer *;
#include <d3dx9shader.h>
#include <d3dx9effect.h>
#undef D3DXINLINE
#undef __D3DX9_H__
#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <memory>
#include <new>
#include <type_traits>

#pragma comment(linker, "/EXPORT:D3DXCreateTexture=_CreateTrainingTexture@32")
#pragma comment(linker, "/EXPORT:D3DXCreateEffect=_CreateTrainingEffect@36")

using Report = void (__cdecl *)(const char *);

namespace {
Report report_call;

template<auto Slot, class Signature> struct Unhandled;
template<auto Slot, class R, class... Args>
struct Unhandled<Slot, R (STDMETHODCALLTYPE *)(Args...)> {
    static inline const char *name;
    static R STDMETHODCALLTYPE call(Args...) noexcept {
        static std::atomic_flag reported = ATOMIC_FLAG_INIT;
        if (report_call && !reported.test_and_set(std::memory_order_relaxed)) report_call(name);
        if constexpr (std::is_same_v<R, HRESULT>) return E_NOTIMPL;
        else if constexpr (!std::is_void_v<R>) return R{};
    }
};

template<class R, class... Args>
R STDMETHODCALLTYPE acknowledge(Args...) noexcept { return R{}; }

template<class R, class... Args>
constexpr auto acknowledgement(R (STDMETHODCALLTYPE *)(Args...)) noexcept {
    return &acknowledge<R, Args...>;
}

template<class T>
using Table = std::remove_const_t<std::remove_pointer_t<decltype(T::lpVtbl)>>;

template<class T> Table<T> make_unhandled_table();

constexpr IID unknown_interface{0, 0, 0, {0xc0, 0, 0, 0, 0, 0, 0, 0x46}};

template<class Derived, class Interface, const IID &Id, const IID &...Base>
struct Object : Interface {
    using Type = Interface;
    std::atomic<ULONG> references{1};

    Object() noexcept { this->lpVtbl = &table(); }

    static Derived &data(Interface *object) noexcept { return *static_cast<Derived *>(object); }
    static ULONG STDMETHODCALLTYPE add_reference(Interface *object) noexcept { return ++data(object).references; }
    static ULONG STDMETHODCALLTYPE release(Interface *object) noexcept {
        const auto live = --data(object).references;
        if (!live) delete &data(object);
        return live;
    }
    static HRESULT STDMETHODCALLTYPE query(Interface *object, REFIID id, void **result) noexcept {
        if (!result) return E_POINTER;
        *result = nullptr;
        if (!(IsEqualGUID(id, Id) || IsEqualGUID(id, unknown_interface) || (IsEqualGUID(id, Base) || ...)))
            return E_NOINTERFACE;
        add_reference(object);
        *result = object;
        return S_OK;
    }

    static Table<Interface> &table() noexcept {
        static auto dispatch = [] {
            auto methods = make_unhandled_table<Interface>();
            methods.QueryInterface = query;
            methods.AddRef = add_reference;
            methods.Release = release;
            Derived::populate(methods);
            return methods;
        }();
        return dispatch;
    }
};

template<class T>
HRESULT output(T *destination, const T &value) noexcept {
    if (!destination) return E_POINTER;
    *destination = value;
    return S_OK;
}

template<class Derived, class Interface, class... Args>
HRESULT create(Interface **out, Args... args) noexcept {
    if (!out) return E_POINTER;
    *out = new (std::nothrow) Derived(args...);
    return *out ? S_OK : E_OUTOFMEMORY;
}

template<class Interface>
HRESULT retain(Interface *object, Interface **out) noexcept {
    if (!out) return E_POINTER;
    *out = object;
    if (object) object->lpVtbl->AddRef(object);
    return S_OK;
}

struct CpuDevice;

template<class Derived, class Interface, const IID &Id, const IID &...Base>
struct DeviceChild : Object<Derived, Interface, Id, Base...> {
    IDirect3DDevice9 *device;
    explicit DeviceChild(IDirect3DDevice9 *owner) noexcept : device(owner) {
        device->lpVtbl->AddRef(device);
    }
    ~DeviceChild() { device->lpVtbl->Release(device); }
    static HRESULT STDMETHODCALLTYPE get_device(Interface *object, IDirect3DDevice9 **out) noexcept {
        return retain(Object<Derived, Interface, Id, Base...>::data(object).device, out);
    }
};

constexpr UINT max_image_edge = 8192;

unsigned pixel_bytes(D3DFORMAT format) noexcept {
    switch (format) {
        case D3DFMT_A8: case D3DFMT_L8: case D3DFMT_P8: return 1;
        case D3DFMT_D16: case D3DFMT_R5G6B5: case D3DFMT_X1R5G5B5: case D3DFMT_A1R5G5B5:
        case D3DFMT_A4R4G4B4: case D3DFMT_X4R4G4B4: case D3DFMT_A8L8: case D3DFMT_A8P8: return 2;
        case D3DFMT_R8G8B8: return 3;
        case D3DFMT_A16B16G16R16: case D3DFMT_A16B16G16R16F: return 8;
        case D3DFMT_A32B32G32R32F: return 16;
        default: return 4;
    }
}

bool valid_size(UINT width, UINT height) noexcept {
    return width && width <= max_image_edge && height && height <= max_image_edge;
}

// Only the stock loader can access these bytes. Discard each temporary transfer
// buffer when it unlocks, keeping resource dimensions without keeping pixels.
struct ImageTransfer {
    std::unique_ptr<BYTE[]> bytes;

    HRESULT lock(const D3DSURFACE_DESC &desc, D3DLOCKED_RECT *out, const RECT *rect) noexcept {
        if (!out || bytes) return D3DERR_INVALIDCALL;
        *out = {};
        if (rect && (rect->left < 0 || rect->top < 0 || rect->right <= rect->left || rect->bottom <= rect->top ||
                     UINT(rect->right) > desc.Width || UINT(rect->bottom) > desc.Height)) return D3DERR_INVALIDCALL;
        const auto pixel = pixel_bytes(desc.Format);
        const auto pitch = (desc.Width * pixel + 3u) & ~3u;
        bytes.reset(new (std::nothrow) BYTE[size_t(pitch) * desc.Height]{});
        if (!bytes) return E_OUTOFMEMORY;
        out->Pitch = INT(pitch);
        out->pBits = bytes.get() + (rect ? size_t(rect->top) * pitch + size_t(rect->left) * pixel : 0);
        return S_OK;
    }
    HRESULT unlock() noexcept {
        if (!bytes) return D3DERR_INVALIDCALL;
        bytes.reset();
        return S_OK;
    }
};

struct CpuSurface : DeviceChild<CpuSurface, IDirect3DSurface9, IID_IDirect3DSurface9, IID_IDirect3DResource9> {
    const D3DSURFACE_DESC description;
    ImageTransfer transfer;
    CpuSurface(IDirect3DDevice9 *device, D3DSURFACE_DESC shape) noexcept : DeviceChild(device), description(shape) {}
    static void populate(IDirect3DSurface9Vtbl &table) noexcept;
};

struct CpuTexture : DeviceChild<CpuTexture, IDirect3DTexture9, IID_IDirect3DTexture9,
                                IID_IDirect3DResource9, IID_IDirect3DBaseTexture9> {
    const D3DSURFACE_DESC base_shape;
    const UINT levels;
    UINT locked_level{};
    ImageTransfer transfer;
    CpuTexture(IDirect3DDevice9 *device, UINT width, UINT height, UINT mips, DWORD usage, D3DFORMAT format,
               D3DPOOL pool) noexcept
        : DeviceChild(device), base_shape{format, D3DRTYPE_SURFACE, usage, pool, D3DMULTISAMPLE_NONE, 0, width, height},
          levels(mips) {}
    D3DSURFACE_DESC shape(UINT level) const noexcept {
        auto desc = base_shape;
        desc.Width = std::max(1u, desc.Width >> level);
        desc.Height = std::max(1u, desc.Height >> level);
        return desc;
    }
    static void populate(IDirect3DTexture9Vtbl &table) noexcept;
};

template<class Interface, class Description, const IID &Id>
struct CpuBuffer : DeviceChild<CpuBuffer<Interface, Description, Id>, Interface, Id, IID_IDirect3DResource9> {
    using Parent = DeviceChild<CpuBuffer, Interface, Id, IID_IDirect3DResource9>;
    const Description description;
    std::unique_ptr<BYTE[]> transfer;
    CpuBuffer(IDirect3DDevice9 *device, Description desc) noexcept : Parent(device), description(desc) {}
    static HRESULT STDMETHODCALLTYPE lock(Interface *object, UINT offset, UINT length, void **out, DWORD) noexcept {
        auto &buffer = Parent::data(object);
        if (!out || buffer.transfer || offset >= buffer.description.Size || length > buffer.description.Size - offset)
            return D3DERR_INVALIDCALL;
        *out = nullptr;
        const auto bytes = length ? length : buffer.description.Size - offset;
        buffer.transfer.reset(new (std::nothrow) BYTE[bytes]{});
        if (!buffer.transfer) return E_OUTOFMEMORY;
        *out = buffer.transfer.get();
        return S_OK;
    }
    static HRESULT STDMETHODCALLTYPE unlock(Interface *object) noexcept {
        Parent::data(object).transfer.reset();
        return S_OK;
    }
    static HRESULT STDMETHODCALLTYPE describe(Interface *object, Description *out) noexcept {
        return output(out, Parent::data(object).description);
    }
    static D3DRESOURCETYPE STDMETHODCALLTYPE type(Interface *object) noexcept {
        return Parent::data(object).description.Type;
    }
    static void populate(Table<Interface> &table) noexcept {
        table.GetDevice = Parent::get_device;
        table.GetType = type;
        table.Lock = lock;
        table.Unlock = unlock;
        table.GetDesc = describe;
        table.PreLoad = acknowledgement(table.PreLoad);
    }
};

using CpuVertices = CpuBuffer<IDirect3DVertexBuffer9, D3DVERTEXBUFFER_DESC, IID_IDirect3DVertexBuffer9>;
using CpuIndices = CpuBuffer<IDirect3DIndexBuffer9, D3DINDEXBUFFER_DESC, IID_IDirect3DIndexBuffer9>;

// Helpers keep the callable convention identical to the SDK method slot.
// The non-capturing lambdas match the target __stdcall function type on x86.
#define ACK(method) table.method = acknowledgement(table.method)

void CpuSurface::populate(IDirect3DSurface9Vtbl &table) noexcept {
    table.GetDevice = get_device;
    table.GetType = [](Type *) -> D3DRESOURCETYPE { return D3DRTYPE_SURFACE; };
    table.GetDesc = [](Type *object, D3DSURFACE_DESC *out) -> HRESULT { return output(out, data(object).description); };
    table.LockRect = [](Type *object, D3DLOCKED_RECT *out, const RECT *rect, DWORD) -> HRESULT {
        auto &surface = data(object);
        return surface.transfer.lock(surface.description, out, rect);
    };
    table.UnlockRect = [](Type *object) -> HRESULT { return data(object).transfer.unlock(); };
    ACK(PreLoad);
}

void CpuTexture::populate(IDirect3DTexture9Vtbl &table) noexcept {
    table.GetDevice = get_device;
    table.GetType = [](Type *) -> D3DRESOURCETYPE { return D3DRTYPE_TEXTURE; };
    table.GetLevelCount = [](Type *object) -> DWORD { return data(object).levels; };
    table.GetLevelDesc = [](Type *object, UINT level, D3DSURFACE_DESC *out) -> HRESULT {
        auto &texture = data(object);
        return level < texture.levels ? output(out, texture.shape(level)) : D3DERR_INVALIDCALL;
    };
    table.GetSurfaceLevel = [](Type *object, UINT level, IDirect3DSurface9 **out) -> HRESULT {
        auto &texture = data(object);
        return level < texture.levels ? create<CpuSurface>(out, texture.device, texture.shape(level)) : D3DERR_INVALIDCALL;
    };
    table.LockRect = [](Type *object, UINT level, D3DLOCKED_RECT *out, const RECT *rect, DWORD) -> HRESULT {
        auto &texture = data(object);
        if (level >= texture.levels) return D3DERR_INVALIDCALL;
        const auto result = texture.transfer.lock(texture.shape(level), out, rect);
        if (SUCCEEDED(result)) texture.locked_level = level;
        return result;
    };
    table.UnlockRect = [](Type *object, UINT level) -> HRESULT {
        auto &texture = data(object);
        return level == texture.locked_level ? texture.transfer.unlock() : D3DERR_INVALIDCALL;
    };
    ACK(PreLoad);
    ACK(AddDirtyRect);
    ACK(GenerateMipSubLevels);
}

D3DDISPLAYMODE display_mode(UINT width = 640, UINT height = 480, D3DFORMAT format = D3DFMT_X8R8G8B8) noexcept {
    return {width, height, 60, format};
}

D3DCAPS9 device_caps() noexcept {
    D3DCAPS9 caps{};
    caps.DeviceType = D3DDEVTYPE_HAL;
    caps.MaxTextureWidth = max_image_edge;
    caps.MaxTextureHeight = max_image_edge;
    caps.MaxVolumeExtent = 256;
    caps.MaxTextureAspectRatio = max_image_edge;
    caps.MaxAnisotropy = 16;
    caps.MaxTextureBlendStages = caps.MaxSimultaneousTextures = 8;
    caps.MaxStreams = 16;
    caps.MaxStreamStride = 256;
    caps.MaxPrimitiveCount = caps.MaxVertexIndex = 0xffff;
    caps.VertexShaderVersion = D3DVS_VERSION(3, 0);
    caps.PixelShaderVersion = D3DPS_VERSION(3, 0);
    caps.MaxVertexShaderConst = 256;
    caps.DevCaps = D3DDEVCAPS_HWTRANSFORMANDLIGHT | D3DDEVCAPS_DRAWPRIMITIVES2EX;
    caps.PresentationIntervals = D3DPRESENT_INTERVAL_IMMEDIATE | D3DPRESENT_INTERVAL_ONE;
    return caps;
}

struct CpuSwapChain : DeviceChild<CpuSwapChain, IDirect3DSwapChain9, IID_IDirect3DSwapChain9> {
    const D3DPRESENT_PARAMETERS parameters;
    CpuSwapChain(IDirect3DDevice9 *owner, D3DPRESENT_PARAMETERS present) noexcept
        : DeviceChild(owner), parameters(present) {}
    static void populate(IDirect3DSwapChain9Vtbl &table) noexcept;
};

struct CpuDevice : Object<CpuDevice, IDirect3DDevice9, IID_IDirect3DDevice9> {
    IDirect3D9 *const factory;
    const D3DDEVICE_CREATION_PARAMETERS creation;
    D3DPRESENT_PARAMETERS present;
    D3DVIEWPORT9 viewport{};
    std::array<DWORD, 256> render_state{};
    DWORD fvf{};

    CpuDevice(IDirect3D9 *factory, D3DDEVICE_CREATION_PARAMETERS creation, D3DPRESENT_PARAMETERS present) noexcept
        : factory(factory), creation(creation), present(present) {
        factory->lpVtbl->AddRef(factory);
        set_display(present);
    }
    ~CpuDevice() { factory->lpVtbl->Release(factory); }

    void set_display(D3DPRESENT_PARAMETERS settings) noexcept {
        present = settings;
        if (!present.BackBufferWidth) present.BackBufferWidth = 640;
        if (!present.BackBufferHeight) present.BackBufferHeight = 480;
        if (present.BackBufferFormat == D3DFMT_UNKNOWN) present.BackBufferFormat = D3DFMT_X8R8G8B8;
        if (!present.BackBufferCount) present.BackBufferCount = 1;
        viewport = {0, 0, present.BackBufferWidth, present.BackBufferHeight, 0.0f, 1.0f};
    }
    static HRESULT STDMETHODCALLTYPE create_texture(Type *object, UINT width, UINT height, UINT levels, DWORD usage,
        D3DFORMAT format, D3DPOOL pool, IDirect3DTexture9 **out, HANDLE *) noexcept {
        if (!valid_size(width, height)) return D3DERR_INVALIDCALL;
        UINT max_levels = 1;
        for (auto size = std::max(width, height); size > 1; size >>= 1) ++max_levels;
        if (levels > max_levels) return D3DERR_INVALIDCALL;
        return create<CpuTexture>(out, object, width, height, levels ? levels : max_levels, usage, format, pool);
    }
    static HRESULT surface(Type *device, UINT width, UINT height, D3DFORMAT format, DWORD usage,
        D3DPOOL pool, IDirect3DSurface9 **out) noexcept {
        if (!valid_size(width, height)) return D3DERR_INVALIDCALL;
        return create<CpuSurface>(out, device, D3DSURFACE_DESC{
            format, D3DRTYPE_SURFACE, usage, pool, D3DMULTISAMPLE_NONE, 0, width, height});
    }
    HRESULT back_buffer(IDirect3DSurface9 **out) noexcept {
        return surface(this, present.BackBufferWidth, present.BackBufferHeight, present.BackBufferFormat,
                       D3DUSAGE_RENDERTARGET, D3DPOOL_DEFAULT, out);
    }
    static void populate(IDirect3DDevice9Vtbl &table) noexcept;
};

void CpuSwapChain::populate(IDirect3DSwapChain9Vtbl &table) noexcept {
    table.GetDevice = get_device;
    table.GetPresentParameters = [](Type *object, D3DPRESENT_PARAMETERS *out) -> HRESULT {
        return output(out, data(object).parameters);
    };
    table.GetDisplayMode = [](Type *object, D3DDISPLAYMODE *out) -> HRESULT {
        const auto &p = data(object).parameters;
        return output(out, display_mode(p.BackBufferWidth, p.BackBufferHeight, p.BackBufferFormat));
    };
    table.GetBackBuffer = [](Type *object, UINT index, D3DBACKBUFFER_TYPE, IDirect3DSurface9 **out) -> HRESULT {
        return index == 0 ? CpuDevice::data(data(object).device).back_buffer(out) : D3DERR_INVALIDCALL;
    };
    table.GetRasterStatus = [](Type *, D3DRASTER_STATUS *out) -> HRESULT { return output(out, D3DRASTER_STATUS{}); };
    ACK(Present);
}

void CpuDevice::populate(IDirect3DDevice9Vtbl &table) noexcept {
    table.GetDirect3D = [](Type *object, IDirect3D9 **out) -> HRESULT { return retain(data(object).factory, out); };
    table.GetDeviceCaps = [](Type *, D3DCAPS9 *out) -> HRESULT { return output(out, device_caps()); };
    table.GetDisplayMode = [](Type *object, UINT index, D3DDISPLAYMODE *out) -> HRESULT {
        const auto &p = data(object).present;
        return index == 0 ? output(out, display_mode(p.BackBufferWidth, p.BackBufferHeight, p.BackBufferFormat))
                          : D3DERR_INVALIDCALL;
    };
    table.GetCreationParameters = [](Type *object, D3DDEVICE_CREATION_PARAMETERS *out) -> HRESULT {
        return output(out, data(object).creation);
    };
    table.GetNumberOfSwapChains = [](Type *) -> UINT { return 1; };
    table.GetSwapChain = [](Type *object, UINT index, IDirect3DSwapChain9 **out) -> HRESULT {
        return index == 0 ? create<CpuSwapChain>(out, object, data(object).present) : D3DERR_INVALIDCALL;
    };
    table.GetBackBuffer = [](Type *object, UINT chain, UINT index, D3DBACKBUFFER_TYPE, IDirect3DSurface9 **out) -> HRESULT {
        return chain == 0 && index == 0 ? data(object).back_buffer(out) : D3DERR_INVALIDCALL;
    };
    table.Reset = [](Type *object, D3DPRESENT_PARAMETERS *parameters) -> HRESULT {
        if (!parameters) return D3DERR_INVALIDCALL;
        data(object).set_display(*parameters);
        *parameters = data(object).present;
        return S_OK;
    };
    table.GetAvailableTextureMem = [](Type *) -> UINT { return 256u * 1024u * 1024u; };
    table.CreateTexture = create_texture;
    table.CreateVertexBuffer = [](Type *object, UINT length, DWORD usage, DWORD fvf, D3DPOOL pool,
        IDirect3DVertexBuffer9 **out, HANDLE *) -> HRESULT {
        return create<CpuVertices>(out, object, D3DVERTEXBUFFER_DESC{D3DFMT_VERTEXDATA, D3DRTYPE_VERTEXBUFFER,
            usage, pool, length, fvf});
    };
    table.CreateIndexBuffer = [](Type *object, UINT length, DWORD usage, D3DFORMAT format, D3DPOOL pool,
        IDirect3DIndexBuffer9 **out, HANDLE *) -> HRESULT {
        return create<CpuIndices>(out, object, D3DINDEXBUFFER_DESC{format, D3DRTYPE_INDEXBUFFER, usage, pool, length});
    };
    table.CreateRenderTarget = [](Type *object, UINT width, UINT height, D3DFORMAT format, D3DMULTISAMPLE_TYPE,
        DWORD, BOOL, IDirect3DSurface9 **out, HANDLE *) -> HRESULT {
        return surface(object, width, height, format, D3DUSAGE_RENDERTARGET, D3DPOOL_DEFAULT, out);
    };
    table.CreateDepthStencilSurface = [](Type *object, UINT width, UINT height, D3DFORMAT format,
        D3DMULTISAMPLE_TYPE, DWORD, BOOL, IDirect3DSurface9 **out, HANDLE *) -> HRESULT {
        return surface(object, width, height, format, D3DUSAGE_DEPTHSTENCIL, D3DPOOL_DEFAULT, out);
    };
    table.CreateOffscreenPlainSurface = [](Type *object, UINT width, UINT height, D3DFORMAT format, D3DPOOL pool,
        IDirect3DSurface9 **out, HANDLE *) -> HRESULT {
        return surface(object, width, height, format, 0, pool, out);
    };
    table.GetRenderTarget = [](Type *object, DWORD index, IDirect3DSurface9 **out) -> HRESULT {
        return index == 0 ? data(object).back_buffer(out) : D3DERR_INVALIDCALL;
    };
    table.SetViewport = [](Type *object, const D3DVIEWPORT9 *viewport) -> HRESULT {
        return viewport ? output(&data(object).viewport, *viewport) : D3DERR_INVALIDCALL;
    };
    table.GetViewport = [](Type *object, D3DVIEWPORT9 *out) -> HRESULT { return output(out, data(object).viewport); };
    table.SetRenderState = [](Type *object, D3DRENDERSTATETYPE state, DWORD value) -> HRESULT {
        auto &states = data(object).render_state;
        return unsigned(state) < states.size() ? output(&states[unsigned(state)], value) : D3DERR_INVALIDCALL;
    };
    table.GetRenderState = [](Type *object, D3DRENDERSTATETYPE state, DWORD *out) -> HRESULT {
        const auto &states = data(object).render_state;
        return unsigned(state) < states.size() ? output(out, states[unsigned(state)]) : D3DERR_INVALIDCALL;
    };
    table.SetFVF = [](Type *object, DWORD fvf) -> HRESULT { return output(&data(object).fvf, fvf); };
    table.GetFVF = [](Type *object, DWORD *out) -> HRESULT { return output(out, data(object).fvf); };
    table.GetRasterStatus = [](Type *, UINT, D3DRASTER_STATUS *out) -> HRESULT {
        return output(out, D3DRASTER_STATUS{});
    };
    // Device state used exclusively for drawing can be discarded.
    ACK(TestCooperativeLevel); ACK(EvictManagedResources); ACK(Present); ACK(BeginScene); ACK(EndScene); ACK(Clear);
    ACK(SetTexture); ACK(SetTextureStageState); ACK(SetSamplerState); ACK(SetPaletteEntries); ACK(SetCurrentTexturePalette);
    ACK(SetTransform); ACK(SetMaterial); ACK(SetScissorRect); ACK(SetSoftwareVertexProcessing);
    ACK(SetVertexShader); ACK(SetPixelShader); ACK(SetStreamSource); ACK(SetIndices); ACK(SetRenderTarget);
    ACK(SetDepthStencilSurface); ACK(SetVertexShaderConstantF); ACK(SetPixelShaderConstantF);
    ACK(UpdateTexture); ACK(UpdateSurface); ACK(StretchRect); ACK(ColorFill);
    ACK(DrawPrimitive); ACK(DrawIndexedPrimitive); ACK(DrawPrimitiveUP); ACK(DrawIndexedPrimitiveUP);
    ACK(DrawRectPatch); ACK(DrawTriPatch);
}

struct CpuFactory : Object<CpuFactory, IDirect3D9, IID_IDirect3D9> {
    static void populate(IDirect3D9Vtbl &table) noexcept {
        table.GetAdapterCount = [](Type *) -> UINT { return 1; };
        table.GetAdapterIdentifier = [](Type *, UINT adapter, DWORD, D3DADAPTER_IDENTIFIER9 *out) -> HRESULT {
            if (!out || adapter != 0) return D3DERR_INVALIDCALL;
            *out = {};
            strcpy_s(out->Description, "FightLab CPU resource contract");
            return S_OK;
        };
        table.GetAdapterModeCount = [](Type *, UINT adapter, D3DFORMAT) -> UINT { return adapter == 0 ? 1 : 0; };
        table.EnumAdapterModes = [](Type *, UINT adapter, D3DFORMAT format, UINT mode, D3DDISPLAYMODE *out) -> HRESULT {
            return adapter == 0 && mode == 0 ? output(out, display_mode(640, 480, format)) : D3DERR_INVALIDCALL;
        };
        table.GetAdapterDisplayMode = [](Type *, UINT adapter, D3DDISPLAYMODE *out) -> HRESULT {
            return adapter == 0 ? output(out, display_mode()) : D3DERR_INVALIDCALL;
        };
        table.GetDeviceCaps = [](Type *, UINT adapter, D3DDEVTYPE, D3DCAPS9 *out) -> HRESULT {
            return adapter == 0 ? output(out, device_caps()) : D3DERR_INVALIDCALL;
        };
        table.CheckDeviceMultiSampleType = [](Type *, UINT, D3DDEVTYPE, D3DFORMAT, BOOL, D3DMULTISAMPLE_TYPE sample,
            DWORD *levels) -> HRESULT {
            if (levels) *levels = 1;
            return sample == D3DMULTISAMPLE_NONE ? S_OK : D3DERR_NOTAVAILABLE;
        };
        table.CreateDevice = [](Type *object, UINT adapter, D3DDEVTYPE type, HWND focus, DWORD behavior,
            D3DPRESENT_PARAMETERS *present, IDirect3DDevice9 **out) -> HRESULT {
            if (!present || adapter != 0) return D3DERR_INVALIDCALL;
            const auto result = create<CpuDevice>(out, object, D3DDEVICE_CREATION_PARAMETERS{adapter, type, focus, behavior}, *present);
            if (SUCCEEDED(result)) *present = CpuDevice::data(*out).present;
            return result;
        };
        ACK(CheckDeviceType); ACK(CheckDeviceFormat); ACK(CheckDepthStencilMatch); ACK(CheckDeviceFormatConversion);
    }
};

struct CpuEffect : DeviceChild<CpuEffect, ID3DXEffect, IID_ID3DXEffect> {
    explicit CpuEffect(IDirect3DDevice9 *device) noexcept : DeviceChild(device) {}
    static constexpr const char technique[] = "TrainingEffect";
    static constexpr const char pass[] = "TrainingPass";
    static void populate(ID3DXEffectVtbl &table) noexcept {
        table.GetDevice = get_device;
        table.GetDesc = [](Type *, D3DXEFFECT_DESC *out) -> HRESULT {
            D3DXEFFECT_DESC desc{};
            desc.Techniques = 1;
            return output(out, desc);
        };
        table.GetTechnique = [](Type *, UINT index) -> D3DXHANDLE { return index == 0 ? technique : nullptr; };
        table.GetTechniqueByName = [](Type *, LPCSTR) -> D3DXHANDLE { return technique; };
        table.GetCurrentTechnique = [](Type *) -> D3DXHANDLE { return technique; };
        table.GetTechniqueDesc = [](Type *, D3DXHANDLE handle, D3DXTECHNIQUE_DESC *out) -> HRESULT {
            return handle ? output(out, D3DXTECHNIQUE_DESC{technique, 1, 0}) : D3DERR_INVALIDCALL;
        };
        table.GetPass = [](Type *, D3DXHANDLE handle, UINT index) -> D3DXHANDLE { return handle && !index ? pass : nullptr; };
        table.GetPassByName = [](Type *, D3DXHANDLE handle, LPCSTR) -> D3DXHANDLE { return handle ? pass : nullptr; };
        table.GetParameterByName = [](Type *, D3DXHANDLE, LPCSTR name) -> D3DXHANDLE { return name; };
        table.GetParameterBySemantic = [](Type *, D3DXHANDLE, LPCSTR name) -> D3DXHANDLE { return name; };
        table.FindNextValidTechnique = [](Type *, D3DXHANDLE previous, D3DXHANDLE *out) -> HRESULT {
            const auto result = output(out, previous ? nullptr : technique);
            return SUCCEEDED(result) && previous ? S_FALSE : result;
        };
        table.Begin = [](Type *, UINT *passes, DWORD) -> HRESULT { return output(passes, 1u); };
        ACK(SetTechnique); ACK(ValidateTechnique); ACK(BeginPass); ACK(CommitChanges); ACK(EndPass); ACK(End);
        ACK(SetValue); ACK(SetBool); ACK(SetInt); ACK(SetFloat); ACK(SetFloatArray); ACK(SetVector); ACK(SetVectorArray);
        ACK(SetMatrix); ACK(SetMatrixArray); ACK(SetMatrixTranspose); ACK(SetTexture); ACK(SetString);
        ACK(OnLostDevice); ACK(OnResetDevice); ACK(SetStateManager);
    }
};

#undef ACK

#include "cpu_resource_slots.inc"
}

void set_graphics_reports(Report report) noexcept { report_call = report; }

#ifdef FIGHTLAB_FUSION_BRIDGE
extern "C" __declspec(dllexport) bool FightLabIsCpuDevice(const void *stock_device) noexcept {
    const auto *device=static_cast<const IDirect3DDevice9 *>(stock_device);
    return device && device->lpVtbl==&CpuDevice::table();
}
#endif

IDirect3D9 *make_cpu_graphics_contract(UINT version) noexcept {
    if (version != D3D_SDK_VERSION && version != 31) return nullptr;
    return new (std::nothrow) CpuFactory;
}

extern "C" HRESULT WINAPI CreateTrainingTexture(IDirect3DDevice9 *device, UINT width, UINT height, UINT levels,
    DWORD usage, D3DFORMAT format, D3DPOOL pool, IDirect3DTexture9 **out) noexcept {
    if (!device) return D3DERR_INVALIDCALL;
    // D3DX defaults allow the stock caller to leave presentation details open.
    constexpr auto default_value = UINT(-1), default_non_power_of_two = UINT(-2);
    if (width == default_value || width == default_non_power_of_two) width = 1;
    if (height == default_value || height == default_non_power_of_two) height = 1;
    if (levels == default_value) levels = 0;
    if (format == D3DFMT_UNKNOWN) format = D3DFMT_A8R8G8B8;
    return device->lpVtbl->CreateTexture(device, width, height, levels, usage, format, pool, out, nullptr);
}

extern "C" HRESULT WINAPI CreateTrainingEffect(IDirect3DDevice9 *device, LPCVOID, UINT, const D3DXMACRO *,
    ID3DXInclude *, DWORD, ID3DXEffectPool *, ID3DXEffect **out, ID3DXBuffer **errors) noexcept {
    if (errors) *errors = nullptr;
    if (!device) return D3DERR_INVALIDCALL;
    return create<CpuEffect>(out, device);
}
