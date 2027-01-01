// The Wii's audio output through AESND, libogc's audio engine: one stereo stream voice at the sound chip's 48 kHz.
// The block size and the handover come from WiiLibs by wize-logic (platform/wii/audio_wii.c), measured there on a Wii.
#include "ps2wii/sound.hpp"
#include "ps2wii/sound_ring.hpp"

#include "ps2/system.hpp"

#include <aesndlib.h>

namespace ps2wii::sound {
namespace {

// AESND copies a voice's buffer in pieces of 1152 bytes and follows a shorter last piece with silence. A block is one
// piece: 288 stereo frames, 6 ms.
constexpr std::uint32_t kBlockFrames = 288;
constexpr std::uint32_t kBlockBytes = kBlockFrames * 4u;
constexpr std::uint32_t kBlocks = 3;

SoundRing<8192> g_ring;  // a sixth of a second
alignas(32) std::int16_t g_blocks[kBlocks][kBlockFrames * 2]{};
std::uint32_t g_next = 1;  // block 0, silent, plays first

// Runs in the audio interrupt when AESND has copied the current block out entirely. The buffer set here is used in the
// same step, so the blocks play without a gap. Only copies happen here, no mixing and no lock.
void next_block(AESNDPB *voice, u32 state) {
    if (state != VOICE_STATE_STREAM) return;
    std::int16_t *block = g_blocks[g_next];
    g_next = (g_next + 1) % kBlocks;
    g_ring.take(block, kBlockFrames);
    AESND_SetVoiceBuffer(voice, block, kBlockBytes);
}

}  // namespace

bool start() {
    AESND_Init();
    AESNDPB *voice = AESND_AllocateVoice(next_block);
    if (!voice) return false;
    ps2::set_audio_sink([](const std::int16_t *samples, std::size_t frames) { g_ring.put(samples, frames); });
    AESND_SetVoiceFormat(voice, VOICE_STEREO16);
    AESND_SetVoiceFrequency(voice, 48000.0f);
    AESND_SetVoiceVolume(voice, 255, 255);
    AESND_SetVoiceStream(voice, true);
    AESND_SetVoiceLoop(voice, true);  // without it AESND stops the voice at the end of the first buffer
    AESND_SetVoiceBuffer(voice, g_blocks[0], kBlockBytes);
    AESND_SetVoiceStop(voice, false);
    return true;
}

Counts counts() {
    const auto c = g_ring.counts();
    return {c.missing, c.dropped};
}

}  // namespace ps2wii::sound
