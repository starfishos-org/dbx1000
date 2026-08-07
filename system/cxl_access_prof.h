#ifndef CXL_ACCESS_PROF_H
#define CXL_ACCESS_PROF_H

#include <stdint.h>
#include <stddef.h>

#include "config.h"

#if CXL_ACCESS_PROF && defined(CHCORE)
#define CXL_ACCESS_PROF_ACTIVE 1
#else
#define CXL_ACCESS_PROF_ACTIVE 0
#endif

#if CXL_ACCESS_PROF_ACTIVE

#define CXLPROF_MAX_THREADS 256

struct CxlprofSlot {
	uint64_t cxl;
	uint64_t dram;
	uint64_t out_of_range;
	uint64_t cxl_bytes;
	uint64_t dram_bytes;
	uint64_t machine;
	uint64_t pad[2];
};

extern CxlprofSlot cxlprof_slots[CXLPROF_MAX_THREADS];
extern __thread CxlprofSlot *cxlprof_self;

extern bool cxlprof_enabled;
extern uintptr_t cxlprof_base;
extern size_t cxlprof_npages;
extern unsigned char *cxlprof_bitmaps[NUM_MACHINES];

CxlprofSlot *cxlprof_attach();
void cxlprof_observe_alloc(const void *p, size_t size);
int cxlprof_prepare_snapshot(const char *tag);
int cxlprof_prepare_validation(const char *tag);
void cxlprof_snapshot_local(const char *tag);
int cxlprof_start_measurement(const char *tag);
int cxlprof_finish_snapshot(const char *tag);
void cxlprof_reset();
void cxlprof_report(const char *tag);

static inline void cxlprof_note(const void *p, size_t bytes)
{
	if (!__atomic_load_n(&cxlprof_enabled, __ATOMIC_ACQUIRE))
		return;

	CxlprofSlot *s = cxlprof_self;
	if (!s) {
		s = cxlprof_attach();
		if (!s)
			return;
	}

	uintptr_t v = (uintptr_t)p;
	if (v < cxlprof_base) {
		s->out_of_range++;
		return;
	}
	size_t idx = (v - cxlprof_base) >> 12;
	if (idx >= cxlprof_npages) {
		s->out_of_range++;
		return;
	}
	uint64_t machine = s->machine;
	if (machine >= NUM_MACHINES || !cxlprof_bitmaps[machine]) {
		s->out_of_range++;
		return;
	}
	if (__atomic_load_n(&cxlprof_bitmaps[machine][idx >> 3],
	                    __ATOMIC_ACQUIRE)
	    & (unsigned char)(1u << (idx & 7))) {
		s->cxl++;
		s->cxl_bytes += bytes;
	} else {
		s->dram++;
		s->dram_bytes += bytes;
	}
}

/*
 * Pointer-returning row APIs do not perform the caller's eventual load.  Touch
 * the first byte while profiling so a remote page fault and its live-bitmap
 * update complete before this logical row access is classified.
 */
static inline void cxlprof_touch_and_note(const void *p, size_t bytes)
{
	if (!__atomic_load_n(&cxlprof_enabled, __ATOMIC_ACQUIRE))
		return;
	(void)*(const volatile unsigned char *)p;
	cxlprof_note(p, bytes);
}

#else

static inline void cxlprof_note(const void *, size_t) {}
static inline void cxlprof_touch_and_note(const void *, size_t) {}
static inline void cxlprof_observe_alloc(const void *, size_t) {}
static inline int cxlprof_prepare_snapshot(const char *) { return -1; }
static inline int cxlprof_prepare_validation(const char *) { return -1; }
static inline void cxlprof_snapshot_local(const char *) {}
static inline int cxlprof_start_measurement(const char *) { return -1; }
static inline int cxlprof_finish_snapshot(const char *) { return -1; }
static inline void cxlprof_reset() {}
static inline void cxlprof_report(const char *) {}

#endif

#endif
