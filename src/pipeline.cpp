#include "pipeline.h"

#include <dxgi.h>
#include <wrl/client.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <stdexcept>

#include <dml_provider_factory.h>
#include <onnxruntime_cxx_api.h>

namespace {

constexpr int kScale = 4;
constexpr int kMaxInputPixels = 2048 * 2048;  // 4x of this is already 67 MP
constexpr int kDetSize = 640;
constexpr int kFaceSize = 512;

// Index of the hardware adapter with the most video memory, or -1.
int BestAdapter() {
    Microsoft::WRL::ComPtr<IDXGIFactory1> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return -1;
    int best = -1;
    SIZE_T memory = 0;
    Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
    for (UINT i = 0; factory->EnumAdapters1(i, adapter.ReleaseAndGetAddressOf()) != DXGI_ERROR_NOT_FOUND; ++i) {
        DXGI_ADAPTER_DESC1 d{};
        adapter->GetDesc1(&d);
        if (d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) continue;
        if (best < 0 || d.DedicatedVideoMemory > memory) {
            best = int(i);
            memory = d.DedicatedVideoMemory;
        }
    }
    return best;
}

struct Model {
    std::unique_ptr<Ort::Session> session;
    std::vector<std::string> inputs, outputs;

    // Runs a single NCHW float input and returns every output.
    std::vector<Ort::Value> Run(std::vector<float>& data, int h, int w) {
        const std::array<int64_t, 4> shape{1, 3, h, w};
        auto mem = Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
        Ort::Value in = Ort::Value::CreateTensor<float>(mem, data.data(), data.size(), shape.data(), shape.size());
        const char* inName = inputs[0].c_str();
        std::vector<const char*> outNames;
        for (auto& n : outputs) outNames.push_back(n.c_str());
        return session->Run(Ort::RunOptions{nullptr}, &inName, &in, 1, outNames.data(), outNames.size());
    }
};

// Least-squares similarity transform mapping src points onto dst points.
void FitSimilarity(const float src[5][2], const float dst[5][2], Face& f) {
    float sx = 0, sy = 0, dx = 0, dy = 0;
    for (int i = 0; i < 5; ++i) {
        sx += src[i][0] / 5, sy += src[i][1] / 5;
        dx += dst[i][0] / 5, dy += dst[i][1] / 5;
    }
    float num_a = 0, num_b = 0, den = 0;
    for (int i = 0; i < 5; ++i) {
        const float px = src[i][0] - sx, py = src[i][1] - sy;
        const float qx = dst[i][0] - dx, qy = dst[i][1] - dy;
        num_a += px * qx + py * qy;
        num_b += px * qy - py * qx;
        den += px * px + py * py;
    }
    den = std::max(den, 1e-6f);
    f.a = num_a / den;
    f.b = num_b / den;
    f.tx = dx - (f.a * sx - f.b * sy);
    f.ty = dy - (f.b * sx + f.a * sy);
}

// Aligned 512x512 crop; supersamples when the face is larger than the template.
Image AlignFace(const Image& img, const Face& f) {
    Image out(kFaceSize, kFaceSize);
    const float s2 = std::max(f.a * f.a + f.b * f.b, 1e-8f);
    const int ss = std::clamp(int(std::ceil(1.f / std::sqrt(s2))), 1, 4);
    for (int v = 0; v < kFaceSize; ++v)
        for (int u = 0; u < kFaceSize; ++u) {
            float acc[3] = {};
            for (int j = 0; j < ss; ++j)
                for (int i = 0; i < ss; ++i) {
                    const float du = u + (i + 0.5f) / ss - 0.5f - f.tx;
                    const float dv = v + (j + 0.5f) / ss - 0.5f - f.ty;
                    float p[3];
                    SampleBilinear(img, (f.a * du + f.b * dv) / s2, (-f.b * du + f.a * dv) / s2, p);
                    for (int c = 0; c < 3; ++c) acc[c] += p[c];
                }
            for (int c = 0; c < 3; ++c) out.at(u, v)[c] = uint8_t(acc[c] / (ss * ss) + 0.5f);
        }
    return out;
}

// BGRA region -> planar RGB floats, edge-clamped, value = pixel * mul + add.
std::vector<float> ToTensor(const Image& img, int x0, int y0, int w, int h, float mul, float add) {
    std::vector<float> t(size_t(w) * h * 3);
    const size_t plane = size_t(w) * h;
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const uint8_t* p = img.at(std::clamp(x0 + x, 0, img.w - 1), std::clamp(y0 + y, 0, img.h - 1));
            for (int c = 0; c < 3; ++c) t[plane * c + size_t(y) * w + x] = p[2 - c] * mul + add;
        }
    return t;
}

