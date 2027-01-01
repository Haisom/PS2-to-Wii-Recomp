#pragma once

#include "ps2/cpu.hpp"
#include "ps2/state.hpp"
#include "ps2/system.hpp"

#include <cstdint>
#include <functional>
#include <vector>

namespace ps2::state {
class Stream;
}

namespace ps2::gs {

inline constexpr std::uint32_t kMemorySize = 4u << 20;

enum Psm : std::uint32_t {
    PSMCT32 = 0x00, PSMCT24 = 0x01, PSMCT16 = 0x02, PSMCT16S = 0x0A,
    PSMT8 = 0x13, PSMT4 = 0x14, PSMT8H = 0x1B, PSMT4HL = 0x24, PSMT4HH = 0x2C,
    PSMZ32 = 0x30, PSMZ24 = 0x31, PSMZ16 = 0x32, PSMZ16S = 0x3A,
};

struct Vertex {
    std::uint32_t x, y, z;
    std::uint8_t r, g, b, a;
    float q, s, t;
    std::uint32_t u, v;
    std::uint8_t f;
};

struct Context {
    std::uint64_t tex0, clamp, tex1, tex2, xyoffset, miptbp1, miptbp2, scissor, alpha, test, fba, frame, zbuf;
};

struct State {
    std::uint64_t prim, prmode, prmodecont, rgbaq, st, uv, fog, texclut, scanmsk, texa, fogcol, dimx, dthe, colclamp, pabe;
    std::uint64_t bitbltbuf, trxpos, trxreg, trxdir;
    Context ctx[2];
    float q;
    Vertex queue[3];
    int count;
    std::uint32_t clut[512];
};

inline void state_swap(Vertex &v) { ps2::state::swap_fields(v.x, v.y, v.z, v.q, v.s, v.t, v.u, v.v); }
inline void state_swap(Context &v) { ps2::state::swap_fields(v.tex0, v.clamp, v.tex1, v.tex2, v.xyoffset, v.miptbp1, v.miptbp2, v.scissor, v.alpha, v.test, v.fba, v.frame, v.zbuf); }
inline void state_swap(State &v) {
    ps2::state::swap_fields(v.prim, v.prmode, v.prmodecont, v.rgbaq, v.st, v.uv, v.fog, v.texclut, v.scanmsk, v.texa, v.fogcol, v.dimx, v.dthe, v.colclamp, v.pabe,
                            v.bitbltbuf, v.trxpos, v.trxreg, v.trxdir, v.ctx, v.q, v.queue, v.count, v.clut);
}

extern State g_state;
extern std::uint32_t g_setup_generation;
std::uint8_t *memory();

void init();
void state(ps2::state::Stream &s);
void reset();
void write(std::uint32_t reg, std::uint64_t value);
void signal(std::uint32_t reg, std::uint64_t value);
// Emulation thread, in console time: the game set FRAME_1 or FRAME_2 by A+D on GIF path `path` (1 to 3). When its base is a shown
// buffer's, the game starts drawing into what the TV shows: the picture pace's sign of a new picture for one-buffer games (kernel::pace_copy).
void frame_set(int path, std::uint64_t value);
// With one thread, gif.cpp sends PATH1 packets through write() between path1_drawing(true) and (false): their SIGNAL, FINISH and LABEL
// are left to gif::deliver_path1 then, as with threads.
void path1_drawing(bool on);
// IMR lets SIGNAL or FINISH interrupt the EE (an idle EE then hands PATH1's on, gif::deliver_path1)
bool path1_may_interrupt();
void raise_finish();
void note_transfer(std::uint32_t reg, std::uint64_t value);
// Emulation thread: the quadwords of the current GS-to-memory download (TRXDIR 1) the game has not read yet, by DMA channel 1 or from
// the VIF1 FIFO, counted from TRXREG and the pixel format since the last TRXDIR write; -1 when that write did not start a download or
// no rectangle was ever set (vif.cpp FQC). PS2_TRACE_DOWNLOADS=1 prints each download's size and what the game read of it.
int download_left();
void write_packed(std::uint32_t reg, const Reg128 &q);
// A PACKED A+D quadword: its register (the address byte) given its value, as write_packed(0xE, q) does
void write_ad(const Reg128 &q);
// A whole picture's upload said in one A+D quadword, for a game's host code that knows where a texture's pixels lie
// (kHostUpload is no register of the GS: a port's own). The quadword: the pixels' address in main memory in its
// first word, then BITBLTBUF's upper half as it is (DBP, DBW, DPSM); in the second half the address byte, the
// width << 8, the height << 20, and the pixels' quadwords in the last word. It does what BITBLTBUF, TRXPOS 0,
// TRXREG, TRXDIR 0 and the pixels as an IMAGE packet do, which is how it is done where no backend takes it:
// set_host_upload's function is asked first, and true from it means the picture is where it was sent.
constexpr std::uint32_t kHostUpload = 0x70;
using HostUpload = bool (*)(std::uint32_t dbp, std::uint32_t dbw, std::uint32_t psm, std::uint32_t w, std::uint32_t h, const std::uint8_t *pixels, std::size_t bytes);
void set_host_upload(HostUpload take);
inline Reg128 host_upload_word(std::uint32_t pixels, std::uint32_t dbp, std::uint32_t dbw, std::uint32_t psm, std::uint32_t w, std::uint32_t h, std::uint32_t quads) {
    Reg128 q;
    q.d[0] = pixels | (static_cast<std::uint64_t>(dbp & 0x3FFFu) << 32) | (static_cast<std::uint64_t>(dbw & 0x3Fu) << 48) | (static_cast<std::uint64_t>(psm & 0x3Fu) << 56);
    q.d[1] = kHostUpload | ((w & 0xFFFu) << 8) | ((h & 0xFFFu) << 20) | (static_cast<std::uint64_t>(quads) << 32);
    return q;
}
// `vertices` vertices in PACKED form, each the three quadwords ST, RGBAQ, XYZF2 (what a VU1 program kicks for a textured
// strip): taken in one go when the drawing backend has a way for them (gpu::strip_packed), with the registers and the
// vertex queue left as the writes one by one would leave them. False: nothing was done, write them one by one.
// `vu_words`: the vertices lie in VU1's data memory with its words in the host's order (cpu.hpp, kVuMemNative).
bool write_strip(const std::uint8_t *data, std::uint32_t vertices, bool vu_words);

// A triangle strip from a vector program written by hand (wii/games/<title>), which has the vertices as numbers and need not
// pack them into ST, RGBAQ and XYZF2 quadwords for the GIF to take apart again. The strip is drawn with the registers as
// they are (PRIM: a triangle strip with ST), as the same vertices kicked would be.
// strip_open asks the backend to get ready and says how it wants a vertex: seven words (four without a texture),
//   x, y   floats: the GS's X and Y (in pixels, as XYZF2 holds them: sixteenths cut off) less ofx and ofy
//   z      float: the depth (XYZF2's 24 bits) times zscale
//   s, t, q  floats (textured only): S times su, T times sv, Q
//   rgba   R in the top byte, the alpha in the lowest as strip_alpha makes it
// False: this cannot go that way now (no such backend, or PRIM is not a strip): the caller does what the game's program
// does. With `draw` false nothing of the strip can be drawn (its texture is not there) and strip_send is not called.
struct StripSpace {
    float ofx, ofy, zscale, su, sv;
    bool textured, draw;
};
// `env`: the strip's texture is an environment map (StripTransform's env): its vertices bring no S and T.
bool strip_open(StripSpace &space, bool env = false);
// After strip_open: the strip's vertices are the model's own, and the backend's transform unit (GX's) moves them to
// the screen, and lights them, as the console's hardware is made to do: nothing of that is the processor's work.
//   x, y, z, w  the rows that make the GS's X times w, Y times w, Z times w and w of a model's vertex (x, y, z, 1)
//   lit         the colour is ambient + the sum over three lights of colour[i] max(light[i] . normal, 0) (0 to 255;
//               a light's row need not be of unit length), alpha the strip's own; not lit: every vertex brings its
//               colour
//   cull        a triangle that turns clockwise on the screen is not drawn (StripWriter::wind keeps the turns)
// A vertex is then, in strip_send's and StripWriter's words: x, y, z; lit: the normal's x, y, z, else rgba; textured: S
// times su, T times sv (no Q: the transform's w does that). All of it is compared with the strip before, and only what
// differs is sent: a strip's maker fills every member (and none with what does not count).
// False: the backend has no such unit; nothing is changed.
struct StripTransform {
    float x[4], y[4], z[4], w[4];
    float light[3][3], colour[3][3], ambient[3];
    std::uint32_t alpha;  // (lit: 0 to 255, as strip_alpha gives it; scaled: the number, 255 for one)
    std::uint32_t lit, cull;
    // not 0 (a strip that is not lit): every vertex's alpha is multiplied by alpha / 255. A list kept with its
    // vertices' colours (StripKept) is then one list for every alpha its material fades through.
    std::uint32_t scaled;
    // not 0 (a lit strip): a vertex brings its own colour too, a word rgba after its normal (after its index, where
    // it is indexed): the lit colour is multiplied by it (255 for one) and its alpha, times alpha / 255, is the
    // vertex's.
    std::uint32_t tinted;
    // not 0: a vertex's place and its normal (lit) or colour (not lit) are not in its words but in arrays
    // (strip_arrays, before the vertices), at an index the vertex brings: its first word is that index twice, in its
    // upper and its lower half. For vertices that are worked out every frame while the strip's shape stays
    // (StripKept): the list holds indices.
    std::uint32_t indexed;
    // added to every vertex's texture coordinates (as the vertices bring them, the texture's scale in them)
    float scroll[2];
    // not 0 (a lit strip opened with `env`): the texture's coordinates are not the vertex's but made from its
    // normal, (s, t) = env_rows (nx, ny, nz, 1), and the lit colour is held to half its range (128 of 255) before
    // the texture multiplies it: an environment map on a surface that is never brighter than the map
    std::uint32_t env;
    float env_rows[2][4];
    // not 0 (a lit strip, `indexed`; the backend's matrix palette, GX's): every vertex brings first its matrix's index
    // (strip_keep_palette's lists), matrix 0 the rows above and the others strip_palette's, and the lists may read
    // int16 arrays besides the float ones (strip_part_still)
    std::uint32_t palette = 0;
};
// Memory for a frame's arrays: it stays as it is until the frame is drawn (nullptr: there is none).
void *strip_room(std::uint32_t bytes);
// Pictures host code writes straight in the backend's texture format (a movie's decoder, runtime/src/ipu/
// a title's movie decoder): what the game then uploads from that memory as 32-bit pixels is taken as those textures, nothing
// copied or converted. host_picture_format: the format such a picture is to be written in (kHostNone: the backend
// takes none). host_picture: `columns` columns of column_w x height texels, column i at base + i * stride, each as
// kHostRgb5a3 tiles (GX's RGB5A3: 4x4 texels of 16 bits, big-endian, a column's tiles in rows) or as kHostYuv planes
// (Y column_w x height, then Cb and Cr half that each way, all GX I8 tiles of 8x4 bytes in rows: the IPU's CSC is the
// backend's to do); said again for every picture written there (a picture not said for a few seconds is the game's
// memory again).
enum HostPictureFormat : std::uint32_t { kHostNone = 0, kHostRgb5a3 = 1, kHostYuv = 2 };
HostPictureFormat host_picture_format();
void host_picture(std::uint32_t base, std::uint32_t stride, std::uint32_t columns, std::uint32_t column_w, std::uint32_t height);
// The arrays of an indexed strip, written: `places` holds a vertex's x, y, z every `stride` bytes and, for a lit
// strip, its normal's x, y, z behind them (floats); `colours`, for one that is not lit, a word 0xRRGGBBAA a vertex.
void strip_arrays(const void *places, std::uint32_t stride, const void *colours, std::uint32_t count);
bool strip_transform(const StripTransform &t, const StripSpace &space);
// Whether strip_open can succeed at all (a backend that takes such strips is drawing): asked before anything is done
// that only makes sense when it will.
bool strip_backend();
// `cut`, per vertex, not 0: the triangle it ends is not drawn.
void strip_send(const std::uint32_t *words, const std::uint8_t *cut, std::uint32_t count);
// The same strip a vertex at a time, written where the backend sends it from (a display list): strip_begin for at most
// `count` vertices (nullptr: not this way, strip_send then), where() for each vertex in turn, which says where its
// words go, and strip_end. A vertex whose triangle is not drawn is kept aside; when a triangle is drawn again the
// strip goes on through triangles without area (the last vertex again, and the first of the new triangle twice when
// that is not the same vertex): what the backend's own strip_send makes of the cut flags, without a second pass.
// (At most two vertices go into the list for every one of the strip, and four more.)
struct StripWriter {
    std::uint32_t *out = nullptr;  // the next vertex of the list
    std::uint32_t aside[2][10];    // the two newest vertices whose triangles are not drawn
    std::uint32_t each = 0, seen = 0, gap = 0, newer = 0;
    std::uint32_t put = 0;         // vertices in the list
    bool any = false;              // a triangle is in the list
    std::uint32_t lead = 0;        // (strip_end_runs) what a run's first word is, less its number of vertices
    bool wind = false;             // every triangle keeps the turn it has in the strip (for a backend that culls by it)
    [[gnu::always_inline]] void again(const std::uint32_t *from) {
        for (std::uint32_t i = 0; i < each; ++i) out[i] = from[i];
        out += each;
        ++put;
    }
    // `n` vertices that are written as they go into the list (by one who knows the list's vertices already: what
    // where() made of the same strip before).
    [[gnu::always_inline]] std::uint32_t *whole(std::uint32_t n) {
        std::uint32_t *const at = out;
        out += n * each;
        put += n;
        seen += n;
        any = any || n != 0;
        return at;
    }
    [[gnu::always_inline]] std::uint32_t *where(bool cut) {
        if (seen++ < 2) cut = true;  // (a strip's first two vertices end no triangle)
        if (cut) {
            ++gap;
            newer ^= 1u;
            return aside[newer];
        }
        if (gap) {
            // (with `wind`, one vertex more where the triangle would otherwise come to lie the other way round: a
            // strip's triangles alternate, so this vertex, the seen - 1'th, goes to a place of its own parity)
            const bool more = wind && ((put + (!any || gap == 1 ? 2u : 4u)) ^ (seen - 1u)) & 1u;
            if (!any) {
                if (more) again(aside[newer ^ 1u]);
                again(aside[newer ^ 1u]);
                again(aside[newer]);
            } else if (gap == 1) {
                if (more) again(out - each);
                again(out - each);
                again(aside[newer]);
            } else {
                again(out - each);
                if (more) again(aside[newer ^ 1u]);
                again(aside[newer ^ 1u]);
                again(aside[newer ^ 1u]);
                again(aside[newer]);
            }
            gap = 0;
        }
        any = true;
        std::uint32_t *const at = out;
        out += each;
        ++put;
        return at;
    }
};
StripWriter *strip_begin(std::uint32_t count);
void strip_end(std::uint32_t count);
// The strip as runs of drawn triangles instead, each a strip of its own, written by the caller from out - 1 on without where():
// a word, lead + its vertices, and then those. `end`: behind the last one. There is room for twice the vertices strip_begin was
// told and eight more, the runs' words among them. `count`: the game's strip.
void strip_end_runs(const std::uint32_t *end, std::uint32_t runs, std::uint32_t vertices, std::uint32_t count);
// A strip kept by the backend to be drawn again as it is (a model's part that is the same every frame): strip_keep in
// place of strip_end draws it and gives it back in `kept` (at == nullptr: drawn, but not kept); strip_again draws it
// after strip_open and strip_transform set what it was made under (false: not drawn, it does not fit what is set
// now: its maker makes it anew); strip_free lets it go.
struct StripKept {
    void *at = nullptr;
    std::uint32_t bytes = 0, count = 0, shape = 0;
};
void strip_keep(StripKept &kept);
bool strip_again(const StripKept &kept);
// (a part's arrays, as strip_arrays' places and normals, and its kept list in one: places == nullptr for a list
// that reads no array)
bool strip_part_again(const void *places, std::uint32_t stride, std::uint32_t count, const StripKept &kept);
void strip_free(StripKept &kept);
// A skinned model's parts through the backend's matrix palette (StripTransform's palette; GX's ten position matrices,
// each with its normal matrix, chosen by an index each vertex brings):
// strip_palette  matrices 1 to 9 for the parts that follow: `bones[k]` (row-major 3x4) and `normals[k]` (3x3) where
//                bit k of `mask` is set, each times the strip's rows (matrix 0), known from then on as keys[k] (not 0,
//                naming the bone and all it depends on but the rows); the others stay as they are
// strip_palette_holds  matrix k holds what strip_palette loaded as `key` under the strip's rows as they are now (and
//                nothing has made the backend's state unknown since): nothing to load
// strip_keep_palette  a kept list (not drawn) of `count` vertices of `each` words as a StripWriter wrote them: the
//                first word the vertex's matrix (bits 16 to 23) and its index into the arrays (bits 0 to 15), the
//                others its texture's S and T; `still`: its vertices read int16 arrays (strip_part_still), not floats
// strip_part_still  such a `still` list drawn from int16 arrays: `records` holds a vertex every 16 bytes, its place's
//                x, y and z (whole numbers: a scale is its matrix's), then two bytes, then its normal's (in 1.14)
// strip_commit   memory the backend reads (such arrays) written back for it
// strip_free_later  a block of the kept room's (or malloc's) let go once the backend cannot be reading it any more
void strip_palette(const float (*bones)[3][4], const float (*normals)[3][3], std::uint32_t mask, const std::uint64_t *keys);
bool strip_palette_holds(std::uint32_t k, std::uint64_t key);
bool strip_keep_palette(const std::uint32_t *words, std::uint32_t each, std::uint32_t count, bool still, StripKept &kept);
bool strip_part_still(const void *records, const StripKept &kept);
void strip_commit(const void *at, std::uint32_t bytes);
void strip_free_later(void *block);
// Where the kept strips' lists are made: a title with memory of its own for them (a pool in the Wii's MEM1) gives
// `alloc` (a 32-byte aligned block, or nullptr: the backend's heap then) and `release` (takes back a block it gave once
// the GPU is done with it; false: not one of its). nullptr, nullptr: the backend's heap alone.
using KeptAlloc = void *(*)(std::size_t bytes);
using KeptRelease = bool (*)(void *block);
void set_kept_room(KeptAlloc alloc, KeptRelease release);
// Frame buffers a title has the backend leave out: nothing is drawn into the buffers whose first pages are
// first..last, so that nothing that takes its texture from one of them finds any (a pass over the finished
// picture that the title does without: a glow made through a dozen small buffers, each a change of the GX
// backend's one frame buffer and a copy out of it). first > last: none. `also`: one more buffer, left out from a
// frame's first draw into the others to that frame's end (one the pass shares with another use in other scenes).
void set_unseen_buffers(std::uint32_t first, std::uint32_t last, std::uint32_t also = ~0u);
// Whether what is drawn now, with the registers as they are, goes into one of first..last (the GIF's walk passes over
// the vertices of such draws: gif.cpp).
bool draws_unseen();
// The GS's alpha (0x80 is 1.0) as a strip's vertex carries it (255 is 1.0).
inline std::uint32_t strip_alpha(std::uint32_t a) { return a >= 0x80u ? 255u : a * 2u; }
void write_packed_run(const std::uint8_t *data, std::uint32_t count, std::uint64_t regs, std::uint32_t nreg, std::uint32_t reg, bool vu_words = false);
void write_image(const std::uint8_t *data, std::uint32_t qwords);
void read_image(std::uint8_t *data, std::uint32_t qwords);
void render_read_image(std::uint8_t *data, std::uint32_t qwords);
// The depth round trip (gs.cpp). A depth download the emulation thread does not wait for leaves its bytes
// out of main memory, under a page guard, until something touches them; an upload of exactly those bytes reaches the GIF as a
// ticket instead of the bytes. trip_match (any thread, no lock; only the emulation side gets a yes): these qwords are such a
// download's bytes, untouched. A GIF transfer from main memory asks in gif::out, a VIF1 chain's REF tag in dmac::run_chain (the ticket
// then goes through the VIF as DIRECT data, vif::transfer_trip). trip_fetch (any thread but the drawing one): the bytes, waiting for
// the drawing thread if need be. trip_restore and trip_bytes (drawing thread): put the saved memory back in place of the upload under
// way (false if it is not that upload), or give the bytes for a normal one. trip_counts: what it did so far (tests/depth_trip.cpp).
struct TripTicket {
    std::uint32_t slot = 0, id = 0;
};
struct TripCounts {
    std::uint32_t kept = 0, restored = 0, uploaded = 0, resolved = 0, touches = 0;
};
bool trip_match(const std::uint8_t *data, std::uint32_t qwc, TripTicket &ticket);
std::vector<std::uint8_t> trip_fetch(const TripTicket &ticket);
bool trip_restore(const TripTicket &ticket, std::uint32_t qwc);
const std::vector<std::uint8_t> &trip_bytes(const TripTicket &ticket);
TripCounts trip_counts();
void render_reset();

std::uint64_t read_privileged(std::uint32_t address);
void write_privileged(std::uint32_t address, std::uint64_t value);
void vblank(bool start);
bool interlaced_odd_field();

// Base pointer and buffer width of the texture's mip levels 0 to 6 (TEX0, TEX1 MTBA, MIPTBP1/2), the same for both renderers.
void mip_levels(const Context &c, std::uint32_t bp[7], std::uint32_t bw[7]);
std::uint32_t address32(std::uint32_t bp, std::uint32_t bw, std::uint32_t x, std::uint32_t y);
std::uint32_t address_z32(std::uint32_t bp, std::uint32_t bw, std::uint32_t x, std::uint32_t y);  // the byte a PSMZ32 pixel lives at
// Byte base of the page containing (x, y), and the row's byte offsets within that page.
std::uint32_t address32_page_row(std::uint32_t bp, std::uint32_t bw, std::uint32_t x, std::uint32_t y, const std::uint32_t *&offsets);
// The swizzle tables behind read_pixel/write_pixel, [y][x] within a page: byte offsets (PSMT4: nibbles).
struct Swizzle {
    const std::uint32_t (*ct32)[64], (*z32)[64], (*ct16)[64], (*ct16s)[64], (*z16)[64], (*z16s)[64], (*t8)[128], (*t4)[128];
};
const Swizzle &swizzle();
std::uint32_t read_pixel(std::uint32_t psm, std::uint32_t bp, std::uint32_t bw, std::uint32_t x, std::uint32_t y);
void write_pixel(std::uint32_t psm, std::uint32_t bp, std::uint32_t bw, std::uint32_t x, std::uint32_t y, std::uint32_t value);

// The second read circuit of the picture: when a game turns on both circuits of the display (PMODE EN1 and EN2), the picture of
// circuit 2 is the one in `DisplaySource`, and circuit 1 shows over a rectangle of it (a strip, a window) instead of it. Positions are
// in pixels of the picture, measured from its top left corner; the rectangle may stick out of the picture, which clips it.
struct DisplayOverlay {
    bool active = false;
    std::uint32_t fbp = 0, fbw = 0, psm = 0, dbx = 0, dby = 0;  // where circuit 1 reads, like the source's own
    std::int32_t x = 0, y = 0;                                  // top left corner of its rectangle in the picture
    std::uint32_t width = 0, height = 0;                        // size of its rectangle, in picture pixels
};

struct DisplayRegs {
    std::uint64_t pmode, smode2, dispfb[2], display[2];
};
DisplayRegs display_regs();

bool display(std::vector<std::uint32_t> &rgba, std::uint32_t &width, std::uint32_t &height);
bool display(const DisplayRegs &regs, std::vector<std::uint32_t> &rgba, std::uint32_t &width, std::uint32_t &height);
// Frame for hosts that draw it themselves, with interlaced fields blended like present(); may lag a frame.
bool copy_frame(std::vector<std::uint32_t> &rgba, std::uint32_t &width, std::uint32_t &height);
bool copy_frame(const DisplayRegs &regs, std::vector<std::uint32_t> &rgba, std::uint32_t &width, std::uint32_t &height);
bool attach_window(int kind, void *display, std::uint64_t window, void *surface, const char *selector, std::uint32_t width, std::uint32_t height);
void resize_window(std::uint32_t width, std::uint32_t height);
bool present();
bool present(const DisplayRegs &regs);
void start_thread();
void flush_and_wait();
void post_present();
std::uint32_t present_frame();  // the emulation frame the picture that is being presented belongs to (drawing thread)
Rendered render_pending(const std::function<void(const DisplayRegs &)> &on_present, double budget_ms);
double gpu_busy_ms();
std::uint64_t primitives_drawn();
void stats();

}
