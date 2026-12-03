#pragma once
#include <atomic>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "image.h"

struct Face {
    float x = 0, y = 0, w = 0, h = 0, score = 0;
    float lm[5][2] = {};  // eyes (image left, right), nose tip, mouth corners (left, right)
    float strength = 1.f;
    Image restored;       // 512x512 GFPGAN output
    // Similarity transform image -> 512 template: u = a*x - b*y + tx, v = b*x + a*y + ty
    float a = 1, b = 0, tx = 0, ty = 0;
};

struct Result {
    Image input;     // possibly reduced copy of the photo that was processed
    Image upscaled;  // 4x background without faces
    std::vector<Face> faces;
    std::wstring notes;
};

using Progress = std::function<void(const std::wstring&, int percent)>;

struct Cancelled {};

class Pipeline {
public:
    Pipeline(std::wstring modelDir, bool forceCpu);
    ~Pipeline();
    std::vector<Face> Detect(const Image& img);
    Result Enhance(const Image& photo, const Progress& progress, const std::atomic<bool>& cancel);
    bool HasGpu() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Blends restored faces into the upscaled background according to each strength.
Image Composite(const Result& r);
