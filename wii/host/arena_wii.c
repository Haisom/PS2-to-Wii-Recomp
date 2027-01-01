/* MEM2's heap bounds, from the linker script (host/ld/rvl.ld, loader/ld/rvl.ld) whichever libogc links the program.

   Up to 3.1.0 libogc takes them from the script's __Arena2Lo and __Arena2Hi. 3.2.1 takes them from low memory, where the
   system's own values (90000800 up) are, unless the program defines these two variables: its heap then lies over the
   guest's memory and the code in MEM2, and malloc's lists are overwritten (seen in Dolphin, 2026-12-31: DSI in _free_r).
   An older libogc does not read them.

   A source of each executable, not of a library: libogc's weak definitions would keep an archive's member out. In
   .sdata, because libogc reaches them through r13. */
extern char __Arena2Lo[], __Arena2Hi[];

__attribute__((used, section(".sdata"))) void *__myArena2Lo = __Arena2Lo;
__attribute__((used, section(".sdata"))) void *__myArena2Hi = __Arena2Hi;
