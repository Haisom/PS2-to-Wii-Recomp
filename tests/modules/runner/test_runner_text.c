// SPDX-License-Identifier: MIT
// The Wii runner's text and controller pieces (wii/host/runner_text.h, pad_map.h): the options
// file split into arguments, SYSTEM.CNF's BOOT2 line, and the controllers as a DualShock 2.
// Synthetic inputs only.
#include <string.h>

#include "greatest.h"
#include "host/pad_map.h"
#include "host/runner_text.h"

static WlResult split(const char *text, char **argv, uint32_t max, uint32_t *count) {
    static char buf[256];
    return wl_ps2_split_args(text, strlen(text), buf, sizeof buf, argv, max, count);
}

TEST options_split_on_blanks_quotes_and_comments(void) {
    char *argv[8];
    uint32_t n = 0;
    ASSERT_EQ(WL_OK, split("# a comment --frames 9\n--frames 600\r\n  --arg \"two words\"\t--pal\n#\n", argv, 8, &n));
    ASSERT_EQ(5u, n);
    ASSERT_STR_EQ("--frames", argv[0]);
    ASSERT_STR_EQ("600", argv[1]);
    ASSERT_STR_EQ("--arg", argv[2]);
    ASSERT_STR_EQ("two words", argv[3]);
    ASSERT_STR_EQ("--pal", argv[4]);
    ASSERT_EQ(WL_OK, split("", argv, 8, &n));
    ASSERT_EQ(0u, n);
    PASS();
}

TEST options_that_do_not_fit_or_are_malformed_are_refused(void) {
    char *argv[2];
    uint32_t n = 7;
    ASSERT_EQ(WL_ERR_LIMIT, split("a b c", argv, 2, &n));
    ASSERT_EQ(0u, n);
    ASSERT_EQ(WL_ERR_FORMAT, split("--arg \"open", argv, 2, &n));
    ASSERT_EQ(WL_ERR_FORMAT, split("--arg \"line\nbreak\"", argv, 2, &n));
    char small[4];
    ASSERT_EQ(WL_ERR_LIMIT, wl_ps2_split_args("abcd", 4, small, sizeof small, argv, 2, &n));
    ASSERT_EQ(WL_OK, wl_ps2_split_args("abc", 3, small, sizeof small, argv, 2, &n));
    ASSERT_EQ(WL_ERR_FORMAT, wl_ps2_split_args("a\0b", 3, small, sizeof small, argv, 2, &n));
    ASSERT_EQ(WL_ERR_ARG, wl_ps2_split_args(NULL, 0, small, sizeof small, argv, 2, &n));
    PASS();
}

TEST boot2_names_the_program_and_the_guest_argv0(void) {
    const char cnf[] = "BOOT2 = cdrom0:\\SLXX_000.00;1\r\nVER = 1.00\r\nVMODE = NTSC\r\n";
    char program[32], boot[48];
    ASSERT_EQ(WL_OK, wl_ps2_cnf_boot2(cnf, sizeof cnf - 1, program, sizeof program, boot, sizeof boot));
    ASSERT_STR_EQ("SLXX_000.00", program);
    ASSERT_STR_EQ("cdrom0:\\SLXX_000.00;1", boot);
    const char later[] = "VMODE=PAL\nBOOT2=cdrom0:\\\\DIR\\MAIN.ELF;1";
    ASSERT_EQ(WL_OK, wl_ps2_cnf_boot2(later, sizeof later - 1, program, sizeof program, boot, sizeof boot));
    ASSERT_STR_EQ("DIR\\MAIN.ELF", program);
    PASS();
}

// The ways found in real or made-up discs to write the same line (ps2-native-recomp's cases).
TEST boot2_written_oddly_names_the_same_program(void) {
    static const char *const odd[] = {
        "BOOT2=cdrom0:\\TEST.ELF;1\r\n", "BOOT2\t=\tcdrom0:\\TEST.ELF;1\r\nVER\t= 1.00\r\n", "boot2 = cdrom0:\\TEST.ELF;1\r\n",
        "Boot2 = CDROM0:\\TEST.ELF;1\n", "  BOOT2 = cdrom0:\\TEST.ELF;1\r\n", "\tBOOT2 = cdrom0:\\TEST.ELF;1\n",
        "VER = 1.00\r\nBOOT2 = cdrom0:\\TEST.ELF;1\r\n", "BOOT2 = cdrom0:\\TEST.ELF;1\rVER = 1.00\rVMODE = NTSC\r",
        "VER = 1.00\rBOOT2 = cdrom0:\\TEST.ELF;1\r", "\xEF\xBB\xBF" "BOOT2 = cdrom0:\\TEST.ELF;1\r\n",
        "\xEF\xBB\xBF" "boot2\t=\tcdrom0:\\TEST.ELF;1\r\n", "BOOT2 = cdrom0:\\TEST.ELF\r\n", "BOOT2 = cdrom0:\\TEST.ELF;1   \r\n",
        "VER = 1.00\nBOOT2 = cdrom0:\\TEST.ELF;1", "BOOT2 = cdrom0:/TEST.ELF;1\r\n",
    };
    for (size_t i = 0; i < sizeof odd / sizeof odd[0]; i++) {
        char program[32], boot[48];
        ASSERT_EQ(WL_OK, wl_ps2_cnf_boot2(odd[i], strlen(odd[i]), program, sizeof program, boot, sizeof boot));
        ASSERT_STR_EQ("TEST.ELF", program);
    }
    PASS();
}

