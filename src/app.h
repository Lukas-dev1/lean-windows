// Declarations shared by the imaging layer (WIC) and the window (Direct2D).
#pragma once
#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <string>
#include <vector>

#include "logic.h"

using Microsoft::WRL::ComPtr;

struct Pixels {  // 32bpp premultiplied BGRA, stride = w * 4
    int w = 0, h = 0;
    std::vector<uint8_t> px;
};

struct ImageInfo {
    int W = 0, H = 0;  // stored pixel size (GIF: logical screen)
    int exif = 1;      // EXIF orientation of the stored pixels
    UINT frames = 1;
    GUID container{};
    std::wstring format;  // "JPEG"
    bool animated = false;
    bool alpha = false;
    bool profile = false;  // an embedded colour profile was applied
};

struct Codecs {
    std::vector<std::wstring> exts;  // lower case, with the dot
    std::wstring filterSpec;         // "*.jpg;*.png;..."
    bool heic = false, avif = false, webp = false, raw = false;
};
const Codecs& codecs();

bool readFile(const std::wstring& path, std::vector<uint8_t>& out);
ComPtr<IWICImagingFactory> newWicFactory();

// Decodes the first frame, scaled down to fit a maxW x maxH box in display orientation
// (0 = full size). Returns an empty string on success, else a message for the user.
std::wstring decodeImage(IWICImagingFactory* f, const std::vector<uint8_t>& bytes, const std::wstring& path, int maxW, int maxH,
                         ImageInfo& info, Pixels& out);

// Decodes the stored-pixel rectangle (x, y, w, h) at the given scale, for sharp detail when zoomed in.
std::wstring decodeRegion(IWICImagingFactory* f, const std::vector<uint8_t>& bytes, const std::wstring& path, int x, int y, int w, int h,
                          double scale, Pixels& out);

// Non-destructive edits, in the order they are applied when saving.
struct Edit {
    Orient user;                           // rotate/flip on top of the file's own orientation
    bool crop = false;                     // crop rect in stored-pixel coordinates
    int cx0 = 0, cy0 = 0, cx1 = 0, cy1 = 0;
    int rw = 0, rh = 0;                    // resize to (display orientation), 0 = keep
    int bright = 0, contrast = 0, sat = 0; // -100..100
    bool operator==(const Edit&) const = default;
    bool adjusted() const { return bright || contrast || sat; }
    bool pixels() const { return crop || rw || adjusted(); }
};

// Writes src with the edits applied to dst (any WIC-encodable extension). A pure rotation of a
// JPEG saved as JPEG only rewrites the EXIF orientation, so no quality is lost. Writes through
// a temporary file, so a failed save never damages an existing file.
std::wstring saveImage(const std::wstring& src, const std::wstring& dst, const Edit& e);
bool canEncode(const std::wstring& path);
std::wstring copyToClipboard(HWND owner, const std::wstring& path, const Edit& e);

struct InfoRow {
    std::wstring label, value;
};
std::vector<InfoRow> readInfo(const std::wstring& path, const ImageInfo& info);

bool makeThumbnail(IWICImagingFactory* f, const std::wstring& path, int size, Pixels& out);  // display orientation

// Plays an animated GIF (composed frame by frame onto the logical screen) or animated WebP
// (Windows' decoder already hands out whole frames).
struct GifAnim {
    std::vector<uint8_t> bytes;
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapDecoder> dec;
    GifCanvas canvas;
    UINT count = 0, next = 0;
    bool webp = false;
    bool open(IWICImagingFactory* f, std::vector<uint8_t>&& fileBytes);
    int step(IWICImagingFactory* f);  // draws the next frame, returns its delay in ms, -1 on error
};
