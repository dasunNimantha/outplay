#pragma once
/* What this TV lets Outplay do, found out at startup: rooted TVs run Outplay's root scripts through the
 * Homebrew Channel (USB drives in its jail on webOS 9+, SMB/NFS mounts); others don't. */
#include <stdbool.h>

/* Asks once; on_done runs on the main loop when the answer is in. Logs what the TV is. */
void capabilities_probe(void (*on_done)(void));
/* Whether the probe has answered. */
bool capabilities_known(void);
/* Root scripts work (false until known, and on the laptop). */
bool capability_root(void);
/* The TV plays Dolby Vision (tv.model.supportDolbyVisionHDR); false on the laptop. Waits up to 1.5 s
 * for the probe's answer, so call it from the player thread, never the main loop that delivers it. */
bool capability_dolby_vision(void);
