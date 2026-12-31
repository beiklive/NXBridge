#include "preview_jpeg.hpp"
#include <csetjmp>
#include <cstdio>
#include <jpeglib.h>

namespace nxb {
namespace {
constexpr unsigned Width = 320, Height = 180;
JOCTET encoded[48 * 1024];

struct Errors {
    jpeg_error_mgr base;
    std::jmp_buf recover;
};

[[noreturn]] void fail(j_common_ptr info) {
    std::longjmp(reinterpret_cast<Errors*>(info->err)->recover, 1);
}

struct Codec {
    jpeg_decompress_struct src;
    jpeg_compress_struct dst;
    jpeg_destination_mgr sink;
    Errors errors;
};

// Keep the codec in the caller so its memory managers are still usable
// after longjmp. No C++ destructors are skipped on a libjpeg failure.
bool convert(Codec& codec, std::string_view source) {
    auto& src = codec.src;
    auto& dst = codec.dst;
    src.err = dst.err = jpeg_std_error(&codec.errors.base);
    src.err->error_exit = fail;
    src.err->emit_message = [](j_common_ptr c, int level) {
        if (level < 0) fail(c); // Reject damaged frames instead of filling missing rows.
    };
    if (setjmp(codec.errors.recover)) return false;

    jpeg_create_decompress(&src);
    jpeg_mem_src(&src, reinterpret_cast<const unsigned char*>(source.data()),
                 static_cast<unsigned long>(source.size()));
    // Multi-scan JPEGs require buffering all coefficients. caps:sc produces
    // single-scan YCbCr images; keep that color space for the smaller image.
    if (jpeg_read_header(&src, TRUE) != JPEG_HEADER_OK ||
        src.image_width != Width*4 || src.image_height != Height*4 ||
        src.data_precision != 8 || src.jpeg_color_space != JCS_YCbCr ||
        src.progressive_mode || src.arith_code || jpeg_has_multiple_scans(&src))
        return false;
    src.scale_num = 1;
    src.scale_denom = 4;
    src.dct_method = JDCT_IFAST;
    src.do_fancy_upsampling = FALSE;
    src.out_color_space = JCS_YCbCr;
    if (!jpeg_start_decompress(&src) || src.output_width != Width ||
        src.output_height != Height || src.output_components != 3) return false;

    jpeg_create_compress(&dst);
    dst.dest = &codec.sink;
    dst.dest->init_destination = [](j_compress_ptr c) {
        c->dest->next_output_byte = encoded;
        c->dest->free_in_buffer = sizeof(encoded);
    };
    dst.dest->empty_output_buffer = [](j_compress_ptr c) -> boolean {
        fail(reinterpret_cast<j_common_ptr>(c));
    };
    dst.dest->term_destination = [](j_compress_ptr) {};
    dst.image_width = Width;
    dst.image_height = Height;
    dst.input_components = 3;
    dst.in_color_space = JCS_YCbCr;
    jpeg_set_defaults(&dst);
    jpeg_set_quality(&dst, 70, TRUE);
    dst.dct_method = JDCT_IFAST;
    jpeg_start_compress(&dst, TRUE);
    JSAMPLE pixels[Width * 3];
    JSAMPROW row = pixels;
    while (src.output_scanline < Height) {
        if (jpeg_read_scanlines(&src, &row, 1) != 1 ||
            jpeg_write_scanlines(&dst, &row, 1) != 1) return false;
    }
    if (!jpeg_finish_decompress(&src)) return false;
    jpeg_finish_compress(&dst);
    return true;
}
}

std::string_view previewJpeg(std::string_view source) {
    if (source.size() < 4 || source.size() > 512 * 1024 ||
        source.substr(0, 2) != "\xff\xd8" || source.substr(source.size()-2) != "\xff\xd9")
        return {};
    Codec codec{};
    bool ok = convert(codec, source);
    jpeg_destroy_compress(&codec.dst);
    jpeg_destroy_decompress(&codec.src);
    if (!ok) return {};
    return {reinterpret_cast<const char*>(encoded), sizeof(encoded) - codec.sink.free_in_buffer};
}
}
