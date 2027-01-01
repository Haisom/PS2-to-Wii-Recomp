/* SPDX-License-Identifier: MIT
   --host-cost (main_wii.cpp): loops of one kind of instruction each, to learn what an emulator's host pays for them.
   The console's own time is the same for most of them; a translator's is not (Dolphin: a single-precision operation
   several times an integer one, an indirect branch a lookup). Each takes the number of iterations (not 0). */

    .text

    .macro LOOP name
    .globl hc_\name
    .type hc_\name, @function
hc_\name:
    .endm

    .macro FLOATS
    stwu        1, -64(1)
    lis         4, 0x3F00           /* 0.5 */
    stw         4, 8(1)
    lis         4, 0x3F80           /* 1.0 */
    stw         4, 12(1)
    lis         4, 0x3FC0           /* 1.5 */
    stw         4, 16(1)
    stw         4, 20(1)
    lfs         1, 12(1)
    lfs         2, 8(1)
    lfs         3, 12(1)
    lfs         4, 16(1)
    lfs         5, 8(1)
    psq_l       6, 8(1), 0, 0
    psq_l       7, 16(1), 0, 0
    ps_merge00  1, 1, 1
    ps_merge00  2, 2, 2
    ps_merge00  3, 3, 3
    .endm

    .macro DONE
    addi        1, 1, 64
    blr
    .endm

LOOP int
    mtctr       3
1:  add         4, 4, 5
    xor         5, 5, 4
    rlwinm      6, 4, 3, 0, 28
    addi        4, 6, 1
    bdnz        1b
    blr

/* a test whose branch is not taken, and the same with the branch hopping over a jump (a compiler's way to a label
   further than a conditional branch reaches): a translator ends its block at a branch that is taken */
LOOP straight
    mtctr       3
    li          6, -1
1:  add         4, 4, 5
    cmpw        4, 6
    beq-        2f
    xor         5, 5, 4
    ori         4, 5, 1
    cmpw        5, 6
    beq-        2f
    bdnz        1b
2:  blr

LOOP hop
    mtctr       3
    li          6, -1
1:  add         4, 4, 5
    cmpw        4, 6
    bne+        3f
    b           2f
3:  xor         5, 5, 4
    ori         4, 5, 1
    cmpw        5, 6
    bne+        4f
    b           2f
4:  bdnz        1b
2:  blr

LOOP mem
    stwu        1, -64(1)
    mtctr       3
1:  lwz         4, 8(1)
    stw         4, 12(1)
    lwz         5, 16(1)
    stw         5, 20(1)
    bdnz        1b
    DONE

LOOP membrx
    stwu        1, -64(1)
    mtctr       3
    addi        7, 1, 8
    li          8, 4
1:  lwbrx       4, 0, 7
    stwbrx      4, 8, 7
    lhbrx       5, 0, 7
    sthbrx      5, 8, 7
    bdnz        1b
    DONE

LOOP membyte
    stwu        1, -64(1)
    mtctr       3
1:  lbz         4, 8(1)
    stb         4, 12(1)
    lha         5, 16(1)
    sth         5, 20(1)
    bdnz        1b
    DONE

LOOP carry
    mtctr       3
1:  addc        4, 4, 5
    adde        6, 6, 7
    subfc       5, 4, 5
    subfe       7, 6, 7
    bdnz        1b
    blr

LOOP mul
    mtctr       3
1:  mullw       4, 4, 5
    mulhwu      6, 4, 5
    addi        5, 6, 3
    srawi       4, 5, 2
    bdnz        1b
    blr

LOOP compare
    mtctr       3
1:  cmpw        4, 5
    bgt         2f
    addi        4, 4, 1
2:  cmplwi      1, 4, 100
    blt         1, 3f
    li          4, 0
3:  bdnz        1b
    blr

LOOP fsingle
    FLOATS
    mtctr       3
1:  fmadds      1, 1, 2, 3
    fmuls       4, 1, 2
    fadds       1, 4, 3
    fsubs       5, 1, 4
    bdnz        1b
    DONE

LOOP fdouble
    FLOATS
    mtctr       3
1:  fmadd       1, 1, 2, 3
    fmul        4, 1, 2
    fadd        1, 4, 3
    fsub        5, 1, 4
    bdnz        1b
    DONE

LOOP paired
    FLOATS
    mtctr       3
1:  ps_madd     1, 1, 2, 3
    ps_mul      4, 1, 2
    ps_add      1, 4, 3
    ps_sub      5, 1, 4
    bdnz        1b
    DONE

LOOP fload
    FLOATS
    mtctr       3
1:  lfs         1, 8(1)
    lfs         2, 12(1)
    stfs        1, 24(1)
    stfs        2, 28(1)
    bdnz        1b
    DONE

/* (a value that was computed, stored as a single) */
LOOP fstore
    FLOATS
    mtctr       3
1:  fadds       1, 2, 3
    stfs        1, 24(1)
    fmuls       4, 2, 3
    stfs        4, 28(1)
    bdnz        1b
    DONE

LOOP pload
    FLOATS
    mtctr       3
1:  psq_l       1, 8(1), 0, 0
    psq_l       2, 16(1), 0, 0
    psq_st      1, 24(1), 0, 0
    psq_st      2, 32(1), 0, 0
    bdnz        1b
    DONE

LOOP ftoi
    FLOATS
    mtctr       3
1:  fctiwz      1, 4
    stfd        1, 24(1)
    lwz         4, 28(1)
    add         5, 5, 4
    bdnz        1b
    DONE

LOOP itof
    FLOATS
    lis         6, 0x4330
    stw         6, 24(1)
    mtctr       3
1:  xoris       4, 5, 0x8000
    stw         4, 28(1)
    lfd         1, 24(1)
    fsub        1, 1, 2
    frsp        1, 1
    bdnz        1b
    DONE

LOOP fselect
    FLOATS
    mtctr       3
1:  fsub        1, 2, 3
    fsel        4, 1, 2, 3
    fabs        5, 4
    fneg        1, 5
    bdnz        1b
    DONE

LOOP fcompare
    FLOATS
    mtctr       3
1:  fcmpu       0, 2, 3
    bgt         2f
    fmr         4, 2
2:  fcmpu       1, 3, 2
    blt         1, 3f
    fmr         5, 3
3:  bdnz        1b
    DONE

LOOP fdivide
    FLOATS
    mtctr       3
1:  fdivs       1, 3, 4
    fdivs       5, 4, 2
    bdnz        1b
    DONE

/* an indirect branch an iteration (an interpreter's dispatch, a switch) */
LOOP indirect
    lis         5, 2f@ha
    addi        5, 5, 2f@l
1:  mtctr       5
    bctr
2:  addic.      3, 3, -1
    bne         1b
    blr

/* a call and its return */
LOOP call
    mflr        0
    stwu        1, -16(1)
    stw         0, 20(1)
1:  bl          4f
    addic.      3, 3, -1
    bne         1b
    lwz         0, 20(1)
    addi        1, 1, 16
    mtlr        0
    blr
4:  blr

/* a call through a pointer and its return */
LOOP callptr
    mflr        0
    stwu        1, -16(1)
    stw         0, 20(1)
    lis         5, 4f@ha
    addi        5, 5, 4f@l
1:  mtctr       5
    bctrl
    addic.      3, 3, -1
    bne         1b
    lwz         0, 20(1)
    addi        1, 1, 16
    mtlr        0
    blr
4:  blr

/* a call that saves and restores as a compiled function does */
LOOP callframe
    mflr        0
    stwu        1, -16(1)
    stw         0, 20(1)
1:  bl          4f
    addic.      3, 3, -1
    bne         1b
    lwz         0, 20(1)
    addi        1, 1, 16
    mtlr        0
    blr
4:  stwu        1, -32(1)
    mflr        0
    stw         0, 36(1)
    stw         31, 28(1)
    stw         30, 24(1)
    lwz         30, 24(1)
    lwz         31, 28(1)
    lwz         0, 36(1)
    mtlr        0
    addi        1, 1, 32
    blr

