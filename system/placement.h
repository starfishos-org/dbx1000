#pragma once

#include <stddef.h>

void *dbx_default_alloc(size_t size);
void *dbx_default_calloc(size_t count, size_t size);
void *dbx_shared_alloc(size_t size);
void *dbx_shared_calloc(size_t count, size_t size);
void dbx_placement_free(void *ptr);
