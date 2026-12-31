// Standalone Windows regression test. Optional arguments are local caps:sc
// screenshots to benchmark. Does not write frames to disk.
#include "preview_jpeg.hpp"
#include <cassert>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <string>
#include <jpeglib.h>

namespace {
std::string stripes(bool progressive) {
    jpeg_error_mgr err{};
    jpeg_compress_struct c{};
    c.err = jpeg_std_error(&err);
    jpeg_create_compress(&c);
    unsigned char* data = nullptr;
    unsigned long len = 0;
    jpeg_mem_dest(&c, &data, &len);
    c.image_width = 1280;
    c.image_height = 720;
    c.input_components = 3;
    c.in_color_space = JCS_RGB;
    jpeg_set_defaults(&c);
    c.comp_info[0].h_samp_factor = 1; // Match Switch 4:4:0 sampling.
    c.comp_info[0].v_samp_factor = 2;
    if (progressive) jpeg_simple_progression(&c);
    jpeg_start_compress(&c, TRUE);
    JSAMPLE pixels[1280 * 3]{};
    for (unsigned x=0; x<1280; ++x) pixels[x*3 + x*3/1280] = 255;
    JSAMPROW row = pixels;
    while (c.next_scanline<c.image_height) jpeg_write_scanlines(&c,&row,1);
    jpeg_finish_compress(&c);
    std::string result(reinterpret_cast<const char*>(data),len);
    jpeg_destroy_compress(&c);
    std::free(data);
    return result;
}

void validate(std::string_view frame, bool checkStripes) {
    assert(!frame.empty() && frame.size()<48*1024);
    jpeg_error_mgr err{};
    jpeg_decompress_struct c{};
    c.err = jpeg_std_error(&err);
    jpeg_create_decompress(&c);
    jpeg_mem_src(&c,reinterpret_cast<const unsigned char*>(frame.data()),
                 static_cast<unsigned long>(frame.size()));
    assert(jpeg_read_header(&c,TRUE)==JPEG_HEADER_OK);
    assert(jpeg_start_decompress(&c));
    assert(c.output_width==320 && c.output_height==180 && c.output_components==3);
    JSAMPLE pixels[320 * 3];
    JSAMPROW row = pixels;
    while (c.output_scanline<c.output_height) {
        assert(jpeg_read_scanlines(&c,&row,1)==1);
        if (checkStripes) {
            for (int i=0;i<3;++i) {
                int offset = (40 + i*120)*3;
                for (int channel=0;channel<3;++channel)
                    assert(channel==i ? pixels[offset+channel]>240 : pixels[offset+channel]<15);
            }
        }
    }
    assert(jpeg_finish_decompress(&c));
    assert(!err.num_warnings);
    jpeg_destroy_decompress(&c);
}
}

int main(int argc, char** argv) {
    using nxb::previewJpeg;
    auto full = stripes(false);
    const std::string small(previewJpeg(full));
    validate(small,true);
    assert(small.size()<full.size());
    assert(previewJpeg({}).empty());
    assert(previewJpeg(small).empty());
    assert(previewJpeg(stripes(true)).empty());
    assert(previewJpeg("\xff\xd8invalid\xff\xd9").empty());
    assert(previewJpeg(std::string(524289,'x')).empty());
    auto truncated = full.substr(0,full.size()/2)+"\xff\xd9";
    for (int i=0;i<48;++i) {
        assert(previewJpeg(truncated).empty());
        assert(previewJpeg(full)==small);
    }
    std::puts("JPEG preview regression OK");
    for (int i=1;i<argc;++i) {
        std::ifstream f(argv[i],std::ios::binary);
        assert(f);
        const std::string bytes{std::istreambuf_iterator<char>(f),{}};
        const std::string expected(previewJpeg(bytes));
        validate(expected,false);
        assert(expected.size()<bytes.size());
        using namespace std::chrono;
        auto start=steady_clock::now();
        constexpr int runs=12;
        for (int n=0;n<runs;++n) assert(previewJpeg(bytes)==expected);
        auto ms=duration<double,std::milli>(steady_clock::now()-start).count()/runs;
        std::printf("%s: %zu -> %zu bytes (%.1f%%), %.2f ms/frame\n",argv[i],
                    bytes.size(),expected.size(),100.0*expected.size()/bytes.size(),ms);
    }
}
