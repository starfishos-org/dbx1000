#include "cxl_access_prof.h"

#if CXL_ACCESS_PROF_ACTIVE

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <atomic>
#include <sched.h>

extern "C" int usys_snapshot_cxl_bitmap(unsigned long base,
					 unsigned long npages, void *bitmap);
extern "C" int usys_get_machine_id();

CxlprofSlot cxlprof_slots[CXLPROF_MAX_THREADS];
__thread CxlprofSlot *cxlprof_self = NULL;

bool cxlprof_enabled = false;
uintptr_t cxlprof_base = 0;
size_t cxlprof_npages = 0;
unsigned char *cxlprof_bitmaps[NUM_MACHINES];

enum CxlprofSnapshotState {
	CXLPROF_SNAPSHOT_UNCLAIMED = 0,
	CXLPROF_SNAPSHOT_CLAIMED = 1,
	CXLPROF_SNAPSHOT_READY = 2,
	CXLPROF_SNAPSHOT_FAILED = -1,
};

static std::atomic<int> cxlprof_snapshot_state[NUM_MACHINES];
static size_t cxlprof_bitmap_nbytes = 0;
static bool cxlprof_validation_mode = false;

static std::atomic<int> cxlprof_next_slot(0);
static std::atomic<uintptr_t> cxlprof_lo(UINTPTR_MAX);
static std::atomic<uintptr_t> cxlprof_hi(0);

#define CXLPROF_MAX_SPAN (64UL << 30)

CxlprofSlot *cxlprof_attach()
{
	int machine = usys_get_machine_id();
	if (machine < 0 || machine >= NUM_MACHINES)
		return NULL;

	int idx = cxlprof_next_slot.fetch_add(1);
	if (idx >= CXLPROF_MAX_THREADS)
		return NULL;
	cxlprof_slots[idx].machine = (uint64_t)machine;
	cxlprof_self = &cxlprof_slots[idx];
	return cxlprof_self;
}

void cxlprof_observe_alloc(const void *p, size_t size)
{
	if (!p)
		return;

	uintptr_t lo = (uintptr_t)p;
	uintptr_t hi = lo + size;
	uintptr_t cur = cxlprof_lo.load(std::memory_order_relaxed);
	while (lo < cur
	       && !cxlprof_lo.compare_exchange_weak(cur, lo,
						    std::memory_order_relaxed))
		;
	cur = cxlprof_hi.load(std::memory_order_relaxed);
	while (hi > cur
	       && !cxlprof_hi.compare_exchange_weak(cur, hi,
						    std::memory_order_relaxed))
		;
}

int cxlprof_prepare_snapshot(const char *tag)
{
	__atomic_store_n(&cxlprof_enabled, false, __ATOMIC_RELEASE);
	cxlprof_validation_mode = false;

	uintptr_t lo = cxlprof_lo.load(std::memory_order_relaxed);
	uintptr_t hi = cxlprof_hi.load(std::memory_order_relaxed);

	if (hi <= lo) {
		printf("[cxlprof] %s: no row payloads observed; nothing to map\n",
		       tag);
		return -1;
	}

	uintptr_t base = lo & ~(uintptr_t)0xFFF;
	size_t span = (size_t)(hi - base);
	if (span > CXLPROF_MAX_SPAN) {
		printf("[cxlprof] %s: payload span %zu MB exceeds the cap; "
		       "not mapping\n", tag, span >> 20);
		return -1;
	}
	size_t npages = (span + 0xFFF) >> 12;
	size_t nbytes = (npages + 7) / 8;

	cxlprof_base = base;
	cxlprof_npages = npages;
	cxlprof_bitmap_nbytes = nbytes;
	for (int machine = 0; machine < NUM_MACHINES; machine++)
		cxlprof_snapshot_state[machine].store(
			CXLPROF_SNAPSHOT_UNCLAIMED, std::memory_order_relaxed);

	printf("[cxlprof] %s: range 0x%lx +%zu pages (%zu MB), "
	       "%d bitmaps of %zu KB\n",
	       tag, (unsigned long)base, npages, span >> 20, NUM_MACHINES,
	       nbytes >> 10);
	return 0;
}

int cxlprof_prepare_validation(const char *tag)
{
	__atomic_store_n(&cxlprof_enabled, false, __ATOMIC_RELEASE);
	if (!cxlprof_base || !cxlprof_npages || !cxlprof_bitmap_nbytes) {
		printf("[cxlprof] %s: no measurement bitmap to validate\n", tag);
		return -1;
	}

	for (int machine = 0; machine < NUM_MACHINES; machine++)
		cxlprof_snapshot_state[machine].store(
			CXLPROF_SNAPSHOT_UNCLAIMED, std::memory_order_relaxed);
	cxlprof_validation_mode = true;

	printf("[cxlprof] %s: validating fixed range 0x%lx +%zu pages, "
	       "%d bitmaps of %zu KB\n",
	       tag, (unsigned long)cxlprof_base, cxlprof_npages, NUM_MACHINES,
	       cxlprof_bitmap_nbytes >> 10);
	return 0;
}

