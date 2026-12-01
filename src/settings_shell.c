/*
 * Shell commands for the persistent settings:
 *
 *   config erase    delete every stored setting (Wi-Fi, MQTT, anything else)
 *
 * See settings_erase.h: no reboot is needed for the store itself, but values
 * already loaded into RAM (the current Wi-Fi connection, the MQTT broker until
 * its next reconnect) stay in use until the device reboots.
 */

#include <zephyr/kernel.h>
#include <zephyr/shell/shell.h>

#include "settings_erase.h"

static void print_deleted(const char *key, void *arg)
{
    shell_print((const struct shell *)arg, "Deleted %s", key);
}

static int cmd_erase(const struct shell *sh, size_t argc, char **argv)
{
    size_t deleted;
    int ret;

    ARG_UNUSED(argc);
    ARG_UNUSED(argv);

    ret = settings_erase_all(print_deleted, (void *)sh, &deleted);
    if (ret != 0)
    {
        shell_error(sh, "Erase failed after %u setting(s) (%d)", (unsigned)deleted, ret);
        return ret;
    }

    shell_print(sh, "Erased %u setting(s). Reboot to apply: kernel reboot cold", (unsigned)deleted);
    return 0;
}

SHELL_STATIC_SUBCMD_SET_CREATE(sub_config,
                               SHELL_CMD_ARG(erase, NULL, "Delete all stored settings (Wi-Fi, MQTT, ...)",
                                             cmd_erase, 1, 0),
                               SHELL_SUBCMD_SET_END);

SHELL_CMD_REGISTER(config, &sub_config, "Persistent settings", NULL);
