#pragma once

#include <zephyr/net/http/client.h>
#include <zephyr/posix/netdb.h>

#include "json_definitions.h"

void dump_addrinfo(const struct addrinfo *ai);

void http_get_example(const char *hostname, const char *path);

int json_get_example(const char *hostname, const char *path, struct json_example_object *result);

int json_post_example(const char *hostname, const char *path, struct json_example_payload *payload, struct json_example_object *result);
