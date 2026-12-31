#include "video.h"
#include "sps.h"
#include <utility>
#include <initguid.h>
#include <d3d11_4.h>
#include <d3dcompiler.h>
#include <dxgi1_2.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mftransform.h>
#include <codecapi.h>
#include <wmcodecdsp.h>
#include <wrl/client.h>
using Microsoft::WRL::ComPtr;

namespace {
struct HrError : std::runtime_error {
    HRESULT hr;

    HrError(HRESULT h, const char* w) : std::runtime_error(w), hr(h) {}
};

void note(const char* s) {  // debugger output, plus a file when under test
    OutputDebugStringA(s);
    static const std::string dir = [] {
        char b[MAX_PATH];
        return GetEnvironmentVariableA("PORTHOLE_TEST", b, MAX_PATH) &&
                       GetEnvironmentVariableA("PORTHOLE_HOME", b, MAX_PATH)
                   ? std::string(b)
                   : std::string();
    }();
    if (!dir.empty())
        if (FILE* f = fopen((dir + "/video.log").c_str(), "a")) {
            fprintf(f, "%llu %s\n", GetTickCount64(), s);
            fclose(f);
        }
}

void ok(HRESULT hr, const char* what) {
    if (FAILED(hr)) {
        char b[128];
        snprintf(b, sizeof b, "%s (0x%08lx)", what, (unsigned long)hr);
        note(b);
        throw HrError(hr, b);
    }
}

// Video colours (BT.709, limited range) to screen colours. Chroma is sited on the left, as H.264 specifies.
const char* kShader = R"(
cbuffer K : register(b0) { float2 used; float2 texel; float2 size; float radius; float unused; };
Texture2D<float> Y : register(t0); Texture2D<float2> C : register(t1); SamplerState S : register(s0);
struct V { float4 p : SV_Position; float2 t : TEXCOORD; };
V vs(uint i : SV_VertexID) { V o; float2 q = float2(i & 1, i >> 1); o.p = float4(q.x * 2 - 1, 1 - q.y * 2, 0, 1); o.t = q * used; return o; }
float4 ps(V v) : SV_Target {
    // Outside a Mac menu's rounded corners there is only shadow. Windows rounds its corners less, so carry the menu's own colour out to them.
    if (radius > 0) { float2 p = v.t / used * size, c = clamp(p, radius, size - radius), d = p - c; float n = length(d), m = radius - 1.5; if (n > m) v.t = (c + d / n * m) / size * used; }
    float y = (Y.Sample(S, min(v.t, used - texel * .5)) - 16 / 255.) * 255 / 219;
    float2 c = (C.Sample(S, min(v.t + float2(texel.x * .5, 0), used - texel)) - 128 / 255.) * 255 / 224;
    return float4(saturate(float3(y + 1.5748 * c.y, y - .1873 * c.x - .4681 * c.y, y + 1.8556 * c.x)), 1);
})";

struct Gpu {
    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> ps;
    ComPtr<ID3D11Buffer> cb;
    ComPtr<ID3D11SamplerState> smp;
    ComPtr<IDXGIFactory2> factory;
    std::mutex mx;

