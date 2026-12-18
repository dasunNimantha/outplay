#pragma once
/* Files on the TV: USB drives (webOS mounts each partition at /tmp/usb/<disk>/<partition>) and
 * the developer storage folder used for test files. */
#include <stdbool.h>
#include <stddef.h>

#include "entries.h"

#define LOCAL_USB_ROOT "/tmp/usb"
#define LOCAL_TEST_FOLDER "/media/developer/temp/outplay"

/* Adds one ENTRY_DRIVE per mounted USB partition (and the test folder when present) under usb_root.
   Drives are named from the disk's vendor and model under sys_block ("/sys/block"). */
void local_add_drives(EntryList *list, const char *usb_root, const char *sys_block, const char *test_folder);
/* "SanDisk Ultra" from vendor "SanDisk " and model "Ultra Fit       "; "" when both are empty or
   only placeholders ("VendorCo", "ProductCode", "Generic"). */
void drive_display_name(const char *vendor, const char *model, char *out, size_t size);
/* The name a drive card shows: its volume label unless that is a default ("New Volume", "NO NAME"),
   then vendor and model, then "32 GB USB drive", then "USB drive". */
void drive_card_name(const char *label, const char *vendor, const char *model, int64_t size_bytes, char *out, size_t size);
/* Lists folders and playable files in path (hidden files skipped), sorted. */
bool local_list(const char *path, EntryList *list, char *error, size_t error_size);
