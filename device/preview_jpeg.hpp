#pragma once
#include <string_view>

namespace nxb {
// For a single capture worker. The returned 320x180 JPEG is valid until the
// next call. Empty means invalid input, low memory or a full output buffer.
std::string_view previewJpeg(std::string_view source);
}
