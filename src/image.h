#pragma once
#include <windows.h>
#include <cstdint>
#include <string>
#include <vector>

// 8-bit BGRA image, top-down, tightly packed.
struct Image {
    int w = 0, h = 0;
    std::vector<uint8_t> px;
    Image() = default;
    Image(int width, int height) : w(width), h(height), px(size_t(width) * height * 4, 255) {}
    bool empty() const { return px.empty(); }
    uint8_t* at(int x, int y) { return &px[(size_t(y) * w + x) * 4]; }
    const uint8_t* at(int x, int y) const { return &px[(size_t(y) * w + x) * 4]; }
};

// WIC loading (honours EXIF orientation) and saving; throw std::runtime_error.
Image LoadImageFile(const std::wstring& path);
void SaveImageFile(const Image& img, const std::wstring& path);  // .jpg/.jpeg or PNG
// Returns an empty image when the clipboard holds no picture.
Image ImageFromClipboard(HWND owner);

Image ResizeLanczos(const Image& src, int w, int h);
// Bilinear sample with edge clamping; out = B,G,R.
void SampleBilinear(const Image& img, float x, float y, float out[3]);
