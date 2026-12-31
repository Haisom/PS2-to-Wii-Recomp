/* SPDX-License-Identifier: MIT
   The sound chip's mixing (runtime/src/iop/spu2.cpp, the float path) in Broadway's paired singles. A voice's sample
   is two neighbours of its decoded block and what lies between them, times its envelope, times its two volumes, into
   the left and right sums: in whole numbers that is four multiplications a sample (five of the console's cycles
   each); here a quantised load brings both neighbours in as floats in one instruction, and left and right are the two
   halves of one register.
   GQR6 is set to 16-bit whole numbers (in and out, no scale: a store clamps), GQR7 to the same with a scale of 15 in
   (an envelope's level as a fraction of one). GQR0 is 0 (floats), as libogc leaves it. */

    .text

    .macro  gqr_set
    lis     0, 7
    ori     0, 0, 7
    mtspr   918, 0
    lis     0, 0x0F07
    ori     0, 0, 7
    mtspr   919, 0
    .endm

/* struct MixRun (spu2.cpp): buffer 0, position 4, step 8, count 12, dry 16, wet 20, raw 24, env 28, volumes 32
   (dry left, right, wet left, right). count is at least 1. Each returns the position after the run. */
    .macro  run_begin
    gqr_set
    lwz     4, 4(3)
    lwz     5, 8(3)
    lwz     6, 12(3)
    lwz     7, 16(3)
    lis     9, ps2_spu2_frac@ha
    psq_l   4, 32(3), 0, 0
    addi    9, 9, ps2_spu2_frac@l
    mtctr   6
    addi    7, 7, -8
    .endm

    /* f2: the sample between the two neighbours at the position; the position moves on */
    .macro  between
    rlwinm  10, 4, 21, 11, 30       /* the sample's index, in bytes */
    psq_lx  0, 3, 10, 0, 6          /* f0: a b */
    rlwinm  11, 4, 2, 18, 29        /* the position's fraction, an index of floats */
    lfsx    1, 9, 11
    ps_merge11 2, 0, 0              /* b */
    add     4, 4, 5
    fsubs   2, 2, 0
    fmadds  2, 2, 1, 0              /* a + (b - a) fraction */
    .endm

/* a level that holds, into the dry sums only: the volumes are the level's times the voice's */
    .globl ps2_spu2_mix_dry
    .type ps2_spu2_mix_dry, @function
ps2_spu2_mix_dry:
    run_begin
    lwz     3, 0(3)
1:  between
    psq_l   3, 8(7), 0, 0
    ps_madds0 3, 4, 2, 3
    psq_stu 3, 8(7), 0, 0
    bdnz    1b
    mr      3, 4
    blr
    .size ps2_spu2_mix_dry, . - ps2_spu2_mix_dry

/* a level that holds, into the dry sums and the reverb's */
    .globl ps2_spu2_mix_wet
    .type ps2_spu2_mix_wet, @function
ps2_spu2_mix_wet:
    run_begin
    lwz     8, 20(3)
    psq_l   5, 40(3), 0, 0
    lwz     3, 0(3)
    addi    8, 8, -8
1:  between
    psq_l   3, 8(7), 0, 0
    psq_l   6, 8(8), 0, 0
    ps_madds0 3, 4, 2, 3
    ps_madds0 6, 5, 2, 6
    psq_stu 3, 8(7), 0, 0
    psq_stu 6, 8(8), 0, 0
    bdnz    1b
    mr      3, 4
    blr
    .size ps2_spu2_mix_wet, . - ps2_spu2_mix_wet

/* a level for each sample (env, 16-bit), into both sums, and the sample with its level alone into raw */
    .globl ps2_spu2_mix_env
    .type ps2_spu2_mix_env, @function
ps2_spu2_mix_env:
    run_begin
    lwz     8, 20(3)
    lwz     12, 24(3)
    lwz     6, 28(3)
    psq_l   5, 40(3), 0, 0
    lwz     3, 0(3)
    addi    8, 8, -8
    addi    12, 12, -4
    addi    6, 6, -2
1:  between
    psq_lu  7, 2(6), 1, 7           /* the level, of one */
    psq_l   3, 8(7), 0, 0
    fmuls   2, 2, 7
    psq_l   6, 8(8), 0, 0
    stfsu   2, 4(12)
    ps_madds0 3, 4, 2, 3
    ps_madds0 6, 5, 2, 6
    psq_stu 3, 8(7), 0, 0
    psq_stu 6, 8(8), 0, 0
    bdnz    1b
    mr      3, 4
    blr
    .size ps2_spu2_mix_env, . - ps2_spu2_mix_env

