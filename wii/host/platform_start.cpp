// SPDX-License-Identifier: MIT
#include "host/platform_start.hpp"

#include <cstdint>
#include <cstring>

#if defined(__wii__)
#include <ogc/system.h>
#include <reent.h>
extern "C" void *_sbrk_r(struct _reent *reent, ptrdiff_t incr);
#endif

extern "C" {
#include "wl/platform/mem.h"
#include "wl/platform/platform.h"
#if !defined(__wii__)
#include "wl/platform/host/fs_host.h"
#endif
}

namespace ps2wii {

bool platform_start(const char *sd_root) {
    // wl_mem takes only what its heaps need: the GX FIFO and the platform's threads' stacks. The rest stays malloc's
    // (the runtime's vectors, the textures), which spills from MEM1 into MEM2 above the guest's memories.
    static WlMemTagDef tags[WL_TAG_BUILTIN_COUNT];
    std::memcpy(tags, wl_mem_builtin_tags(), sizeof tags);
    tags[WL_TAG_STACK].budget = 128u << 10;  // (and the network stream's thread, 24 KB, when a run asks for it)
    tags[WL_TAG_GXFIFO].budget = 256u << 10;  // (vertices reach GX as display lists: the FIFO carries the calls)
    tags[WL_TAG_HOT].budget = 0;
    tags[WL_TAG_AUDIO].budget = 48u << 10;
    tags[WL_TAG_NET].budget = 0;
    tags[WL_TAG_ASSET].budget = 0;
    tags[WL_TAG_AUDIO_BANK].budget = 0;
    tags[WL_TAG_IO].budget = 0;
    WlMemConfig cfg;
    wl_mem_config_default(&cfg);
    cfg.tags = tags;
    cfg.tag_count = WL_TAG_BUILTIN_COUNT;
    cfg.frame_arena_size = 0;
    cfg.scene_stack_size = 0;
    cfg.claim[WL_MEM1] = WL_MEM_CLAIM_NEEDED;
    cfg.claim[WL_MEM2] = WL_MEM_CLAIM_NEEDED;
#if defined(__wii__)
    (void)sd_root;
    // the title's code fills most of MEM1: the platform's 4 MB floor under wl_mem's claim does not fit
    (void)wl_platform_mem1_leave(1u << 20);
#else
    if (sd_root) wl_host_fs_set_root(WL_DEVICE_SD, sd_root);
#endif
    return wl_mem_init(&cfg) == WL_OK;
}


void *take_stranded_mem1(unsigned long &bytes) {
    bytes = 0;
#if defined(__wii__)
    static bool taken = false;
    if (taken) return nullptr;
    // (where the next sbrk would start: in MEM2 once the heap has gone there, mem_wii.c's census reads it so too)
    const std::uintptr_t top = reinterpret_cast<std::uintptr_t>(_sbrk_r(_REENT, 0));
    if (top < 0x90000000u) return nullptr;
    taken = true;
    const std::uintptr_t lo = (reinterpret_cast<std::uintptr_t>(SYS_GetArena1Lo()) + 63u) & ~std::uintptr_t{63};
    const std::uintptr_t hi = reinterpret_cast<std::uintptr_t>(SYS_GetArena1Hi()) & ~std::uintptr_t{63};
    if (hi < lo + 4096u) return nullptr;
    SYS_SetArena1Lo(reinterpret_cast<void *>(hi));
    bytes = static_cast<unsigned long>(hi - lo);
    return reinterpret_cast<void *>(lo);
#else
    return nullptr;
#endif
}

namespace {
ps2wii::Reclaimer g_reclaimers[8];
unsigned g_reclaimer_count = 0;
bool g_reclaiming = false;
}

void add_reclaimer(Reclaimer reclaimer) {
    for (unsigned i = 0; i < g_reclaimer_count; ++i)
        if (g_reclaimers[i] == reclaimer) return;
    if (g_reclaimer_count < sizeof g_reclaimers / sizeof g_reclaimers[0]) g_reclaimers[g_reclaimer_count++] = reclaimer;
}

unsigned long reclaim(unsigned long bytes) {
    // (a reclaimer that runs short itself does not start another round)
    if (g_reclaiming) return 0;
    g_reclaiming = true;
    unsigned long freed = 0;
    for (unsigned i = g_reclaimer_count; i-- > 0 && !freed;) freed = g_reclaimers[i](bytes);
    g_reclaiming = false;
    return freed;
}

}
