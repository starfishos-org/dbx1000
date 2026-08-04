#include "placement.h"

#include <assert.h>
#include <stdint.h>
#include <string.h>
#include <sys/mman.h>

#define DBX_ALLOC_MAGIC UINT64_C(0x444258504c414345)
#define DBX_ALLOC_ALIGNMENT 64UL
#define DBX_PAGE_SIZE 4096UL

struct __attribute__((aligned(DBX_ALLOC_ALIGNMENT))) dbx_alloc_header {
	size_t mapping_size;
	uint64_t magic;
	char padding[DBX_ALLOC_ALIGNMENT - sizeof(size_t) - sizeof(uint64_t)];
};

static_assert(sizeof(dbx_alloc_header) == DBX_ALLOC_ALIGNMENT,
	      "placement header must preserve cache-line alignment");

static size_t align_up(size_t value, size_t alignment)
{
	assert(alignment != 0 && (alignment & (alignment - 1)) == 0);
	return (value + alignment - 1) & ~(alignment - 1);
}

static void *dbx_mmap_alloc(size_t size, bool shared)
{
	int flags = MAP_PRIVATE | MAP_ANONYMOUS;
	size_t total;
	dbx_alloc_header *header;

	assert(size > 0);
	assert(size <= SIZE_MAX - sizeof(*header));
	total = sizeof(*header) + size;
	assert(total <= SIZE_MAX - (DBX_PAGE_SIZE - 1));
	total = align_up(total, DBX_PAGE_SIZE);
#ifdef CHCORE
	if (shared)
		flags |= MAP_FLAG_SHARED;
#else
	(void)shared;
#endif
	header = static_cast<dbx_alloc_header *>(
		mmap(NULL, total, PROT_READ | PROT_WRITE, flags, -1, 0));
	assert(header != MAP_FAILED);
	header->mapping_size = total;
	header->magic = DBX_ALLOC_MAGIC;
	return header + 1;
}

void *dbx_default_alloc(size_t size)
{
	return dbx_mmap_alloc(size, false);
}

void *dbx_default_calloc(size_t count, size_t size)
{
	assert(count > 0 && size > 0 && count <= SIZE_MAX / size);
	void *ptr = dbx_default_alloc(count * size);
	memset(ptr, 0, count * size);
	return ptr;
}

void *dbx_shared_alloc(size_t size)
{
	return dbx_mmap_alloc(size, true);
}

void *dbx_shared_calloc(size_t count, size_t size)
{
	assert(count > 0 && size > 0 && count <= SIZE_MAX / size);
	void *ptr = dbx_shared_alloc(count * size);
	memset(ptr, 0, count * size);
	return ptr;
}

void dbx_placement_free(void *ptr)
{
	if (ptr == NULL)
		return;
	dbx_alloc_header *header = static_cast<dbx_alloc_header *>(ptr) - 1;
	assert(header->magic == DBX_ALLOC_MAGIC);
	size_t mapping_size = header->mapping_size;
	header->magic = 0;
	assert(munmap(header, mapping_size) == 0);
}
