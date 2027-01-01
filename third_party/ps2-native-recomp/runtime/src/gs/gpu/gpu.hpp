#pragma once

#include "../gs.hpp"

#include <cstdint>
#include <vector>

namespace ps2::gs::gpu {

enum class Mode { off, mirror, primary };

struct DisplaySource {
    std::uint32_t fbp, fbw, psm, dbx, dby, width, height;
    bool halved;
    DisplayOverlay overlay;
};

struct SurfaceTarget {
    enum Kind { X11, Wayland, Canvas, Win32, Metal } kind;
    void *display;
    std::uint64_t window;
    void *surface;
    const char *selector;
    std::uint32_t width, height;
};

extern Mode g_current_mode;  // set by init(); read through mode() on every shape, so it is not a call
inline Mode mode() { return g_current_mode; }
bool init(Mode m);
void draw(const State &s, const Vertex *v, int count);
// A backend with a short way for a run of triangle strip vertices in PACKED form (ST, RGBAQ, XYZF2 a vertex) defines
// PS2_GPU_STRIPS and this: `have` vertices of the strip came before (`before`). False: the vertices go the usual way.
// `vu_words`: the words of `data` are in the host's order (VU1's data memory with PS2_VU_MEM_NATIVE), else little-endian.
bool strip_packed(const State &s, const std::uint8_t *data, std::uint32_t count, const Vertex *before, std::uint32_t have, bool vu_words);
// A backend that takes a strip's vertices as numbers defines PS2_GPU_NATIVE_STRIPS and these two (gs.hpp, StripSpace).
bool strip_open(const State &s, StripSpace &space, bool env);
bool strip_transform(const StripTransform &t, const StripSpace &space);  // (PS2_GPU_NATIVE_TRANSFORM, with the next five)
void *strip_room(std::uint32_t bytes);
HostPictureFormat host_picture_format();  // (PS2_GPU_NATIVE_TRANSFORM: gs.hpp)
void host_picture(std::uint32_t base, std::uint32_t stride, std::uint32_t columns, std::uint32_t column_w, std::uint32_t height);
void strip_arrays(const void *places, std::uint32_t stride, const void *colours, std::uint32_t count);
void strip_keep(StripKept &kept);
bool strip_again(const StripKept &kept);
bool strip_part_again(const void *places, std::uint32_t stride, std::uint32_t count, const StripKept &kept);
void strip_free(StripKept &kept);
void strip_palette(const float (*bones)[3][4], const float (*normals)[3][3], std::uint32_t mask, const std::uint64_t *keys);
bool strip_palette_holds(std::uint32_t k, std::uint64_t key);
bool strip_keep_palette(const std::uint32_t *words, std::uint32_t each, std::uint32_t count, bool still, StripKept &kept);
bool strip_part_still(const void *records, const StripKept &kept);
void strip_commit(const void *at, std::uint32_t bytes);
void strip_free_later(void *block);
void set_kept_room(KeptAlloc alloc, KeptRelease release);
void set_unseen_buffers(std::uint32_t first, std::uint32_t last, std::uint32_t also);
void strip_send(const std::uint32_t *words, const std::uint8_t *cut, std::uint32_t count);
StripWriter *strip_begin(std::uint32_t count);
void strip_end();
void strip_end_runs(const std::uint32_t *end, std::uint32_t runs, std::uint32_t vertices);
void image_begin(const State &s);
void image_data(const std::uint8_t *data, std::size_t bytes);
void local_copy(const State &s);
void load_clut(std::uint64_t tex0, std::uint64_t texclut);
void flush();
void texflush();
void wait_idle();
void download(std::uint8_t *memory, std::uint32_t offset = 0, std::uint32_t bytes = kMemorySize);
bool download_async(std::uint8_t *memory, std::uint32_t offset, std::uint32_t bytes, std::uint32_t serial);
bool finish_download(std::uint32_t serial);
// The depth round trip: trip_save copies graphics memory offset..offset+bytes (every sample) into one of
// kTripSlots copies, trip_restore puts it back in place of the upload under way (false, and nothing done, unless that upload has had
// no data yet), trip_read gives the copy's bytes as a download would have. trip_supported: the compute path only, not PS2_GPU_HW.
inline constexpr std::uint32_t kTripSlots = 4;
bool trip_supported();
void trip_save(std::uint32_t slot, std::uint32_t offset, std::uint32_t bytes);
bool trip_restore(std::uint32_t slot, std::uint32_t offset, std::uint32_t bytes);
void trip_read(std::uint32_t slot, std::uint32_t bytes, std::uint8_t *out);
void read_state(std::vector<std::uint32_t> &vram, std::uint32_t &scale, std::vector<std::uint32_t> &clut);
void write_state(const std::vector<std::uint32_t> &vram, std::uint32_t scale, const std::vector<std::uint32_t> &clut);
bool display(const DisplaySource &src, std::vector<std::uint32_t> &rgba, std::uint32_t &width, std::uint32_t &height);
bool display_async(const DisplaySource &src, std::vector<std::uint32_t> &rgba, std::uint32_t &width, std::uint32_t &height);
bool attach_surface(const SurfaceTarget &target);
void resize_surface(std::uint32_t width, std::uint32_t height);
bool has_surface();
bool present(const DisplaySource &src);
std::uint32_t scale();
void set_scale(std::uint32_t s);
double busy_ms();
void stats();

}