    Gpu() {
        ok(MFStartup(MF_VERSION, MFSTARTUP_LITE), "start Media Foundation");
        D3D_FEATURE_LEVEL lv[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1,
                                  D3D_FEATURE_LEVEL_10_0};
        auto create = [&](D3D_DRIVER_TYPE type) {
            return D3D11CreateDevice(nullptr, type, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, lv, 4, D3D11_SDK_VERSION,
                                     &dev, nullptr, &ctx);
        };
        // virtual machines and PCs without a proper graphics driver get Windows' own software drawing
        bool software = GetEnvironmentVariableA("PORTHOLE_SOFTWARE", nullptr, 0) != 0;
        if (software || FAILED(create(D3D_DRIVER_TYPE_HARDWARE)))
            ok(create(D3D_DRIVER_TYPE_WARP), "create graphics device");
        ComPtr<ID3D11Multithread> mt;
        ok(ctx.As(&mt), "multithread");
        mt->SetMultithreadProtected(TRUE);
        auto shader = [](const char* entry, const char* target) {
            ComPtr<ID3DBlob> b;
            ok(D3DCompile(kShader, strlen(kShader), nullptr, nullptr, nullptr, entry, target, 0, 0, &b, nullptr),
               "compile shader");
            return b;
        };
        auto v = shader("vs", "vs_4_0"), p = shader("ps", "ps_4_0");
        ok(dev->CreateVertexShader(v->GetBufferPointer(), v->GetBufferSize(), nullptr, &vs), "vertex shader");
        ok(dev->CreatePixelShader(p->GetBufferPointer(), p->GetBufferSize(), nullptr, &ps), "pixel shader");
        D3D11_BUFFER_DESC bd{32, D3D11_USAGE_DEFAULT, D3D11_BIND_CONSTANT_BUFFER, 0, 0, 0};
        ok(dev->CreateBuffer(&bd, nullptr, &cb), "constants");
        D3D11_SAMPLER_DESC sd{};
        sd.Filter = D3D11_FILTER_MIN_MAG_LINEAR_MIP_POINT;
        sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
        sd.MaxLOD = D3D11_FLOAT32_MAX;
        ok(dev->CreateSamplerState(&sd, &smp), "sampler");
        ComPtr<IDXGIDevice> dx;
        ok(dev.As(&dx), "dxgi device");
        ComPtr<IDXGIAdapter> ad;
        ok(dx->GetAdapter(&ad), "adapter");
        ok(ad->GetParent(IID_PPV_ARGS(&factory)), "dxgi factory");
    }
};

std::shared_ptr<Gpu> sharedGpu() {  // rebuilt if the driver restarts or the PC wakes up without it
    static std::mutex mx;
    static std::shared_ptr<Gpu> g;
    std::lock_guard lk(mx);
    if (!g || g->dev->GetDeviceRemovedReason() != S_OK) g = std::make_shared<Gpu>();
    return g;
}
}  // namespace

struct VideoView::Impl {
    std::shared_ptr<Gpu> gpu;
    ComPtr<IDXGISwapChain1> sc;
    ComPtr<IMFTransform> dec;
    ComPtr<ID3D11Texture2D> lumaTex, chromaTex;
    ComPtr<ID3D11ShaderResourceView> luma, chroma;
    DWORD outBytes = 0;
    int outW = 0, outH = 0;
    int scW = 0, scH = 0, texW = 0, texH = 0, picW = 0, picH = 0, decW = 0, decH = 0;
    int owed = 0 /* pictures the decoder still has to hand over */, looks = 0 /* times we have gone back for them */;
    COLORREF scBg = 0xFFFFFFFF;
    bool needKey = true;

