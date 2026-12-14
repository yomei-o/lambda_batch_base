// MP4 → 一定間隔の静止画（JPEG）。pano3d のパイプラインで ffmpeg -vf fps=N の代わりに使う。
//
//   pano_frames input.mp4 out_dir [--fps 3] [--max-width 3840] [--quality 95]
//
// out_dir/00001.jpg, 00002.jpg, ... を書く（ffmpeg の %05d.jpg と同じ名前）。MP4 の読み込みと H.264 / HEVC の
// デコードは同梱の mediakit（FFmpeg を平坦化したもの）なので、ffmpeg コマンドは要らない。
#include "mk_codec.h"

#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace {

std::string arg_of(int argc, char** argv, const char* k, const char* def)
{
    for (int i = 1; i + 1 < argc; ++i)
        if (!std::strcmp(argv[i], k)) return argv[i + 1];
    return def;
}

// RGB24 を幅 w2 に縮める（面積平均。縮小だけ）
std::vector<uint8_t> shrink(const uint8_t* src, int stride, int w, int h, int w2, int h2)
{
    std::vector<uint8_t> out((size_t)w2 * h2 * 3);
    const double sx = (double)w / w2, sy = (double)h / h2;
    for (int y = 0; y < h2; ++y) {
        int y0 = (int)(y * sy), y1 = std::max(y0 + 1, (int)((y + 1) * sy));
        if (y1 > h) y1 = h;
        for (int x = 0; x < w2; ++x) {
            int x0 = (int)(x * sx), x1 = std::max(x0 + 1, (int)((x + 1) * sx));
            if (x1 > w) x1 = w;
            unsigned s[3] = {0, 0, 0}, n = 0;
            for (int yy = y0; yy < y1; ++yy) {
                const uint8_t* p = src + (size_t)yy * stride + (size_t)x0 * 3;
                for (int xx = x0; xx < x1; ++xx, p += 3, ++n) s[0] += p[0], s[1] += p[1], s[2] += p[2];
            }
            uint8_t* o = &out[((size_t)y * w2 + x) * 3];
            for (int c = 0; c < 3; ++c) o[c] = (uint8_t)((s[c] + n / 2) / n);
        }
    }
    return out;
}

}  // namespace

int main(int argc, char** argv)
{
    if (argc < 3 || argv[1][0] == '-') {
        std::fprintf(stderr, "usage: pano_frames input.mp4 out_dir [--fps 3] [--max-width 3840] [--quality 95]\n");
        return 2;
    }
    const std::string input = argv[1], outdir = argv[2];
    const double fps = std::atof(arg_of(argc, argv, "--fps", "3").c_str());
    const int max_w = std::atoi(arg_of(argc, argv, "--max-width", "3840").c_str());
    const int quality = std::atoi(arg_of(argc, argv, "--quality", "95").c_str());
    if (fps <= 0) {
        std::fprintf(stderr, "--fps must be > 0\n");
        return 2;
    }

    mk::Mp4Reader reader;
    if (!reader.open(input) || !reader.info().has_video) {
        std::fprintf(stderr, "cannot open the video: %s\n", reader.error().c_str());
        return 1;
    }
    std::fprintf(stderr, "video: %dx%d %.2f fps, %.1f s\n", reader.info().width, reader.info().height, reader.info().fps,
                 reader.info().duration_us / 1e6);
    mk::VideoDecoder dec;
    if (!dec.open(false)) {
        std::fprintf(stderr, "no decoder: %s\n", dec.error().c_str());
        return 1;
    }
    mk::FrameConverter conv;
    mk::VideoFrame rgb;
    int64_t first = INT64_MIN;
    double next = 0;
    int written = 0;
    auto handle = [&](std::vector<mk::VideoFrame>& frames) -> bool {
        for (mk::VideoFrame& f : frames) {
            if (first == INT64_MIN) first = f.pts_us;
            const double t = (f.pts_us - first) / 1e6;
            if (t + 1e-6 < next) continue;
            next += 1.0 / fps;
            if (t >= next) next = t + 1.0 / fps;  // 抜けていた分は詰める
            if (!conv.convert(f, rgb, mk::PixelFormat::RGB24)) {
                std::fprintf(stderr, "pixel conversion failed\n");
                return false;
            }
            int w = rgb.width, h = rgb.height;
            std::vector<uint8_t> small;
            const uint8_t* px = rgb.data[0];
            int stride = rgb.stride[0];
            if (max_w > 0 && w > max_w) {
                int h2 = (int)((long long)h * max_w / w) & ~1;
                small = shrink(px, stride, w, h, max_w, h2);
                px = small.data(), stride = max_w * 3, w = max_w, h = h2;
            }
            char name[64];
            std::snprintf(name, sizeof name, "/%05d.jpg", ++written);
            if (stride != w * 3) {  // stb は詰まった行を前提にする
                std::vector<uint8_t> tight((size_t)w * h * 3);
                for (int y = 0; y < h; ++y) std::memcpy(&tight[(size_t)y * w * 3], px + (size_t)y * stride, (size_t)w * 3);
                small.swap(tight);
                px = small.data();
            }
            if (!stbi_write_jpg((outdir + name).c_str(), w, h, 3, px, quality)) {
                std::fprintf(stderr, "cannot write %s%s\n", outdir.c_str(), name);
                return false;
            }
        }
        return true;
    };
    std::vector<mk::VideoFrame> out;
    mk::Packet p;
    while (reader.read(p)) {
        if (p.type != mk::MediaType::Video) continue;
        out.clear();
        if (!dec.decode(p, out)) {
            std::fprintf(stderr, "decode: %s\n", dec.error().c_str());
            return 1;
        }
        if (!handle(out)) return 1;
    }
    out.clear();
    dec.drain(out);
    if (!handle(out)) return 1;
    std::fprintf(stderr, "wrote %d frames to %s\n", written, outdir.c_str());
    return written > 0 ? 0 : 1;
}