void cxlprof_snapshot_local(const char *tag)
{
	int machine = usys_get_machine_id();
	if (machine < 0 || machine >= NUM_MACHINES) {
		printf("[cxlprof] %s: invalid snapshot machine id %d\n",
		       tag, machine);
		return;
	}

	int expected = CXLPROF_SNAPSHOT_UNCLAIMED;
	if (cxlprof_snapshot_state[machine].compare_exchange_strong(
		    expected, CXLPROF_SNAPSHOT_CLAIMED,
		    std::memory_order_acq_rel)) {
		unsigned char *bitmap = cxlprof_bitmaps[machine];
		if (!bitmap) {
			bitmap = (unsigned char *)malloc(cxlprof_bitmap_nbytes);
			cxlprof_bitmaps[machine] = bitmap;
		}
		if (!bitmap) {
			printf("[cxlprof] %s: machine %d cannot allocate %zu KB "
			       "bitmap\n", tag, machine,
			       cxlprof_bitmap_nbytes >> 10);
			cxlprof_snapshot_state[machine].store(
				CXLPROF_SNAPSHOT_FAILED, std::memory_order_release);
			return;
		}

		/* Preserve the live bitmap until the validation syscall compares it. */
		if (!cxlprof_validation_mode)
			memset(bitmap, 0, cxlprof_bitmap_nbytes);
		printf("[cxlprof] %s: machine %d snapshot start\n",
		       tag, machine);
		fflush(stdout);
		int ret = usys_snapshot_cxl_bitmap(
			(unsigned long)cxlprof_base,
			(unsigned long)cxlprof_npages, bitmap);
		if (ret != 0) {
			printf("[cxlprof] %s: machine %d snapshot failed: %d\n",
			       tag, machine, ret);
			cxlprof_snapshot_state[machine].store(
				CXLPROF_SNAPSHOT_FAILED, std::memory_order_release);
			return;
		}

		size_t on_cxl = 0;
		for (size_t i = 0; i < cxlprof_npages; i++)
			if (bitmap[i >> 3]
			    & (unsigned char)(1u << (i & 7)))
				on_cxl++;
		printf("[cxlprof] %s: machine %d snapshot ready, "
		       "pages on CXL %zu/%zu (%.2f%%)\n",
		       tag, machine, on_cxl, cxlprof_npages,
		       cxlprof_npages
			       ? 100.0 * (double)on_cxl / (double)cxlprof_npages
			       : 0.0);
		cxlprof_snapshot_state[machine].store(
			CXLPROF_SNAPSHOT_READY, std::memory_order_release);
		return;
	}

	while (cxlprof_snapshot_state[machine].load(std::memory_order_acquire)
	       == CXLPROF_SNAPSHOT_CLAIMED)
		sched_yield();
}

static int cxlprof_check_snapshot_ready(const char *tag)
{
	int ready = 0;
	for (int machine = 0; machine < NUM_MACHINES; machine++) {
		int state = cxlprof_snapshot_state[machine].load(
			std::memory_order_acquire);
		if (state == CXLPROF_SNAPSHOT_READY)
			ready++;
		else
			printf("[cxlprof] %s: machine %d bitmap not ready "
			       "(state=%d)\n", tag, machine, state);
	}

	printf("[cxlprof] %s: bitmap readiness %d/%d%s\n", tag, ready,
	       NUM_MACHINES, ready == NUM_MACHINES ? " OK" : " FAILED");
	if (ready != NUM_MACHINES)
		return -1;
	return 0;
}

int cxlprof_start_measurement(const char *tag)
{
	if (cxlprof_check_snapshot_ready(tag) != 0)
		return -1;

	cxlprof_reset();
	__atomic_store_n(&cxlprof_enabled, true, __ATOMIC_RELEASE);
	printf("[cxlprof] %s: counters cleared; measurement enabled\n", tag);
	return 0;
}

int cxlprof_finish_snapshot(const char *tag)
{
	int ret = cxlprof_check_snapshot_ready(tag);
	printf("[cxlprof] %s: live bitmap validation %s\n",
	       tag, ret == 0 ? "complete" : "FAILED");
	return ret;
}

void cxlprof_reset()
{
	memset(cxlprof_slots, 0, sizeof(cxlprof_slots));
	for (int i = 0; i < CXLPROF_MAX_THREADS; i++)
		cxlprof_slots[i].machine = UINT64_MAX;
	cxlprof_next_slot.store(0, std::memory_order_relaxed);
}