/* void ps2_spu2_split16(const float *pairs, int16_t *left, int16_t *right, unsigned count): clamped */
    .globl ps2_spu2_split16
    .type ps2_spu2_split16, @function
ps2_spu2_split16:
    gqr_set
    mtctr   6
    addi    3, 3, -8
    addi    4, 4, -2
    addi    5, 5, -2
1:  psq_lu  0, 8(3), 0, 0
    psq_stu 0, 2(4), 1, 6
    ps_merge11 1, 0, 0
    psq_stu 1, 2(5), 1, 6
    bdnz    1b
    blr
    .size ps2_spu2_split16, . - ps2_spu2_split16

/* void ps2_spu2_to16(const float *in, int16_t *out, unsigned pairs): clamped, two at a time */
    .globl ps2_spu2_to16
    .type ps2_spu2_to16, @function
ps2_spu2_to16:
    gqr_set
    mtctr   5
    addi    3, 3, -8
    addi    4, 4, -4
1:  psq_lu  0, 8(3), 0, 0
    psq_stu 0, 4(4), 0, 6
    bdnz    1b
    blr
    .size ps2_spu2_to16, . - ps2_spu2_to16

/* void ps2_spu2_decode(const uint16_t *words, int16_t *out, const float *coef, int16_t *state)
   A block of a voice's samples: 7 words of four bits a sample into 28 samples. A sample is its four bits' value
   (ps2_spu2_nibble) times the shift's scale (coef[2]), plus the last sample times coef[0] and the one before times
   coef[1]; the store clamps it and cuts its fraction, and what was stored is the next one's last sample. state: the
   last sample and the one before, in and out. */
    .macro  sample rotate, last, before
    rlwinm  8, 7, \rotate, 26, 29
    lfsx    0, 9, 8
    fmuls   6, \last, 3
    fmadds  6, \before, 4, 6
    fmadds  6, 0, 5, 6
    psq_stu 6, 2(4), 1, 6
    psq_l   \before, 0(4), 1, 6      /* (the one before is not needed again: its register takes the new sample) */
    .endm

    .globl ps2_spu2_decode
    .type ps2_spu2_decode, @function
ps2_spu2_decode:
    gqr_set
    lis     9, ps2_spu2_nibble@ha
    psq_l   1, 0(6), 1, 6           /* f1: the last sample */
    addi    9, 9, ps2_spu2_nibble@l
    psq_l   2, 2(6), 1, 6           /* f2: the one before */
    lfs     3, 0(5)
    lfs     4, 4(5)
    lfs     5, 8(5)
    li      0, 7
    mtctr   0
    addi    3, 3, -2
    addi    4, 4, -2
1:  lhzu    7, 2(3)
    sample  2, 1, 2
    sample  30, 2, 1
    sample  26, 1, 2
    sample  22, 2, 1
    bdnz    1b
    psq_st  1, 0(6), 1, 6
    psq_st  2, 2(6), 1, 6
    blr
    .size ps2_spu2_decode, . - ps2_spu2_decode

/* void ps2_spu2_out(const float *sum0, const float *sum1, const float *master, int16_t *out, int16_t *ring_left,
                     int16_t *ring_right, unsigned count)
   The two cores' sums times their master volumes (master: core 0's left and right, core 1's), added and clamped into
   out (left, right, ...); core 0's alone into the two rings (what core 1 takes in). */
    .globl ps2_spu2_out
    .type ps2_spu2_out, @function
ps2_spu2_out:
    gqr_set
    psq_l   2, 0(5), 0, 0
    psq_l   4, 8(5), 0, 0
    mtctr   9
    addi    3, 3, -8
    addi    4, 4, -8
    addi    6, 6, -4
    addi    7, 7, -2
    addi    8, 8, -2
1:  psq_lu  0, 8(3), 0, 0
    psq_lu  1, 8(4), 0, 0
    ps_mul  0, 0, 2
    psq_stu 0, 2(7), 1, 6
    ps_merge11 3, 0, 0
    psq_stu 3, 2(8), 1, 6
    ps_madd 0, 1, 4, 0
    psq_stu 0, 4(6), 0, 6
    bdnz    1b
    blr
    .size ps2_spu2_out, . - ps2_spu2_out
