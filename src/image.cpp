#include "image.h"

#include <shellapi.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>
#include <thread>

using Microsoft::WRL::ComPtr;

namespace {

void Check(HRESULT hr, const char* what) {
    if (FAILED(hr)) throw std::runtime_error(std::string("Image error: ") + what);
}

ComPtr<IWICImagingFactory> Factory() {
    ComPtr<IWICImagingFactory> f;
    Check(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&f)), "WIC factory");
    return f;
}

constexpr UINT kMaxSide = 12000;

Image FromSource(IWICImagingFactory* f, IWICBitmapSource* src) {
    ComPtr<IWICFormatConverter> conv;
    Check(f->CreateFormatConverter(&conv), "converter");
    Check(conv->Initialize(src, GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0,
                           WICBitmapPaletteTypeCustom), "pixel format");
    UINT w = 0, h = 0;
    Check(conv->GetSize(&w, &h), "size");
    if (!w || !h || w > kMaxSide || h > kMaxSide) throw std::runtime_error("Unsupported image dimensions");
    Image img(static_cast<int>(w), static_cast<int>(h));
    Check(conv->CopyPixels(nullptr, w * 4, static_cast<UINT>(img.px.size()), img.px.data()), "decode");
    // Flatten transparency onto white.
    for (size_t i = 0; i < img.px.size(); i += 4) {
        const int a = img.px[i + 3];
        if (a == 255) continue;
        for (int c = 0; c < 3; ++c) img.px[i + c] = uint8_t((img.px[i + c] * a + 255 * (255 - a)) / 255);
        img.px[i + 3] = 255;
    }
    return img;
}

WICBitmapTransformOptions Orientation(IWICBitmapFrameDecode* frame) {
    ComPtr<IWICMetadataQueryReader> reader;
    if (FAILED(frame->GetMetadataQueryReader(&reader))) return WICBitmapTransformRotate0;
    PROPVARIANT v;
    PropVariantInit(&v);
    USHORT o = 1;
    if (SUCCEEDED(reader->GetMetadataByName(L"/app1/ifd/{ushort=274}", &v)) && v.vt == VT_UI2) o = v.uiVal;
    PropVariantClear(&v);
    auto combine = [](int a, int b) { return static_cast<WICBitmapTransformOptions>(a | b); };
    switch (o) {
        case 2: return WICBitmapTransformFlipHorizontal;
        case 3: return WICBitmapTransformRotate180;
        case 4: return WICBitmapTransformFlipVertical;
        case 5: return combine(WICBitmapTransformRotate270, WICBitmapTransformFlipHorizontal);
        case 6: return WICBitmapTransformRotate90;
        case 7: return combine(WICBitmapTransformRotate90, WICBitmapTransformFlipHorizontal);
        case 8: return WICBitmapTransformRotate270;
        default: return WICBitmapTransformRotate0;
    }
}

float Lanczos3(float x) {
    x = std::fabs(x);
    if (x < 1e-6f) return 1.f;
    if (x >= 3.f) return 0.f;
    const float p = 3.14159265f * x;
    return 3.f * std::sin(p) * std::sin(p / 3.f) / (p * p);
}

struct Taps {
    int first;
    std::vector<float> w;
};

std::vector<Taps> MakeTaps(int in, int out) {
    std::vector<Taps> taps(out);
    const float scale = float(in) / out;
    const float support = 3.f * std::max(1.f, scale);
    for (int i = 0; i < out; ++i) {
        const float centre = (i + 0.5f) * scale - 0.5f;
        const int lo = int(std::ceil(centre - support)), hi = int(std::floor(centre + support));
        float sum = 0;
        taps[i].first = lo;
        for (int j = lo; j <= hi; ++j) {
            const float v = Lanczos3((j - centre) / std::max(1.f, scale));
            taps[i].w.push_back(v);
            sum += v;
        }
        for (float& v : taps[i].w) v /= sum;
    }
    return taps;
}

template <class F>
void ParallelRows(int rows, F fn) {
    const int n = std::max(1, int(std::thread::hardware_concurrency()));
    std::vector<std::thread> threads;
    for (int t = 0; t < n; ++t)
        threads.emplace_back([=] {
            for (int y = t; y < rows; y += n) fn(y);
        });
    for (auto& t : threads) t.join();
}

}  // namespace

Image LoadImageFile(const std::wstring& path) {
    auto f = Factory();
    ComPtr<IWICBitmapDecoder> dec;
    Check(f->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &dec),
          "cannot open file (unsupported format?)");
    ComPtr<IWICBitmapFrameDecode> frame;
    Check(dec->GetFrame(0, &frame), "frame");
    const auto orient = Orientation(frame.Get());
    if (orient == WICBitmapTransformRotate0) return FromSource(f.Get(), frame.Get());
    // Rotation needs random access, so decode into a bitmap first.
    ComPtr<IWICBitmap> cached;
    Check(f->CreateBitmapFromSource(frame.Get(), WICBitmapCacheOnLoad, &cached), "cache");
    ComPtr<IWICBitmapFlipRotator> rot;
    Check(f->CreateBitmapFlipRotator(&rot), "rotator");
    Check(rot->Initialize(cached.Get(), orient), "rotate");
    return FromSource(f.Get(), rot.Get());
}