uint8_t Byte(float v) { return uint8_t(std::clamp(v + 0.5f, 0.f, 255.f)); }

}  // namespace

struct Pipeline::Impl {
    Ort::Env env{ORT_LOGGING_LEVEL_ERROR, "FaceRestore"};
    std::wstring dir;
    int adapter = -1;
    Model detector, gfpgan, esrgan;

    Model Load(const wchar_t* file, bool gpu) {
        const std::wstring path = dir + L"\\" + file;
        if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES)
            throw std::runtime_error("A model file is missing. Run build.bat to download the models.");
        Ort::SessionOptions opt;
        opt.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
        if (gpu) {
            opt.DisableMemPattern();
            opt.SetExecutionMode(ORT_SEQUENTIAL);
            Ort::ThrowOnError(OrtSessionOptionsAppendExecutionProvider_DML(opt, adapter));
        }
        Model m;
        m.session = std::make_unique<Ort::Session>(env, path.c_str(), opt);
        Ort::AllocatorWithDefaultOptions alloc;
        for (size_t i = 0; i < m.session->GetInputCount(); ++i)
            m.inputs.push_back(m.session->GetInputNameAllocated(i, alloc).get());
        for (size_t i = 0; i < m.session->GetOutputCount(); ++i)
            m.outputs.push_back(m.session->GetOutputNameAllocated(i, alloc).get());
        return m;
    }

    // 4x Real-ESRGAN over overlapping tiles; only each tile's centre is kept.
    Image Upscale(const Image& in, const Progress& progress, const std::atomic<bool>& cancel) {
        if (!esrgan.session) esrgan = Load(L"real_esrgan_x4.onnx", true);
        const auto shape = esrgan.session->GetInputTypeInfo(0).GetTensorTypeAndShapeInfo().GetShape();
        const int tile = shape.size() == 4 && shape[3] > 0 ? int(shape[3]) : 256;
        const int pad = std::max(8, tile / 16), core = tile - 2 * pad;
        const int nx = (in.w + core - 1) / core, ny = (in.h + core - 1) / core;
        Image out(in.w * kScale, in.h * kScale);
        for (int ty = 0; ty < ny; ++ty)
            for (int tx = 0; tx < nx; ++tx) {
                if (cancel) throw Cancelled{};
                const int done = ty * nx + tx;
                progress(L"Real-ESRGAN: tile " + std::to_wstring(done + 1) + L" / " + std::to_wstring(nx * ny),
                         10 + done * 60 / (nx * ny));
                const int cx = tx * core, cy = ty * core;
                auto data = ToTensor(in, cx - pad, cy - pad, tile, tile, 1.f / 255, 0);
                auto result = esrgan.Run(data, tile, tile);
                const float* o = result[0].GetTensorData<float>();
                const int os = tile * kScale;
                const size_t plane = size_t(os) * os;
                const int wEnd = std::min(core, in.w - cx) * kScale, hEnd = std::min(core, in.h - cy) * kScale;
                for (int y = 0; y < hEnd; ++y)
                    for (int x = 0; x < wEnd; ++x) {
                        const size_t i = size_t(y + pad * kScale) * os + x + pad * kScale;
                        uint8_t* p = out.at(cx * kScale + x, cy * kScale + y);
                        for (int c = 0; c < 3; ++c) p[2 - c] = Byte(o[plane * c + i] * 255);
                    }
            }
        return out;
    }

    Image Restore(const Image& aligned) {
        auto data = ToTensor(aligned, 0, 0, kFaceSize, kFaceSize, 2.f / 255, -1.f);
        auto result = gfpgan.Run(data, kFaceSize, kFaceSize);
        const float* o = result[0].GetTensorData<float>();
        const size_t plane = size_t(kFaceSize) * kFaceSize;
        Image out(kFaceSize, kFaceSize);
        for (size_t i = 0; i < plane; ++i)
            for (int c = 0; c < 3; ++c) out.px[i * 4 + 2 - c] = Byte((o[plane * c + i] + 1) * 127.5f);
        return out;
    }
};

Pipeline::Pipeline(std::wstring modelDir, bool forceCpu) : impl_(std::make_unique<Impl>()) {
    impl_->dir = std::move(modelDir);
    impl_->adapter = forceCpu ? -1 : BestAdapter();
}

Pipeline::~Pipeline() = default;

bool Pipeline::HasGpu() const { return impl_->adapter >= 0; }