/* a sum or product in double precision stored as a single: as it is (the store cuts the fraction), and rounded first */
LOOP fdstore
    FLOATS
    mtctr       3
1:  fadd        1, 2, 3
    stfs        1, 24(1)
    fmul        4, 2, 3
    stfs        4, 28(1)
    bdnz        1b
    DONE

LOOP fdround
    FLOATS
    mtctr       3
1:  fadd        1, 2, 3
    frsp        1, 1
    stfs        1, 24(1)
    fmul        4, 2, 3
    frsp        4, 4
    stfs        4, 28(1)
    bdnz        1b
    DONE

/* a point through a matrix (three results of three multiply-adds each): in single precision, in double precision
   rounded at the end, the same stored as it is, and in paired singles (four results) */
    .macro XFORM madd
    lfs         6, 8(1)
    lfs         7, 12(1)
    lfs         8, 16(1)
    \madd       9, 1, 6, 4
    \madd       10, 2, 6, 4
    \madd       11, 3, 6, 4
    \madd       9, 2, 7, 9
    \madd       10, 3, 7, 10
    \madd       11, 1, 7, 11
    \madd       9, 3, 8, 9
    \madd       10, 1, 8, 10
    \madd       11, 2, 8, 11
    .endm

LOOP xform_s
    FLOATS
    mtctr       3
1:  XFORM       fmadds
    stfs        9, 24(1)
    stfs        10, 28(1)
    stfs        11, 32(1)
    bdnz        1b
    DONE

LOOP xform_d
    FLOATS
    mtctr       3
1:  XFORM       fmadd
    frsp        9, 9
    frsp        10, 10
    frsp        11, 11
    stfs        9, 24(1)
    stfs        10, 28(1)
    stfs        11, 32(1)
    bdnz        1b
    DONE

LOOP xform_dr
    FLOATS
    mtctr       3
1:  XFORM       fmadd
    stfs        9, 24(1)
    stfs        10, 28(1)
    stfs        11, 32(1)
    bdnz        1b
    DONE

LOOP xform_ps
    FLOATS
    mtctr       3
1:  psq_l       6, 8(1), 0, 0
    psq_l       7, 16(1), 1, 0
    ps_madds0   9, 1, 6, 4
    ps_madds0   10, 2, 6, 4
    ps_madds1   9, 3, 6, 9
    ps_madds1   10, 1, 6, 10
    ps_madds0   9, 2, 7, 9
    ps_madds0   10, 3, 7, 10
    psq_st      9, 24(1), 0, 0
    psq_st      10, 32(1), 0, 0
    bdnz        1b
    DONE

/* an integer made a float: through a quantized load (a byte, GQR 2 set for it here) */
LOOP itofq
    FLOATS
    mfspr       6, 914
    lis         4, 4
    ori         4, 4, 4
    mtspr       914, 4
    mtctr       3
1:  stb         5, 28(1)
    psq_l       1, 28(1), 1, 2
    addi        5, 5, 1
    fadds       2, 2, 1
    bdnz        1b
    mtspr       914, 6
    DONE

/* loads alone, by what is loaded: an ordinary number, a zero, an integer's bits (a denormal) */
    .macro LOADS name, insn, w0, w1
LOOP \name
    FLOATS
    lis         4, \w0
    ori         4, 4, \w1
    stw         4, 24(1)
    stw         4, 28(1)
    stw         4, 32(1)
    stw         4, 36(1)
    mtctr       3
1:  \insn       1, 24(1)
    \insn       2, 28(1)
    \insn       4, 32(1)
    \insn       5, 36(1)
    bdnz        1b
    DONE
    .endm

    LOADS       lfs_number, lfs, 0x3FC0, 0
    LOADS       lfs_zero, lfs, 0, 0
    LOADS       lfs_integer, lfs, 0, 0x1234

    .macro PLOADS name, w0, w1
LOOP \name
    FLOATS
    lis         4, \w0
    ori         4, 4, \w1
    stw         4, 24(1)
    stw         4, 28(1)
    stw         4, 32(1)
    stw         4, 36(1)
    mtctr       3
