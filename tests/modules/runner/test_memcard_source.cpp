// SPDX-License-Identifier: MIT
// The runtime's card storage over wl_ps2_memcard (memcard_source.hpp) on a synthetic card under the
// host's sd:/ (a temporary folder): written, flushed, dropped, reopened, read back; the opener installs.
// Runs on the host and ppc-be.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "host/memcard_source.hpp"

extern "C" {
#include "wl/platform/host/fs_host.h"
#include "wl/platform/platform.h"
}

// The runtime's side: what the host installs.
namespace ps2 {
static MemcardOpener g_installed;
void set_memcard_opener(MemcardOpener opener) { g_installed = std::move(opener); }
}

#define CHECK(x)                                                              \
    do {                                                                      \
        if (!(x)) {                                                           \
            std::fprintf(stderr, "%s:%d: %s failed\n", __FILE__, __LINE__, #x); \
            return 1;                                                         \
        }                                                                     \
    } while (0)

int main() {
    const char *base = std::getenv("TMPDIR");
    std::string dir = std::string(base != nullptr ? base : "/tmp") + "/wl_ps2_mcsrc_XXXXXX";
    std::vector<char> buf(dir.begin(), dir.end());
    buf.push_back('\0');
    if (mkdtemp(buf.data()) == nullptr) return 2;
    dir = buf.data();
    wl_host_fs_set_root(WL_DEVICE_SD, dir.c_str());
    if (wl_platform_fs_mount(WL_DEVICE_SD) != WL_OK) return 2;

    std::vector<std::uint8_t> data(3 * ps2::kMemcardPageBytes);
    for (std::size_t i = 0; i < data.size(); ++i) data[i] = static_cast<std::uint8_t>(i * 13u + 1u);
    const std::size_t at = 200 * ps2::kMemcardPageBytes + 17;
    {
        auto card = wl_ps2_memcard_storage("sd:/card.ps2", 0);
        CHECK(card != nullptr);
        card->write(at, data.data(), data.size());
        std::vector<std::uint8_t> back(data.size());
        card->read(at, back.data(), back.size());
        CHECK(back == data);
        CHECK(card->flush());
    }
    {
        auto card = wl_ps2_memcard_storage("sd:/card.ps2", 2 * ps2::kMemcardPageBytes * ps2::kMemcardBlockPages);
        CHECK(card != nullptr);
        std::vector<std::uint8_t> back(data.size());
        card->read(at, back.data(), back.size());
        CHECK(back == data);
        std::uint8_t edge[4];
        card->read(ps2::kMemcardBytes - sizeof edge, edge, sizeof edge);
        CHECK(edge[0] == 0xFF && edge[3] == 0xFF);
    }
    wl_ps2_memcard_use(0);
    CHECK(ps2::g_installed && ps2::g_installed("sd:/card.ps2") != nullptr);
    {
        // a file that is not a whole card is refused and stays as it is
        const std::string other = dir + "/other.ps2";
        std::FILE *f = std::fopen(other.c_str(), "wb");
        CHECK(f != nullptr);
        std::fputs("not a card", f);
        std::fclose(f);
        CHECK(wl_ps2_memcard_storage("sd:/other.ps2", 0) == nullptr);
        f = std::fopen(other.c_str(), "rb");
        char text[32] = {};
        CHECK(std::fread(text, 1, sizeof text, f) == 10 && std::strcmp(text, "not a card") == 0);
        std::fclose(f);
    }
    wl_platform_fs_unmount(WL_DEVICE_SD);
    const std::string cmd = "rm -rf '" + dir + "'"; // our own mkdtemp name
    const int rc = std::system(cmd.c_str());
    (void)rc;
    std::printf("test_ps2_memcard_source: ok\n");
    return 0;
}
