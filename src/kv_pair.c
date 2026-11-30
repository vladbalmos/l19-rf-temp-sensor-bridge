#include "kv_pair.h"

#include <errno.h>
#include <stdbool.h>
#include <string.h>

void kv_pair_init(struct kv_pair *pairs, size_t pairs_count)
{
    memset(pairs, 0, pairs_count * sizeof(*pairs));
}

static bool kv_has_key(const struct kv_pair *pairs, size_t count, const uint8_t *key, size_t key_len)
{
    for (size_t i = 0; i < count; i++)
    {
        if (pairs[i].key_len == key_len && memcmp(pairs[i].key, key, key_len) == 0)
        {
            return true;
        }
    }

    return false;
}

const struct kv_pair *kv_find(const struct kv_pair *pairs, size_t pairs_count, const char *key)
{
    size_t key_len = 0;

    if (pairs == NULL || key == NULL)
    {
        return NULL;
    }

    key_len = strlen(key);

    for (size_t i = 0; i < pairs_count; i++)
    {
        if (pairs[i].key_len == key_len && memcmp(pairs[i].key, key, key_len) == 0)
        {
            return &pairs[i];
        }
    }

    return NULL;
}

int kv_parse(struct kv_pair *pairs, size_t *found_pairs, const size_t max_pairs, const uint8_t *raw_data, size_t raw_data_len)
{
    const uint8_t *line = raw_data;
    const uint8_t *end = NULL;
    size_t count = 0;

    if (pairs == NULL || found_pairs == NULL || (raw_data == NULL && raw_data_len > 0))
    {
        return -EINVAL;
    }

    /* Stays 0 on every error path; set to the real count only on success. */
    *found_pairs = 0;

    if (raw_data_len == 0)
    {
        return 0;
    }

    end = raw_data + raw_data_len;

    while (line < end)
    {
        const uint8_t *newline = memchr(line, '\n', (size_t)(end - line));
        const uint8_t *next = newline != NULL ? newline + 1 : end;
        size_t line_len = (size_t)((newline != NULL ? newline : end) - line);
        const uint8_t *colon = NULL;
        const uint8_t *value = NULL;
        size_t key_len = 0;
        size_t value_len = 0;
        struct kv_pair *pair = NULL;

        /* Tolerate CRLF line endings. */
        if (line_len > 0 && line[line_len - 1] == '\r')
        {
            line_len--;
        }

        /* Skip blank lines, e.g. after a trailing newline. */
        if (line_len == 0)
        {
            line = next;
            continue;
        }

        /* Keys and values are stored NUL-terminated, so an embedded NUL would truncate them. */
        if (memchr(line, '\0', line_len) != NULL)
        {
            return -EINVAL;
        }

        /* Split on the first ':' only; values may contain ':'. */
        colon = memchr(line, ':', line_len);
        if (colon == NULL)
        {
            return -EINVAL;
        }

        key_len = (size_t)(colon - line);
        value = colon + 1;
        value_len = line_len - key_len - 1;

        if (key_len == 0)
        {
            return -EINVAL;
        }

        /* Leave room for the terminating NUL. */
        if (key_len >= KV_KEY_MAX_LEN || value_len >= KV_VALUE_MAX_LEN)
        {
            return -EMSGSIZE;
        }

        if (kv_has_key(pairs, count, line, key_len))
        {
            return -EEXIST;
        }

        if (count == max_pairs)
        {
            return -ENOBUFS;
        }

        pair = &pairs[count];
        memcpy(pair->key, line, key_len);
        pair->key[key_len] = '\0';
        pair->key_len = key_len;
        memcpy(pair->value, value, value_len);
        pair->value[value_len] = '\0';
        pair->value_len = value_len;
        count++;

        line = next;
    }

    *found_pairs = count;
    return 0;
}
