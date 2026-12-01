/*
 * Shell commands for the persistent settings:
 *
 *   config erase    delete every stored setting (Wi-Fi, MQTT, anything else)
 *
 * Keys are deleted one by one with settings_delete instead of erasing the
 * flash partition, so NVS stays mounted and consistent and no reboot is
 * needed for the store itself. Values already loaded into RAM (the current
 * Wi-Fi connection, the MQTT broker until its next reconnect) stay in use
 * until the device reboots.
 */

#include <errno.h>
#include <string.h>
#include <zephyr/kernel.h>
#include <zephyr/settings/settings.h>
#include <zephyr/shell/shell.h>

/* Keys collected per pass; more keys just take more passes. */
#define ERASE_BATCH_KEYS 8
/* Stops a key that cannot be deleted from looping forever. */
#define ERASE_MAX_PASSES 32

struct erase_batch
{
    char names[ERASE_BATCH_KEYS][SETTINGS_FULL_NAME_LEN];
    size_t count;
};

/* Static: ~0.5 KB that would otherwise sit on the shell thread's stack. */
static struct erase_batch batch;

/*
 * Collect key names only: deleting while the backend iterates over its
 * entries would change what it is iterating over.
 */
static int collect_key(const char *key, size_t len, settings_read_cb read_cb, void *cb_arg, void *param)
{
    struct erase_batch *b = param;

    ARG_UNUSED(len);
    ARG_UNUSED(read_cb);
    ARG_UNUSED(cb_arg);

    if (b->count < ERASE_BATCH_KEYS && strlen(key) < sizeof(b->names[0]))
    {
        strcpy(b->names[b->count], key);
        b->count++;
    }

    return 0;
}

static int cmd_erase(const struct shell *sh, size_t argc, char **argv)
{
    size_t deleted = 0;
    int ret;

    ARG_UNUSED(argc);
    ARG_UNUSED(argv);

    /* No-op if main already did it. */
    ret = settings_subsys_init();
    if (ret != 0)
    {
        shell_error(sh, "Failed to initialize settings (%d)", ret);
        return ret;
    }

    for (int pass = 0; pass < ERASE_MAX_PASSES; pass++)
    {
        batch.count = 0;

        ret = settings_load_subtree_direct(NULL, collect_key, &batch);
        if (ret != 0)
        {
            shell_error(sh, "Failed to read settings (%d)", ret);
            return ret;
        }

        if (batch.count == 0)
        {
            shell_print(sh, "Erased %u setting(s). Reboot to apply: kernel reboot cold", (unsigned)deleted);
            return 0;
        }

        for (size_t i = 0; i < batch.count; i++)
        {
            ret = settings_delete(batch.names[i]);
            if (ret != 0)
            {
                shell_error(sh, "Failed to delete '%s' (%d)", batch.names[i], ret);
                return ret;
            }

            shell_print(sh, "Deleted %s", batch.names[i]);
            deleted++;
        }
    }

    shell_error(sh, "Settings still present after %d passes", ERASE_MAX_PASSES);
    return -EIO;
}

SHELL_STATIC_SUBCMD_SET_CREATE(sub_config,
                               SHELL_CMD_ARG(erase, NULL, "Delete all stored settings (Wi-Fi, MQTT, ...)",
                                             cmd_erase, 1, 0),
                               SHELL_SUBCMD_SET_END);

SHELL_CMD_REGISTER(config, &sub_config, "Persistent settings", NULL);