std::vector<Face> Pipeline::Detect(const Image& img) {
    Model& m = impl_->detector;
    if (!m.session) m = impl_->Load(L"yunet.onnx", false);

    const float scale = std::min(1.f, float(kDetSize) / std::max(img.w, img.h));
    Image reduced = scale < 1 ? ResizeLanczos(img, std::max(1, int(img.w * scale)), std::max(1, int(img.h * scale)))
                            : img;
    // YuNet takes BGR 0..255 on a fixed 640x640 canvas; pad with black.
    std::vector<float> data(size_t(kDetSize) * kDetSize * 3, 0.f);
    for (int y = 0; y < reduced.h; ++y)
        for (int x = 0; x < reduced.w; ++x)
            for (int c = 0; c < 3; ++c) data[(size_t(c) * kDetSize + y) * kDetSize + x] = reduced.at(x, y)[c];
    auto out = m.Run(data, kDetSize, kDetSize);
    auto get = [&](const std::string& name) -> const float* {
        for (size_t i = 0; i < m.outputs.size(); ++i)
            if (m.outputs[i] == name) return out[i].GetTensorData<float>();
        throw std::runtime_error("Unexpected face detector model");
    };

    std::vector<Face> found;
    for (int stride : {8, 16, 32}) {
        const std::string s = std::to_string(stride);
        const float *cls = get("cls_" + s), *obj = get("obj_" + s), *box = get("bbox_" + s), *kps = get("kps_" + s);
        const int n = kDetSize / stride;
        for (int i = 0; i < n * n; ++i) {
            const float score = std::sqrt(std::clamp(cls[i], 0.f, 1.f) * std::clamp(obj[i], 0.f, 1.f));
            if (score < 0.6f) continue;
            const float col = float(i % n), row = float(i / n);
            Face f;
            f.score = score;
            f.w = std::exp(box[i * 4 + 2]) * stride / scale;
            f.h = std::exp(box[i * 4 + 3]) * stride / scale;
            f.x = (col + box[i * 4]) * stride / scale - f.w / 2;
            f.y = (row + box[i * 4 + 1]) * stride / scale - f.h / 2;
            for (int k = 0; k < 5; ++k) {
                f.lm[k][0] = (kps[i * 10 + 2 * k] + col) * stride / scale;
                f.lm[k][1] = (kps[i * 10 + 2 * k + 1] + row) * stride / scale;
            }
            found.push_back(std::move(f));
        }
    }
    // Non-maximum suppression.
    std::sort(found.begin(), found.end(), [](const Face& a, const Face& b) { return a.score > b.score; });
    std::vector<Face> faces;
    for (auto& f : found) {
        const bool overlaps = std::any_of(faces.begin(), faces.end(), [&](const Face& k) {
            const float iw = std::max(0.f, std::min(f.x + f.w, k.x + k.w) - std::max(f.x, k.x));
            const float ih = std::max(0.f, std::min(f.y + f.h, k.y + k.h) - std::max(f.y, k.y));
            return iw * ih / (f.w * f.h + k.w * k.h - iw * ih) > 0.3f;
        });
        if (!overlaps) faces.push_back(std::move(f));
    }
    std::sort(faces.begin(), faces.end(), [](const Face& a, const Face& b) { return a.x < b.x; });
    return faces;
}

