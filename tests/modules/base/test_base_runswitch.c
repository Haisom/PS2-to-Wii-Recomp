// SPDX-License-Identifier: MIT
// The run-time switches' registry (runswitch.h): set and read by name, names listed, limits kept.
#include "wl/base/runswitch.h"

#include <stdio.h>
#include <string.h>

#include "greatest.h"

TEST set_and_get_by_name(void) {
    static volatile bool a, b;
    bool on = true;

    wl_runswitch_reset();
    a = false;
    b = true;
    ASSERT_EQ(WL_OK, wl_runswitch_register("texinvalall", &a));
    ASSERT_EQ(WL_OK, wl_runswitch_register("other", &b));
    ASSERT_EQ(WL_OK, wl_runswitch_set("texinvalall", true));
    ASSERT(a);
    ASSERT(b);
    ASSERT_EQ(WL_OK, wl_runswitch_set("other", false));
    ASSERT(!b);
    ASSERT_EQ(WL_OK, wl_runswitch_get("other", &on));
    ASSERT(!on);
    ASSERT_EQ(WL_ERR_NOT_FOUND, wl_runswitch_set("nothing", true));
    ASSERT_EQ(WL_ERR_NOT_FOUND, wl_runswitch_get("nothing", &on));
    ASSERT_EQ(WL_ERR_NOT_FOUND, wl_runswitch_set(NULL, true));
    PASS();
}

TEST registered_again_takes_the_new_flag(void) {
    static volatile bool first, second;

    wl_runswitch_reset();
    first = second = false;
    ASSERT_EQ(WL_OK, wl_runswitch_register("x", &first));
    ASSERT_EQ(WL_OK, wl_runswitch_register("x", &second));
    ASSERT_EQ(WL_OK, wl_runswitch_set("x", true));
    ASSERT(!first);
    ASSERT(second);
    ASSERT_EQ(1u, wl_runswitch_names(NULL, 0));
    PASS();
}

TEST names_and_limits(void) {
    static volatile bool flags[WL_RUNSWITCH_MAX + 1];
    char name[WL_RUNSWITCH_NAME_MAX + 8], list[16];

    wl_runswitch_reset();
    ASSERT_EQ(WL_ERR_ARG, wl_runswitch_register(NULL, &flags[0]));
    ASSERT_EQ(WL_ERR_ARG, wl_runswitch_register("a", NULL));
    ASSERT_EQ(WL_ERR_ARG, wl_runswitch_register("", &flags[0]));
    memset(name, 'n', WL_RUNSWITCH_NAME_MAX);
    name[WL_RUNSWITCH_NAME_MAX] = '\0';
    ASSERT_EQ(WL_ERR_ARG, wl_runswitch_register(name, &flags[0])); // (no room for its terminator)
    name[WL_RUNSWITCH_NAME_MAX - 1] = '\0';
    ASSERT_EQ(WL_OK, wl_runswitch_register(name, &flags[0]));
    wl_runswitch_reset();
    for (int i = 0; i < WL_RUNSWITCH_MAX; i++) {
        snprintf(name, sizeof name, "s%d", i);
        ASSERT_EQ(WL_OK, wl_runswitch_register(name, &flags[i]));
    }
    ASSERT_EQ(WL_ERR_LIMIT, wl_runswitch_register("one_more", &flags[WL_RUNSWITCH_MAX]));
    // (the list stops before a name that does not fit, terminated)
    ASSERT_EQ((size_t)WL_RUNSWITCH_MAX, wl_runswitch_names(list, sizeof list));
    ASSERT_STR_EQ("s0 s1 s2 s3 s4", list);
    wl_runswitch_reset();
    ASSERT_EQ(0u, wl_runswitch_names(list, sizeof list));
    ASSERT_STR_EQ("", list);
    PASS();
}

// a switch that is a bit of a word of switches (nv2a_gx.c's noxftexgen): the other bits kept
TEST a_bit_of_a_word(void) {
    static volatile unsigned word;
    static volatile bool flag;
    bool on = true;

    wl_runswitch_reset();
    word = 0x81u;
    ASSERT_EQ(WL_ERR_ARG, wl_runswitch_register_bit("b", &word, 0u));
    ASSERT_EQ(WL_ERR_ARG, wl_runswitch_register_bit("b", NULL, 2u));
    ASSERT_EQ(WL_OK, wl_runswitch_register_bit("b", &word, 1u << 14));
    ASSERT_EQ(WL_OK, wl_runswitch_register_bit("c", &word, 1u << 18));
    ASSERT_EQ(WL_OK, wl_runswitch_get("b", &on));
    ASSERT_FALSE(on);
    ASSERT_EQ(WL_OK, wl_runswitch_set("b", true));
    ASSERT_EQ_FMT(0x81u | (1u << 14), (unsigned)word, "%x");
    ASSERT_EQ(WL_OK, wl_runswitch_set("c", true));
    ASSERT_EQ(WL_OK, wl_runswitch_set("b", false));
    ASSERT_EQ_FMT(0x81u | (1u << 18), (unsigned)word, "%x");
    ASSERT_EQ(WL_OK, wl_runswitch_get("c", &on));
    ASSERT(on);
    // (a name registered again as a flag takes the flag)
    flag = false;
    ASSERT_EQ(WL_OK, wl_runswitch_register("c", &flag));
    ASSERT_EQ(WL_OK, wl_runswitch_set("c", false));
    ASSERT_EQ_FMT(0x81u | (1u << 18), (unsigned)word, "%x");
    PASS();
}

// a flag in memory given back (nv2a_gx.c's gx->cfg.no_fused_xf at destroy) forgotten, the others kept
TEST forgotten(void) {
    static volatile bool a, b;
    static volatile unsigned word;
    char list[32];

    wl_runswitch_reset();
    ASSERT_EQ(WL_OK, wl_runswitch_register("a", &a));
    ASSERT_EQ(WL_OK, wl_runswitch_register_bit("w", &word, 4u));
    ASSERT_EQ(WL_OK, wl_runswitch_register("b", &b));
    ASSERT_EQ(WL_OK, wl_runswitch_forget(&a));
    ASSERT_EQ(WL_ERR_NOT_FOUND, wl_runswitch_forget(&a));
    ASSERT_EQ(WL_ERR_NOT_FOUND, wl_runswitch_forget(NULL));
    ASSERT_EQ(WL_ERR_NOT_FOUND, wl_runswitch_set("a", true));
    ASSERT_EQ(2u, wl_runswitch_names(list, sizeof list));
    ASSERT_STR_EQ("w b", list);
    ASSERT_EQ(WL_OK, wl_runswitch_set("b", true));
    ASSERT(b);
    ASSERT_EQ(WL_OK, wl_runswitch_forget(&word));
    ASSERT_EQ(1u, wl_runswitch_names(list, sizeof list));
    ASSERT_STR_EQ("b", list);
    PASS();
}

SUITE(runswitch) {
    RUN_TEST(set_and_get_by_name);
    RUN_TEST(registered_again_takes_the_new_flag);
    RUN_TEST(names_and_limits);
    RUN_TEST(a_bit_of_a_word);
    RUN_TEST(forgotten);
}

GREATEST_MAIN_DEFS();

int main(int argc, char **argv) {
    GREATEST_MAIN_BEGIN();
    RUN_SUITE(runswitch);
    GREATEST_MAIN_END();
}
