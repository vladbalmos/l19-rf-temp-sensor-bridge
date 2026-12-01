#include "settings_erase.h"

#include <errno.h>
#include <string.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/settings/settings.h>

LOG_MODULE_REGISTER(settings_erase);

/* Keys collected per pass; more keys just take more passes. */
#define ERASE_BATCH_KEYS 8
/* Stops a key that cannot be deleted from looping forever. */
#define ERASE_MAX_PASSES 32

struct erase_batch
{
    char names[ERASE_BATCH_KEYS][SETTINGS_FULL_NAME_LEN];
    size_t count;
};

/* Static: ~0.5 KB that would otherwise sit on the caller's stack. Guarded by erase_lock. */
static struct erase_batch batch;
static K_MUTEX_DEFINE(erase_lock);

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

static int erase_locked(settings_erase_cb on_deleted, void *arg, size_t *deleted)
{
    int ret;

    /* No-op if main already did it. */
    ret = settings_subsys_init();
    if (ret != 0)
    {
        LOG_ERR("Failed to initialize settings (%d)", ret);
        return ret;
    }

    for (int pass = 0; pass < ERASE_MAX_PASSES; pass++)
    {
        batch.count = 0;

        ret = settings_load_subtree_direct(NULL, collect_key, &batch);
        if (ret != 0)
        {
            LOG_ERR("Failed to read settings (%d)", ret);
            return ret;
        }

        if (batch.count == 0)
        {
            return 0;
        }

        for (size_t i = 0; i < batch.count; i++)
        {
            ret = settings_delete(batch.names[i]);
            if (ret != 0)
            {
                LOG_ERR("Failed to delete '%s' (%d)", batch.names[i], ret);
                return ret;
            }

            if (on_deleted != NULL)
            {
                on_deleted(batch.names[i], arg);
            }
            (*deleted)++;
        }
    }

    LOG_ERR("Settings still present after %d passes", ERASE_MAX_PASSES);
    return -EIO;
}

int settings_erase_all(settings_erase_cb on_deleted, void *arg, size_t *deleted)
{
    size_t count = 0;
    int ret;

    k_mutex_lock(&erase_lock, K_FOREVER);
    ret = erase_locked(on_deleted, arg, &count);
    k_mutex_unlock(&erase_lock);

    if (deleted != NULL)
    {
        *deleted = count;
    }

    return ret;
}
