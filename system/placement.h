#pragma once

#include <stddef.h>

/* Explicit placement is reserved for objects whose sharing semantics are
 * known to DBx1000. Default allocations continue to follow the Figure 13
 * user-memory policy selected by the kernel configuration. */
void *dbx_default_alloc(size_t size);
void *dbx_default_calloc(size_t count, size_t size);
void *dbx_shared_alloc(size_t size);
void *dbx_shared_calloc(size_t count, size_t size);
void dbx_placement_free(void *ptr);