    void openDecoder() {
        ok(CoCreateInstance(CLSID_CMSH264DecoderMFT, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dec)),
           "open H.264 decoder");
        ComPtr<IMFAttributes> at;
        ok(dec->GetAttributes(&at), "decoder attributes");
        at->SetUINT32(CODECAPI_AVLowLatencyMode, TRUE);
        // it starts 16 otherwise: no faster, twice the processor time (measured), and that for every window
        at->SetUINT32(CODECAPI_AVDecNumWorkerThreads, 4);
        ComPtr<IMFMediaType> t;
        ok(MFCreateMediaType(&t), "media type");
        t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        t->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_H264);
        t->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
        ok(dec->SetInputType(0, t.Get(), 0), "decoder input");
        pickOutput();
        ok(dec->ProcessMessage(MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0), "begin");
        ok(dec->ProcessMessage(MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0), "start");
        needKey = true;
    }

    void pickOutput() {
        for (DWORD i = 0;; i++) {
            ComPtr<IMFMediaType> t;
            ok(dec->GetOutputAvailableType(0, i, &t), "decoder has no NV12 output");
            GUID g{};
            t->GetGUID(MF_MT_SUBTYPE, &g);
            if (g != MFVideoFormat_NV12) continue;
            ok(dec->SetOutputType(0, t.Get(), 0), "decoder output");
            UINT32 w = 0, h = 0;
            MFGetAttributeSize(t.Get(), MF_MT_FRAME_SIZE, &w, &h);
            outW = w;
            outH = h;
            MFT_OUTPUT_STREAM_INFO si{};
            ok(dec->GetOutputStreamInfo(0, &si), "decoder output size");
            outBytes = std::max<DWORD>(si.cbSize, w * h * 3 / 2);
            return;
        }
    }

    void keep(IMFMediaBuffer* mb) {  // hand the decoded picture to the graphics card
        BYTE* p = nullptr;
        DWORD len = 0;
        ok(mb->Lock(&p, nullptr, &len), "frame buffer");

        struct Un {
            IMFMediaBuffer* b;

            ~Un() { b->Unlock(); }
        } un{mb};

        if (outW <= 0 || outH <= 0 || len < (DWORD)outW * outH * 3 / 2) throw HrError(E_FAIL, "short frame");
        std::lock_guard lk(gpu->mx);
        if (!lumaTex || texW != outW || texH != outH) {
            luma.Reset();
            chroma.Reset();
            D3D11_TEXTURE2D_DESC n{};
            n.Width = outW;
            n.Height = outH;
            n.MipLevels = n.ArraySize = 1;
            n.Format = DXGI_FORMAT_R8_UNORM;
            n.SampleDesc.Count = 1;
            n.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            ok(gpu->dev->CreateTexture2D(&n, nullptr, lumaTex.ReleaseAndGetAddressOf()), "picture texture");
            n.Width = outW / 2;
            n.Height = outH / 2;
            n.Format = DXGI_FORMAT_R8G8_UNORM;
            ok(gpu->dev->CreateTexture2D(&n, nullptr, chromaTex.ReleaseAndGetAddressOf()), "picture texture");
            ok(gpu->dev->CreateShaderResourceView(lumaTex.Get(), nullptr, &luma), "luma view");
            ok(gpu->dev->CreateShaderResourceView(chromaTex.Get(), nullptr, &chroma), "chroma view");
            texW = outW;
            texH = outH;
        }
        gpu->ctx->UpdateSubresource(lumaTex.Get(), 0, nullptr, p, outW, 0);
        gpu->ctx->UpdateSubresource(chromaTex.Get(), 0, nullptr, p + (size_t)outW * outH, outW, 0);
    }

    int drain() {
        int got = 0;
        for (;;) {
            ComPtr<IMFSample> f;
            ComPtr<IMFMediaBuffer> mb;
            ok(MFCreateSample(&f), "sample");
            ok(MFCreateAlignedMemoryBuffer(std::max<DWORD>(outBytes, 1), MF_16_BYTE_ALIGNMENT, &mb), "buffer");
            f->AddBuffer(mb.Get());
            MFT_OUTPUT_DATA_BUFFER o{};
            o.pSample = f.Get();
            DWORD st = 0;
            HRESULT hr = dec->ProcessOutput(0, 1, &o, &st);
            if (o.pEvents) o.pEvents->Release();
            if (hr == MF_E_TRANSFORM_NEED_MORE_INPUT) return got;
            if (hr == MF_E_TRANSFORM_STREAM_CHANGE) {
                pickOutput();
                continue;
            }
            ok(hr, "decode");
            keep(mb.Get());
            got++;
            if (owed > 0) owed--;
            looks = 0;
            picW = decW;
            picH = decH;
        }
    }

    bool decode(const VideoPacket& p) {
        // A new size gets a new decoder.
        if (dec && p.key && (p.w != decW || p.h != decH)) dec.Reset();
        if (!dec) {
            openDecoder();
            decW = p.w;
            decH = p.h;
            owed = looks = 0;
        }
        if (needKey && !p.key) return false;
        Bytes fixed;
        if (p.key) fixed = sps::fixKeyframe(p.data);
        const Bytes& data = p.key ? fixed : p.data;
        ComPtr<IMFMediaBuffer> b;
        ok(MFCreateMemoryBuffer((DWORD)data.size(), &b), "buffer");
        BYTE* m = nullptr;
        ok(b->Lock(&m, nullptr, nullptr), "lock");
        memcpy(m, data.data(), data.size());
        b->Unlock();
        b->SetCurrentLength((DWORD)data.size());
        ComPtr<IMFSample> s;
        ok(MFCreateSample(&s), "sample");
        s->AddBuffer(b.Get());
        s->SetSampleTime((LONGLONG)p.timeUs * 10);
        s->SetSampleDuration(166666);
        bool got = false;
        HRESULT hr = dec->ProcessInput(0, s.Get(), 0);
        if (hr == MF_E_NOTACCEPTING) {
            got = drain() > 0;
            hr = dec->ProcessInput(0, s.Get(), 0);
        }
        ok(hr, "feed decoder");
        needKey = false;
        owed++;
        if (drain()) got = true;
        return got;
    }

    // The decoder works on other threads and is occasionally a moment late, so go back until every picture is out.
    bool collect() {
        if (drain()) return true;
        if (++looks > 50) {
            if (picW == 0) throw HrError(E_FAIL, "decoder kept the picture");
            note("decoder is holding pictures back");
            owed = looks = 0;
        }
        return false;
    }

    void present(HWND hwnd, int cw, int ch, RectI dst, COLORREF bg, float radius) {
        if (cw <= 0 || ch <= 0) return;
        if (!sc) {
            DXGI_SWAP_CHAIN_DESC1 d{};
            d.Width = cw;
            d.Height = ch;
            d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            d.SampleDesc.Count = 1;
            d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
            d.BufferCount = 2;
            d.Scaling = DXGI_SCALING_NONE;
            d.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
            d.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
            ok(gpu->factory->CreateSwapChainForHwnd(gpu->dev.Get(), hwnd, &d, nullptr, nullptr, &sc),
               "create swap chain");
            gpu->factory->MakeWindowAssociation(hwnd, DXGI_MWA_NO_WINDOW_CHANGES | DXGI_MWA_NO_ALT_ENTER);
            scW = cw;
            scH = ch;
        } else if (scW != cw || scH != ch) {
            ok(sc->ResizeBuffers(0, cw, ch, DXGI_FORMAT_UNKNOWN, 0), "resize");
            scW = cw;
            scH = ch;
        }
        float c[4] = {GetRValue(bg) / 255.f, GetGValue(bg) / 255.f, GetBValue(bg) / 255.f, 1};
        if (scBg != bg) {
            DXGI_RGBA r{c[0], c[1], c[2], 1};
            sc->SetBackgroundColor(&r);
            scBg = bg;
        }
        std::lock_guard lk(gpu->mx);
        auto x = gpu->ctx.Get();
        ComPtr<ID3D11Texture2D> back;
        ok(sc->GetBuffer(0, IID_PPV_ARGS(&back)), "back buffer");
        ComPtr<ID3D11RenderTargetView> rt;
        ok(gpu->dev->CreateRenderTargetView(back.Get(), nullptr, &rt), "target");
        x->ClearRenderTargetView(rt.Get(), c);
        if (luma && picW > 0 && dst.w > 0 && dst.h > 0) {
            float k[8] = {(float)picW / texW,
                          (float)picH / texH,
                          1.f / texW,
                          1.f / texH,
                          (float)dst.w,
                          (float)dst.h,
                          std::min(radius, std::min(dst.w, dst.h) / 2.f),
                          0};
            x->UpdateSubresource(gpu->cb.Get(), 0, nullptr, k, 0, 0);
            D3D11_VIEWPORT vp{(float)dst.x, (float)dst.y, (float)dst.w, (float)dst.h, 0, 1};
            ID3D11ShaderResourceView* v[2] = {luma.Get(), chroma.Get()};
            ID3D11ShaderResourceView* none[2] = {};
            x->OMSetRenderTargets(1, rt.GetAddressOf(), nullptr);
            x->RSSetViewports(1, &vp);
            x->IASetInputLayout(nullptr);
            x->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
            x->VSSetShader(gpu->vs.Get(), nullptr, 0);
            x->PSSetShader(gpu->ps.Get(), nullptr, 0);
            x->VSSetConstantBuffers(0, 1, gpu->cb.GetAddressOf());
            x->PSSetConstantBuffers(0, 1, gpu->cb.GetAddressOf());
            x->PSSetSamplers(0, 1, gpu->smp.GetAddressOf());
            x->PSSetShaderResources(0, 2, v);
            x->Draw(4, 0);
            x->PSSetShaderResources(0, 2, none);
        }
        ID3D11RenderTargetView* off = nullptr;
        x->OMSetRenderTargets(1, &off, nullptr);
        HRESULT hr = sc->Present(0, 0);
        if (hr != DXGI_STATUS_OCCLUDED) ok(hr, "present");
    }
};

VideoView::VideoView(HWND h, std::function<void()> nk, std::function<void()> ff)
    : d_(new Impl), hwnd_(h), needKey_(std::move(nk)), first_(std::move(ff)) {
    th_ = std::thread([this] { run(); });
}

VideoView::~VideoView() {
    {
        std::lock_guard lk(mx_);
        stop_ = true;
    }
    cv_.notify_all();
    if (th_.joinable()) th_.join();
}

void VideoView::push(VideoPacket p) {
    // two seconds behind: start again from a keyframe
    {
        std::lock_guard lk(mx_);
        if (p.key)
            q_.clear();
        else if (q_.size() >= 120) {
            q_.clear();
            gap_ = true;
        }
        q_.push_back(std::move(p));
    }
    cv_.notify_one();
}

void VideoView::layout(int cw, int ch, RectI r, COLORREF bg, float radius) {
    {
        std::lock_guard lk(mx_);
        cw_ = cw;
        ch_ = ch;
        dest_ = r;
        bg_ = bg;
        radius_ = radius;
        dirty_ = true;
    }
    cv_.notify_one();
}

void VideoView::run() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    // hungry: cannot show anything until a keyframe comes
    ULONGLONG lastAsk = 0;
    int failures = 0;
    bool hungry = false;
    auto ask = [&] {
        if (GetTickCount64() - lastAsk >= 300) {
            lastAsk = GetTickCount64();
            needKey_();
        }
    };
    for (;;) {
        std::deque<VideoPacket> work;
        bool redraw, gap;
        int cw, ch;
        RectI r;
        COLORREF bg;
        float radius;
        {
            std::unique_lock lk(mx_);
            auto ready = [&] { return stop_ || dirty_ || !q_.empty(); };
            if (d_->owed)
                cv_.wait_for(lk, std::chrono::milliseconds(2), ready);
            else if (!hungry)
                cv_.wait(lk, ready);
            else if (!cv_.wait_for(lk, std::chrono::milliseconds(300), ready)) {
                lk.unlock();
                ask();
                continue;
            }
            if (stop_) break;
            work.swap(q_);
            gap = std::exchange(gap_, false);
            redraw = dirty_;
            dirty_ = false;
            cw = cw_;
            ch = ch_;
            r = dest_;
            bg = bg_;
            radius = radius_;
        }
        try {
            auto g = sharedGpu();
            if (d_->gpu != g) {
                d_ = std::make_unique<Impl>();
                d_->gpu = g;
            }
            bool fresh = false, skipped = false;
            if (gap) d_->needKey = true;
            LARGE_INTEGER t0, t1, hz;
            QueryPerformanceFrequency(&hz);
            QueryPerformanceCounter(&t0);
            for (auto& p : work) {
                if (d_->needKey && !p.key) skipped = true;
                if (d_->decode(p)) fresh = true;
                if (!d_->needKey && d_->owed) note("TIMING picture is late");
            }
            if (work.empty() && d_->owed) {
                fresh = d_->collect();
                if (fresh)
                    note("TIMING late picture collected");
                else if (!redraw)
                    continue;
            }
            if (!work.empty()) hungry = skipped && d_->needKey;
            if (hungry) ask();
            d_->present(hwnd_, cw, ch, r, bg, radius);
            failures = 0;
            QueryPerformanceCounter(&t1);
            if (fresh) {
                busyUs_ += (t1.QuadPart - t0.QuadPart) * 1000000 / hz.QuadPart;
                if (shown_ % 120 == 119) {
                    char b[80];
                    snprintf(b, 80, "TIMING %dx%d avg %.2f ms", d_->picW, d_->picH, busyUs_ / 120000.0);
                    note(b);
                    busyUs_ = 0;
                }
            }
            if (fresh && shown_++ == 0) first_();
            // broken stream or lost graphics card: start clean from a keyframe
        } catch (std::exception& e) {
            note(e.what());
            d_ = std::make_unique<Impl>();
            if (++failures > 5) Sleep(500);
            hungry = true;
            ask();
        }
    }
    d_.reset();
    CoUninitialize();
}
