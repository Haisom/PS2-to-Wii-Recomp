/* SPDX-License-Identifier: MIT
   The loader's link (boot.dol): devkitPPC's rvl.ld as it is, but with this repository's copy of the common part
   (wii/host/ld/ps2wii_common.ld), so that its .sbss starts on 32 bytes whichever devkitPPC links it. The link passes
   -T with this file (in place of the compiler's own rvl.ld) and -L wii/host/ld, after which the INCLUDE is found. */

/*--------------------------------------------------------------------------------
	** Linker script for Wii homebrew **
--------------------------------------------------------------------------------*/

PHDRS {
	stub PT_LOAD FLAGS(5);
}

SECTIONS {

	/* stub is loaded at physical address 0x00003400 (though both 0x80003400 and 0x00003400 are equivalent for IOS) */
	/* This can also be used to load an arbitrary standalone stub at an arbitrary address in memory, for any purpose */
	/* Use -Wl,--section-start,.stub=0xADDRESS to change */
	. = 0x00003400;

	.stub : {
		KEEP(*(.stub))
	} :stub = 0

	/* Default base address */
	/* Use -Wl,--section-start,.init=0xADDRESS to change */
	. = 0x80003f00;

}

PROVIDE_HIDDEN( __Arena2Lo    = 0x90002000 );
PROVIDE_HIDDEN( __Arena2Hi    = 0x933e0000 );
PROVIDE_HIDDEN( __ipcbufferLo = 0x933e0000 );
PROVIDE_HIDDEN( __ipcbufferHi = 0x93400000 );

INCLUDE ps2wii_common.ld
