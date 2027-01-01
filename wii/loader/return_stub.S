/* SPDX-License-Identifier: MIT
   The loader's reload stub (wl/platform/return_area.h): copied to 0x80001800 with go.S's code right behind it, where
   libogc's exit and __reload jump. It looks like the Homebrew Channel's to libogc ("STUBHAXX" after its first word),
   carries the area's magic after that, quiets what could still write memory (an exit has shut the system down, a
   crash's __reload has not: the GPU's FIFO reads stopped and its command processor reset, the audio DMA stopped, the
   DSP halted), then falls into go.S with
   the loader's DOL in MEM2 as both its header and its copy. Only relative branches. */
    .section .rodata.ps2wii_ret, "a"
    .align 5
    .globl ps2wii_ret
    .globl ps2wii_ret_end
ps2wii_ret:
    b       1f
    .ascii  "STUBHAXX"
    .long   0x54355254            /* WL_RETURN_MAGIC: the stub is the loader's */
1:  mfmsr   3
    rlwinm  3, 3, 0, 17, 15       /* external interrupts off */
    mtmsr   3
    isync
    lis     4, 0xCC00
    lhz     5, 2(4)               /* the command processor's control: the GPU's FIFO reads off */
    rlwinm  5, 5, 0, 16, 30
    sth     5, 2(4)
    /* the GPU's command processor reset, as libogc's GX_AbortFrame does it: a crash leaves it in the middle of a
       command, and the next program's GX then waited for a token that never came and hung (seen on the console) */
    li      5, 1
    stw     5, 0x3018(4)
    mftb    6
2:  mftb    7
    subf    7, 6, 7
    cmplwi  7, 200
    blt     2b
    li      5, 0
    stw     5, 0x3018(4)
    mftb    6
3:  mftb    7
    subf    7, 6, 7
    cmplwi  7, 50
    blt     3b
    lhz     5, 0x5036(4)          /* the audio DMA's control: off */
    rlwinm  5, 5, 0, 17, 31
    sth     5, 0x5036(4)
    lhz     5, 0x500A(4)          /* the DSP's control: halted, its interrupt bits left alone */
    andi.   5, 5, 0xFF57
    ori     5, 5, 4
    sth     5, 0x500A(4)
    sync
    lis     3, 0x9337             /* WL_RETURN_DOL_AT = 0x93372000 */
    ori     3, 3, 0x2000
    mr      4, 3
ps2wii_ret_end:
