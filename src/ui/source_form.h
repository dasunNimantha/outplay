#pragma once
/* The sheet for adding or editing a network source (DLNA, SMB, NFS), with an on-screen keyboard
 * for the remote. The browser checks the source (finds the server, mounts the share) and reports
 * back with source_form_set_status. */
#include <stdbool.h>

#include "../library/sources.h"
#include "keys.h"

typedef enum { FORM_NOTHING, FORM_CANCEL, FORM_SUBMIT, FORM_REMOVE } FormAction;

/* existing: the source being edited, or NULL to add one. */
void source_form_open(const NetSource *existing);
void source_form_close(void);
bool source_form_is_open(void);
FormAction source_form_key(const KeyPress *kp);
/* The pointer, in UI coordinates: pointing moves focus, a click acts. */
FormAction source_form_pointer(float x, float y, bool click);
/* Typed text (a keyboard, or the test control pipe) for the focused field. */
void source_form_text(const char *text);
/* The fields as a source; the caller frees it. */
NetSource source_form_value(void);
/* busy: checking the source; error: why it didn't work (NULL or "" for none). */
void source_form_set_status(bool busy, const char *error);
/* True while animating. */
bool source_form_animate(float dt);
void source_form_draw(void);