1:  psq_l       1, 24(1), 0, 0
    psq_l       2, 32(1), 0, 0
    psq_l       4, 24(1), 1, 0
    psq_l       5, 32(1), 1, 0
    bdnz        1b
    DONE
    .endm

    PLOADS      psq_number, 0x3FC0, 0
    PLOADS      psq_zero, 0, 0
    PLOADS      psq_integer, 0, 0x1234

/* xform_ps without the fused multiply-add: a multiply and an add each */
LOOP xform_ps2
    FLOATS
    mtctr       3
1:  psq_l       6, 8(1), 0, 0
    psq_l       7, 16(1), 1, 0
    ps_muls0    9, 1, 6
    ps_muls0    10, 2, 6
    ps_add      9, 9, 4
    ps_add      10, 10, 4
    ps_muls1    11, 3, 6
    ps_muls1    12, 1, 6
    ps_add      9, 9, 11
    ps_add      10, 10, 12
    ps_muls0    11, 2, 7
    ps_muls0    12, 3, 7
    ps_add      9, 9, 11
    ps_add      10, 10, 12
    psq_st      9, 24(1), 0, 0
    psq_st      10, 32(1), 0, 0
    bdnz        1b
    DONE

/* the same sums in double precision on both halves is not there: a pair is two singles. Scalar doubles, four results */
LOOP xform_d4
    FLOATS
    mtctr       3
1:  lfs         6, 8(1)
    lfs         7, 12(1)
    lfs         8, 16(1)
    fmadd       9, 1, 6, 4
    fmadd       10, 2, 6, 4
    fmadd       11, 3, 6, 4
    fmadd       12, 5, 6, 4
    fmadd       9, 2, 7, 9
    fmadd       10, 3, 7, 10
    fmadd       11, 1, 7, 11
    fmadd       12, 5, 7, 12
    fmadd       9, 3, 8, 9
    fmadd       10, 1, 8, 10
    fmadd       11, 2, 8, 11
    fmadd       12, 5, 8, 12
    frsp        9, 9
    frsp        10, 10
    frsp        11, 11
    frsp        12, 12
    stfs        9, 24(1)
    stfs        10, 28(1)
    stfs        11, 32(1)
    stfs        12, 36(1)
    bdnz        1b
    DONE

/* --mem-cost: stores of every indexed kind at an address, with the first register of the sum there or not (iterations,
   address): a translator may have left the second form to its interpreter. */
    .macro STORE_AT name, op, value
    .globl hc_at_\name
    .type hc_at_\name, @function
hc_at_\name:
    mtctr       3
    li          6, 0
    li          5, 0
    lfd         1, 0(4)
1:  \op         \value
    addi        5, 5, 1
    bdnz        1b
    blr
    .endm

STORE_AT stwbrx_0, stwbrx, "5, 0, 4"
STORE_AT stwbrx_r, stwbrx, "5, 4, 6"
STORE_AT sthbrx_0, sthbrx, "5, 0, 4"
STORE_AT sthbrx_r, sthbrx, "5, 4, 6"
STORE_AT stwx_0, stwx, "5, 0, 4"
STORE_AT stwx_r, stwx, "5, 4, 6"
STORE_AT stbx_0, stbx, "5, 0, 4"
STORE_AT stfiwx_0, stfiwx, "1, 0, 4"
STORE_AT stfiwx_r, stfiwx, "1, 4, 6"
STORE_AT stfdx_0, stfdx, "1, 0, 4"
STORE_AT stfdx_r, stfdx, "1, 4, 6"
STORE_AT stfsx_0, stfsx, "1, 0, 4"
STORE_AT lwbrx_0, lwbrx, "7, 0, 4"
STORE_AT lhbrx_0, lhbrx, "7, 0, 4"
STORE_AT lfdx_0, lfdx, "2, 0, 4"
STORE_AT lfsx_0, lfsx, "2, 0, 4"
STORE_AT lwzx_0, lwzx, "7, 0, 4"
STORE_AT stw_d, stw, "5, 0(4)"
