#ifndef SETTINGS_ERASE_H_
#define SETTINGS_ERASE_H_

#include <stddef.h>

/* Called once per deleted key, from the erasing thread. */
typedef void (*settings_erase_cb)(const char *key, void *arg);

/*
 * Delete every stored setting (Wi-Fi, MQTT, anything else) with
 * settings_delete, so NVS stays mounted and consistent. Values already
 * loaded into RAM stay in use until the device reboots.
 *
 * on_deleted may be NULL. *deleted (if not NULL) gets the number of keys
 * deleted, also on failure. Returns 0 or a negative errno; failures are
 * logged. Thread context only (writes flash); calls are serialized.
 */
int settings_erase_all(settings_erase_cb on_deleted, void *arg, size_t *deleted);

#endif