void cxlprof_report(const char *tag)
{
	struct MachineTotals {
		uint64_t workers;
		uint64_t cxl;
		uint64_t dram;
		uint64_t out_of_range;
		uint64_t cxl_bytes;
		uint64_t dram_bytes;
	};
	MachineTotals totals[NUM_MACHINES] = {};
	uint64_t invalid_workers = 0;

	int used_slots = cxlprof_next_slot.load(std::memory_order_relaxed);
	if (used_slots > CXLPROF_MAX_THREADS)
		used_slots = CXLPROF_MAX_THREADS;
	for (int i = 0; i < used_slots; i++) {
		const CxlprofSlot &s = cxlprof_slots[i];
		if (s.machine >= NUM_MACHINES) {
			invalid_workers++;
			continue;
		}
		MachineTotals &m = totals[s.machine];
		m.workers++;
		m.cxl += s.cxl;
		m.dram += s.dram;
		m.out_of_range += s.out_of_range;
		m.cxl_bytes += s.cxl_bytes;
		m.dram_bytes += s.dram_bytes;
	}

	MachineTotals all = {};
	for (int machine = 0; machine < NUM_MACHINES; machine++) {
		const MachineTotals &m = totals[machine];
		uint64_t classified = m.cxl + m.dram;
		uint64_t observed = classified + m.out_of_range;
		uint64_t bytes = m.cxl_bytes + m.dram_bytes;
		printf("[cxlprof] %s: machine %d workers=%lu/%d%s accesses "
		       "cxl=%lu dram=%lu out_of_range=%lu cxl_share=%.2f%% "
		       "dram_share=%.2f%% coverage=%.2f%%\n",
		       tag, machine, (unsigned long)m.workers,
		       THREADS_PER_MACHINE,
		       m.workers == THREADS_PER_MACHINE ? " OK" : " FAILED",
		       (unsigned long)m.cxl,
		       (unsigned long)m.dram, (unsigned long)m.out_of_range,
		       classified
			       ? 100.0 * (double)m.cxl / (double)classified
			       : 0.0,
		       classified
			       ? 100.0 * (double)m.dram / (double)classified
			       : 0.0,
		       observed
			       ? 100.0 * (double)classified / (double)observed
			       : 0.0);
		printf("[cxlprof] %s: machine %d bytes cxl=%lu dram=%lu "
		       "total=%lu cxl_share=%.2f%% dram_share=%.2f%%\n",
		       tag, machine, (unsigned long)m.cxl_bytes,
		       (unsigned long)m.dram_bytes, (unsigned long)bytes,
		       bytes ? 100.0 * (double)m.cxl_bytes / (double)bytes : 0.0,
		       bytes ? 100.0 * (double)m.dram_bytes / (double)bytes : 0.0);
		all.workers += m.workers;
		all.cxl += m.cxl;
		all.dram += m.dram;
		all.out_of_range += m.out_of_range;
		all.cxl_bytes += m.cxl_bytes;
		all.dram_bytes += m.dram_bytes;
	}

	uint64_t classified = all.cxl + all.dram;
	uint64_t observed = classified + all.out_of_range;
	uint64_t bytes = all.cxl_bytes + all.dram_bytes;
	printf("[cxlprof] %s: all machines workers=%lu/%d invalid=%lu%s\n",
	       tag, (unsigned long)all.workers, THREAD_CNT,
	       (unsigned long)invalid_workers,
	       all.workers == THREAD_CNT && invalid_workers == 0
		       ? " OK" : " FAILED");
	printf("[cxlprof] %s: all machines accesses cxl=%lu dram=%lu "
	       "out_of_range=%lu cxl_share=%.2f%% dram_share=%.2f%% "
	       "coverage=%.2f%%\n",
	       tag, (unsigned long)all.cxl, (unsigned long)all.dram,
	       (unsigned long)all.out_of_range,
	       classified ? 100.0 * (double)all.cxl / (double)classified : 0.0,
	       classified ? 100.0 * (double)all.dram / (double)classified : 0.0,
	       observed ? 100.0 * (double)classified / (double)observed : 0.0);
	printf("[cxlprof] %s: all machines bytes cxl=%lu dram=%lu total=%lu "
	       "(%lu MB) cxl_share=%.2f%% dram_share=%.2f%%\n",
	       tag, (unsigned long)all.cxl_bytes,
	       (unsigned long)all.dram_bytes, (unsigned long)bytes,
	       (unsigned long)(bytes >> 20),
	       bytes ? 100.0 * (double)all.cxl_bytes / (double)bytes : 0.0,
	       bytes ? 100.0 * (double)all.dram_bytes / (double)bytes : 0.0);
}

#endif
