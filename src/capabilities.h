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
/* Whether the TV plays Dolby Vision (tv.model.supportDolbyVisionHDR): 1 yes, 0 no, -1 not answered yet.
 * The answer is delivered on the main loop, so never wait for it there. */
int capability_dolby_vision(void);
/* Stops waiting: "no" from now on, unless the answer still arrives. */
void capability_dolby_vision_give_up(void);