TEST boot2_that_is_missing_or_bad_is_refused(void) {
    char program[8], boot[64];
    const char none[] = "BOOT = cdrom0:\\A.ELF;1\nBOOT2X\n";
    ASSERT_EQ(WL_ERR_NOT_FOUND, wl_ps2_cnf_boot2(none, sizeof none - 1, program, sizeof program, boot, sizeof boot));
    const char other[] = "VER = 1.00\r\nBOOT20 = x\r\n";
    ASSERT_EQ(WL_ERR_NOT_FOUND, wl_ps2_cnf_boot2(other, sizeof other - 1, program, sizeof program, boot, sizeof boot));
    const char nothing[] = "BOOT2 =\r\nVER = 1.00\r\n";
    ASSERT_EQ(WL_ERR_FORMAT, wl_ps2_cnf_boot2(nothing, sizeof nothing - 1, program, sizeof program, boot, sizeof boot));
    const char empty[] = "BOOT2 = cdrom0:\\;1\n";
    ASSERT_EQ(WL_ERR_FORMAT, wl_ps2_cnf_boot2(empty, sizeof empty - 1, program, sizeof program, boot, sizeof boot));
    const char binary[] = "BOOT2 = cdrom0:\\A\x01.ELF;1\n";
    ASSERT_EQ(WL_ERR_FORMAT, wl_ps2_cnf_boot2(binary, sizeof binary - 1, program, sizeof program, boot, sizeof boot));
    const char longer[] = "BOOT2 = cdrom0:\\LONGNAME.ELF;1\n";
    ASSERT_EQ(WL_ERR_LIMIT, wl_ps2_cnf_boot2(longer, sizeof longer - 1, program, sizeof program, boot, sizeof boot));
    PASS();
}

TEST a_classic_controller_maps_by_position(void) {
    WlRawInput in;
    memset(&in, 0, sizeof in);
    in.remotes[0].connected = true;
    in.remotes[0].extension = WL_EXT_CLASSIC;
    in.remotes[0].buttons = WL_CC_B | WL_CC_X | WL_CC_ZL | WL_CC_PLUS | WL_CC_LEFT;
    in.remotes[0].stick[0][0] = 127;  // left stick right
    in.remotes[0].stick[1][1] = -127; // right stick down
    WlPs2Pad pad;
    wl_ps2_pad_map(&in, 0, &pad);
    ASSERT(pad.connected);
    ASSERT_FALSE(pad.home);
    ASSERT_EQ((unsigned)(WL_PS2_CROSS | WL_PS2_TRIANGLE | WL_PS2_L2 | WL_PS2_START | WL_PS2_LEFT), (unsigned)pad.buttons);
    ASSERT_EQ(255u, pad.axes[2]);
    ASSERT_EQ(0x80u, pad.axes[3]);
    ASSERT_EQ(0x80u, pad.axes[0]);
    ASSERT_EQ(255u, pad.axes[1]);
    in.remotes[0].buttons |= WL_CC_HOME;
    wl_ps2_pad_map(&in, 0, &pad);
    ASSERT(pad.home);
    PASS();
}

TEST a_gamecube_pad_and_a_sideways_remote_share_a_port(void) {
    WlRawInput in;
    memset(&in, 0, sizeof in);
    in.pads[1].connected = true;
    in.pads[1].buttons = WL_PAD_A | WL_PAD_Z | WL_PAD_START;
    in.pads[1].trigger[0] = 200; // half-pressed L without its click: l2
    in.pads[1].stick[0][1] = 127; // main stick up
    in.remotes[1].connected = true;
    in.remotes[1].buttons = WL_WM_UP | WL_WM_1;
    WlPs2Pad pad;
    wl_ps2_pad_map(&in, 1, &pad);
    ASSERT(pad.connected);
    ASSERT_EQ((unsigned)(WL_PS2_CROSS | WL_PS2_SELECT | WL_PS2_L2 | WL_PS2_LEFT | WL_PS2_SQUARE), (unsigned)pad.buttons);
    ASSERT_EQ(1u, pad.axes[3]);
    wl_ps2_pad_map(&in, 0, &pad);
    ASSERT_FALSE(pad.connected);
    ASSERT_EQ(0u, pad.buttons);
    wl_ps2_pad_map(&in, 9, &pad);
    ASSERT_FALSE(pad.connected);
    PASS();
}

SUITE(ps2_wii_runner_suite) {
    RUN_TEST(options_split_on_blanks_quotes_and_comments);
    RUN_TEST(options_that_do_not_fit_or_are_malformed_are_refused);
    RUN_TEST(boot2_names_the_program_and_the_guest_argv0);
    RUN_TEST(boot2_written_oddly_names_the_same_program);
    RUN_TEST(boot2_that_is_missing_or_bad_is_refused);
    RUN_TEST(a_classic_controller_maps_by_position);
    RUN_TEST(a_gamecube_pad_and_a_sideways_remote_share_a_port);
}

GREATEST_MAIN_DEFS();

int main(int argc, char **argv) {
    GREATEST_MAIN_BEGIN();
    RUN_SUITE(ps2_wii_runner_suite);
    GREATEST_MAIN_END();
}
