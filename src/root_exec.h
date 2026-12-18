#pragma once
/* Shell scripts run as root through the Homebrew Channel's public exec method (webOS only). The
 * reply arrives on the main loop. */
#include <stdbool.h>

typedef void (*RootExecReply)(void *context, bool ok, const char *output);

/* False when the call couldn't be made (then on_reply isn't called). */
bool root_exec(const char *script, RootExecReply on_reply, void *context);
/* Runs the main loop until *done or timeout_ms passes: for calls that must finish before exit. */
void root_exec_wait(const volatile bool *done, int timeout_ms);