Result Pipeline::Enhance(const Image& photo, const Progress& progress, const std::atomic<bool>& cancel) {
    Result r;
    r.input = photo;
    if (int64_t(photo.w) * photo.h > kMaxInputPixels) {
        const double k = std::sqrt(double(kMaxInputPixels) / (double(photo.w) * photo.h));
        r.input = ResizeLanczos(photo, int(photo.w * k), int(photo.h * k));
        r.notes += L"Large photo reduced to " + std::to_wstring(r.input.w) + L"x" + std::to_wstring(r.input.h) +
                   L" before processing. ";
    }

    progress(L"Detecting faces...", 2);
    r.faces = Detect(r.input);

    bool upscaled = false;
    if (HasGpu()) {
        try {
            r.upscaled = impl_->Upscale(r.input, progress, cancel);
            upscaled = true;
            r.notes += L"Upscaled with Real-ESRGAN (DirectML GPU). ";
        } catch (const Ort::Exception&) {
            impl_->esrgan = {};
        }
    }
    if (!upscaled) {
        progress(L"No usable GPU: Lanczos resample...", 40);
        r.upscaled = ResizeLanczos(r.input, r.input.w * kScale, r.input.h * kScale);
        r.notes += L"No usable DirectML GPU: background is a plain Lanczos resample, NOT Real-ESRGAN. ";
    }
    // Free GPU memory before the face model is used.
    impl_->esrgan = {};

    // Standard FFHQ five-point template at 512x512.
    static const float kTemplate[5][2] = {{192.98138f, 239.94708f}, {318.90277f, 240.1936f},
                                          {256.63416f, 314.01935f}, {201.26117f, 371.41043f},
                                          {313.08905f, 371.15118f}};
    bool gpu = HasGpu();
    for (size_t i = 0; i < r.faces.size(); ++i) {
        if (cancel) throw Cancelled{};
        progress(L"GFPGAN: face " + std::to_wstring(i + 1) + L" / " + std::to_wstring(r.faces.size()),
                 70 + int(i * 28 / r.faces.size()));
        Face& f = r.faces[i];
        FitSimilarity(f.lm, kTemplate, f);
        const Image aligned = AlignFace(r.input, f);
        if (!impl_->gfpgan.session) {
            try {
                impl_->gfpgan = impl_->Load(L"gfpgan_1.4.onnx", gpu);
            } catch (const Ort::Exception&) {
                if (!gpu) throw;
                gpu = false;
                impl_->gfpgan = impl_->Load(L"gfpgan_1.4.onnx", false);
            }
        }
        try {
            f.restored = impl_->Restore(aligned);
        } catch (const Ort::Exception&) {
            if (!gpu) throw;
            gpu = false;
            impl_->gfpgan = impl_->Load(L"gfpgan_1.4.onnx", false);
            f.restored = impl_->Restore(aligned);
        }
    }
    impl_->gfpgan = {};
    if (r.faces.empty()) r.notes += L"No faces found.";
    else r.notes += std::to_wstring(r.faces.size()) + L" face(s) restored with GFPGAN v1.4" +
                    (gpu ? L"." : L" (on CPU).");
    progress(L"Done", 100);
    return r;
}

Image Composite(const Result& r) {
    Image out = r.upscaled;
    for (const Face& f : r.faces) {
        if (f.restored.empty() || f.strength <= 0) continue;
        const float s2 = std::max(f.a * f.a + f.b * f.b, 1e-8f);
        // Output-space bounding box of the template square.
        float minX = 1e9f, minY = 1e9f, maxX = -1e9f, maxY = -1e9f;
        for (int k = 0; k < 4; ++k) {
            const float du = ((k & 1) ? kFaceSize : 0) - f.tx, dv = ((k & 2) ? kFaceSize : 0) - f.ty;
            const float x = (f.a * du + f.b * dv) / s2 * kScale, y = (-f.b * du + f.a * dv) / s2 * kScale;
            minX = std::min(minX, x), maxX = std::max(maxX, x);
            minY = std::min(minY, y), maxY = std::max(maxY, y);
        }
        const int x0 = std::max(0, int(minX)), x1 = std::min(out.w, int(maxX) + 2);
        const int y0 = std::max(0, int(minY)), y1 = std::min(out.h, int(maxY) + 2);
        // Large outputs shrink the 512 face less; supersample when it shrinks.
        const int ss = std::clamp(int(std::ceil(std::sqrt(s2) / kScale)), 1, 3);
        for (int y = y0; y < y1; ++y)
            for (int x = x0; x < x1; ++x) {
                const float ix = (x + 0.5f) / kScale - 0.5f, iy = (y + 0.5f) / kScale - 0.5f;
                const float u = f.a * ix - f.b * iy + f.tx, v = f.b * ix + f.a * iy + f.ty;
                const float edge = std::min({u, v, kFaceSize - 1 - u, kFaceSize - 1 - v});
                if (edge <= 8) continue;
                float t = std::min(1.f, (edge - 8) / 56.f);
                t = t * t * (3 - 2 * t);
                const float alpha = t * f.strength;
                float acc[3] = {};
                for (int j = 0; j < ss; ++j)
                    for (int i = 0; i < ss; ++i) {
                        const float ox = (x + (i + 0.5f) / ss) / kScale - 0.5f;
                        const float oy = (y + (j + 0.5f) / ss) / kScale - 0.5f;
                        float p[3];
                        SampleBilinear(f.restored, f.a * ox - f.b * oy + f.tx, f.b * ox + f.a * oy + f.ty, p);
                        for (int c = 0; c < 3; ++c) acc[c] += p[c];
                    }
                uint8_t* d = out.at(x, y);
                for (int c = 0; c < 3; ++c) d[c] = Byte(d[c] + (acc[c] / (ss * ss) - d[c]) * alpha);
            }
    }
    return out;
}
