/* SPDX-License-Identifier: MIT
   The Wii's link for a recompiled PS2 title: devkitPPC's rvl.ld with a second code segment in MEM2.
   The generated code of a title does not fit MEM1's 24 MB beside the runtime, so the part of it in
   libps2game_hi.a (a named title's libps2game_<name>_hi.a) goes above the guest's memories (wii/host/runner_wii.h), with the
   never-run blocks of the units that stay in MEM1; MEM2's heap starts behind it.
   The link passes -T with this file (in place of the compiler's own rvl.ld) and -L<this folder> for the INCLUDE at
   the end (ps2wii_common.ld: devkitPPC's common part, kept here); --relax makes the
   branch islands between the two banks. */

PHDRS {
	stub PT_LOAD FLAGS(5);
	hitext PT_LOAD FLAGS(5);
}

SECTIONS {

	. = 0x00003400;

	.stub : {
		KEEP(*(.stub))
	} :stub = 0

	/* MEM2, above the guest's memories (PS2WII_HITEXT_AT, runner_wii.h; a build that keeps part of them in MEM1
	   says where with --defsym) */
	PROVIDE(__ps2wii_hitext_at = 0x92420000);
	. = __ps2wii_hitext_at;

	.hitext : {
		*libps2game*_hi.a:*(.text .text.* .rodata .rodata.* .gnu.linkonce.t.* .gnu.linkonce.r.*)
		/* (the stretches of the units in MEM1 that no run of the title's cover began: PS2_COLD_BLOCKS,
		   ps2/unit_memory.hpp; the compiler's section for the blocks it counts as never run) */
		*libps2game*.a:*(.text.unlikely._ZN3gen*)
		. = ALIGN(32);
	} :hitext = 0
	__ps2wii_hitext_end = .;

	. = 0x80003f00;

}

PROVIDE_HIDDEN( __Arena2Lo    = ALIGN(__ps2wii_hitext_end, 0x1000) );
/* (the top 64 KB of MEM2's arena out of the heap: the crash report's mailbox, PS2WII_CRASH_BOX, runner_wii.h) */
PROVIDE_HIDDEN( __Arena2Hi    = 0x933d0000 );
PROVIDE_HIDDEN( __ipcbufferLo = 0x933e0000 );
PROVIDE_HIDDEN( __ipcbufferHi = 0x93400000 );

INCLUDE ps2wii_common.ld

/* A program past the end of either memory links without a word and never starts. (What is left is the heap: a title
   needs megabytes of it, so this is the least, not enough.) */
ASSERT(__Arena1Lo + 0x100000 <= __Arena1Hi, "The program does not fit MEM1: raise PS2_HI_SHARE, or list fewer hot units (wii/tools/explore.py --busy)")
ASSERT(__Arena2Lo + 0x100000 <= __Arena2Hi, "The program does not fit MEM2: lower PS2_HI_SHARE, or look for code translated twice (wii/tools/windows.py fold)")