void SaveImageFile(const Image& img, const std::wstring& path) {
    std::wstring ext = path.substr(path.find_last_of(L'.') + 1);
    for (auto& c : ext) c = static_cast<wchar_t>(towlower(c));
    const bool jpg = ext == L"jpg" || ext == L"jpeg";

    auto f = Factory();
    ComPtr<IWICStream> stream;
    Check(f->CreateStream(&stream), "stream");
    Check(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE), "cannot write file");
    ComPtr<IWICBitmapEncoder> enc;
    Check(f->CreateEncoder(jpg ? GUID_ContainerFormatJpeg : GUID_ContainerFormatPng, nullptr, &enc), "encoder");
    Check(enc->Initialize(stream.Get(), WICBitmapEncoderNoCache), "encoder init");
    ComPtr<IWICBitmapFrameEncode> frame;
    ComPtr<IPropertyBag2> props;
    Check(enc->CreateNewFrame(&frame, &props), "frame");
    if (jpg) {
        PROPBAG2 option{};
        option.pstrName = const_cast<LPOLESTR>(L"ImageQuality");
        VARIANT v;
        VariantInit(&v);
        v.vt = VT_R4;
        v.fltVal = 0.95f;
        props->Write(1, &option, &v);
    }
    Check(frame->Initialize(props.Get()), "frame init");
    Check(frame->SetSize(img.w, img.h), "size");
    WICPixelFormatGUID fmt = GUID_WICPixelFormat24bppBGR;
    Check(frame->SetPixelFormat(&fmt), "format");
    std::vector<uint8_t> row(size_t(img.w) * 3);
    for (int y = 0; y < img.h; ++y) {
        const uint8_t* s = img.at(0, y);
        for (int x = 0; x < img.w; ++x) memcpy(&row[size_t(x) * 3], s + size_t(x) * 4, 3);
        Check(frame->WritePixels(1, UINT(row.size()), UINT(row.size()), row.data()), "write");
    }
    Check(frame->Commit(), "commit");
    Check(enc->Commit(), "commit");
}

Image ImageFromClipboard(HWND owner) {
    if (!OpenClipboard(owner)) return {};
    struct Closer { ~Closer() { CloseClipboard(); } } closer;
    if (HANDLE drop = GetClipboardData(CF_HDROP)) {
        wchar_t path[MAX_PATH];
        if (DragQueryFileW(static_cast<HDROP>(drop), 0, path, MAX_PATH)) return LoadImageFile(path);
    }
    if (HBITMAP bmp = static_cast<HBITMAP>(GetClipboardData(CF_BITMAP))) {
        auto f = Factory();
        ComPtr<IWICBitmap> wic;
        Check(f->CreateBitmapFromHBITMAP(bmp, nullptr, WICBitmapIgnoreAlpha, &wic), "clipboard bitmap");
        Image img = FromSource(f.Get(), wic.Get());
        for (size_t i = 3; i < img.px.size(); i += 4) img.px[i] = 255;
        return img;
    }
    return {};
}

Image ResizeLanczos(const Image& src, int w, int h) {
    const auto tx = MakeTaps(src.w, w), ty = MakeTaps(src.h, h);
    std::vector<float> tmp(size_t(w) * src.h * 3);
    ParallelRows(src.h, [&](int y) {
        for (int x = 0; x < w; ++x) {
            float acc[3] = {};
            for (size_t k = 0; k < tx[x].w.size(); ++k) {
                const uint8_t* p = src.at(std::clamp(tx[x].first + int(k), 0, src.w - 1), y);
                for (int c = 0; c < 3; ++c) acc[c] += tx[x].w[k] * p[c];
            }
            for (int c = 0; c < 3; ++c) tmp[(size_t(y) * w + x) * 3 + c] = acc[c];
        }
    });
    Image out(w, h);
    ParallelRows(h, [&](int y) {
        for (int x = 0; x < w; ++x) {
            float acc[3] = {};
            for (size_t k = 0; k < ty[y].w.size(); ++k) {
                const int sy = std::clamp(ty[y].first + int(k), 0, src.h - 1);
                for (int c = 0; c < 3; ++c) acc[c] += ty[y].w[k] * tmp[(size_t(sy) * w + x) * 3 + c];
            }
            for (int c = 0; c < 3; ++c) out.at(x, y)[c] = uint8_t(std::clamp(acc[c] + 0.5f, 0.f, 255.f));
        }
    });
    return out;
}

void SampleBilinear(const Image& img, float x, float y, float out[3]) {
    x = std::clamp(x, 0.f, float(img.w - 1));
    y = std::clamp(y, 0.f, float(img.h - 1));
    const int x0 = int(x), y0 = int(y);
    const int x1 = std::min(x0 + 1, img.w - 1), y1 = std::min(y0 + 1, img.h - 1);
    const float fx = x - x0, fy = y - y0;
    const uint8_t *a = img.at(x0, y0), *b = img.at(x1, y0), *c = img.at(x0, y1), *d = img.at(x1, y1);
    for (int i = 0; i < 3; ++i)
        out[i] = (a[i] * (1 - fx) + b[i] * fx) * (1 - fy) + (c[i] * (1 - fx) + d[i] * fx) * fy;
}
