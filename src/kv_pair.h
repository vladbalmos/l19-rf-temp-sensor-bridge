#ifndef KV_PAIR_H_
#define KV_PAIR_H_

#include <stddef.h>
#include <stdint.h>

#define KV_KEY_MAX_LEN 33
#define KV_VALUE_MAX_LEN 129

struct kv_pair
{
    size_t key_len;
    size_t value_len;

    uint8_t key[KV_KEY_MAX_LEN];
    uint8_t value[KV_VALUE_MAX_LEN];
};

void kv_pair_init(struct kv_pair *pairs, size_t pairs_count);

/* Return the pair whose key equals the NUL-terminated key, or NULL if there is none. */
const struct kv_pair *kv_find(const struct kv_pair *pairs, size_t pairs_count, const char *key);

/*
 * Parse "key:value" lines separated by '\n' into pairs.
 *
 * Splits each line on its first ':' (values may contain ':'), allows empty
 * values, skips blank lines and strips a trailing '\r'. Keys and values are
 * stored NUL-terminated. Which keys are allowed is up to the caller.
 *
 * Returns 0 and sets *found_pairs on success. On error *found_pairs is 0,
 * the contents of pairs are unspecified, and the return value is:
 *   -EINVAL   bad arguments, a line without ':', an empty key, or an embedded NUL
 *   -EMSGSIZE a key >= KV_KEY_MAX_LEN or a value >= KV_VALUE_MAX_LEN bytes
 *   -EEXIST   the same key appears twice
 *   -ENOBUFS  more than max_pairs pairs
 */
int kv_parse(struct kv_pair *pairs, size_t *found_pairs, const size_t max_pairs, const uint8_t *raw_data, size_t raw_data_len);

#endif