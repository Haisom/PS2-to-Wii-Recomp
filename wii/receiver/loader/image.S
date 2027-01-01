/* SPDX-License-Identifier: MIT */
/* The first Wiiload launch carries the smaller resident DOL with it. */
    .section .rodata.xi_image, "a"
    .balign 32
    .globl xi_image
    .globl xi_image_end
xi_image:
    .incbin XI_RECEIVER_IMAGE
xi_image_end:
