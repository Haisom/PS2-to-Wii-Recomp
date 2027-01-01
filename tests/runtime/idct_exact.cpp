// The video decoder's transform in every form this build has, against the plain 8 x 8 x 8 sum rounded with the C library's floor.
#include "ipu/idct.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <random>

namespace {

void reference(const int *in, std::int16_t *out) {
    double c[8][8], rows[8][8];
    for (int x = 0; x < 8; ++x)
        for (int u = 0; u < 8; ++u) c[x][u] = (u ? 0.5 : 0.5 / std::sqrt(2.0)) * std::cos((2 * x + 1) * u * 3.14159265358979323846 / 16.0);
    for (int v = 0; v < 8; ++v)
        for (int x = 0; x < 8; ++x) {
            rows[v][x] = 0;
            for (int u = 0; u < 8; ++u) rows[v][x] += c[x][u] * in[v * 8 + u];
        }
    for (int y = 0; y < 8; ++y)
        for (int x = 0; x < 8; ++x) {
            double sum = 0;
            for (int v = 0; v < 8; ++v) sum += c[y][v] * rows[v][x];
            out[y * 8 + x] = static_cast<std::int16_t>(std::clamp(static_cast<int>(std::floor(sum + 0.5)), -256, 255));
        }
}

}  // namespace

int main() {
    std::mt19937 random(1);
    int bad = 0;
    for (int block = 0; block < 20000; ++block) {
        int in[64] = {};
        const int count = block % 3 ? 1 + static_cast<int>(random() % 10) : 64, range = block % 2 ? 4096 : 64;
        for (int k = 0; k < count; ++k) in[random() % 64] = static_cast<int>(random() % range) - range / 2;
        if (block < 4096) std::fill(in, in + 64, 0), in[0] = block - 2048;  // flat blocks: the sums on a half
        alignas(32) std::int16_t want[64], plain[64], built[64];
        reference(in, want);
        ps2::ipu::idct_plain(in, plain);
        ps2::ipu::idct(in, built);
        bad += !std::equal(want, want + 64, plain) || !std::equal(want, want + 64, built);
    }
    std::printf("%d of 20000 blocks differ\n", bad);
    return bad != 0;
}
