#pragma once
/* Folders the viewer chose not to see while browsing, kept in hidden.json in the data folder.
 *
 * A folder is known by its key: its path, except on USB drives, where the TV's name for the drive
 * (/tmp/usb/sda/sda1) changes from one plugging to the next. There the key is "usb:" and the path on
 * the drive, so it means that path on any USB drive. */
#include <stdbool.h>

/* malloc'd. */
char *folder_id(const char *location);
/* The folder a key stands for, malloc'd: for a USB one, on the first drive under usb_root that has it
   (NULL when none does). Touches the drives, so not on the UI thread. */
char *folder_from_id(const char *key, const char *usb_root);

void hidden_open(const char *path);
void hidden_close(void);
bool hidden_has(const char *location);
/* Saved at once. */
void hidden_set(const char *location, bool hide);
int hidden_count(void);
