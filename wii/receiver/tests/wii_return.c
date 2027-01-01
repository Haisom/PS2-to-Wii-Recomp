/*
 * SPDX-License-Identifier: MIT
 * Hardware test for the trip from the receiver to a build and back.
 */
#include <gccore.h>
#include <stdio.h>

#include "loader/return_area.h"

int main(void)
{
	GXRModeObj *mode;
	void *xfb;

	if ((uintptr_t)SYS_GetArena2Hi() > XI_RETURN_AT)
		SYS_SetArena2Hi((void *)XI_RETURN_AT);
	VIDEO_Init();
	mode = VIDEO_GetPreferredMode(NULL);
	xfb = MEM_K0_TO_K1(SYS_AllocateFramebuffer(mode));
	console_init(xfb, 20, 20, mode->fbWidth, mode->xfbHeight,
		     mode->fbWidth * VI_DISPLAY_PIX_SZ);
	VIDEO_Configure(mode);
	VIDEO_SetNextFramebuffer(xfb);
	VIDEO_SetBlack(false);
	VIDEO_Flush();
	VIDEO_WaitVSync();
	if (xi_return_stub_is_loader() && xi_return_area_valid())
		printf("\n\n  XI return test. Returning to the receiver...\n");
	else
		printf("\n\n  No receiver found. Check where you sent this.\n");
	for (int i = 0; i < 180; i++)
		VIDEO_WaitVSync();
	return 0;
}
