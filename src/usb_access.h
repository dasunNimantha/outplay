#pragma once
/* USB drives inside Outplay's webOS jail. webOS hot-plug mounts a drive into other copies of the jail
 * but not the one Outplay runs in, so Outplay sees an empty folder. As root, through the Homebrew
 * Channel's public exec method, Outplay binds each mounted drive into its own jail read-only, and
 * removes those binds when the drive goes away and when Outplay quits. It also reads the drives'
 * names, which the jail hides (/sys and the volume labels). */
#include <stdbool.h>
#include <stddef.h>

/* Whether drives need this at all (webOS jails); false on the laptop preview. */
bool usb_access_jailed(void);
/* Brings the jail's drives in line with the TV's; on_done runs when the answer arrives. */
void usb_access_sync(void (*on_done)(void));
bool usb_access_busy(void);
/* Removes Outplay's binds (waits up to a second for the answer). */
void usb_access_release(void);
/* Label or vendor and model for a partition ("sda/sda1"), as the TV last reported it; NULL when unknown. */
const char *usb_access_label(const char *partition);
const char *usb_access_model(const char *disk);
