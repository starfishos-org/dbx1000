#pragma once 

#include "global.h"
#include "helper.h"

class workload;
class ycsb_query;
class tpcc_query;

class base_query {
public:
	virtual void init(uint64_t thd_id, workload * h_wl) = 0;
	uint64_t waiting_time;
	uint64_t part_num;
	uint64_t * part_to_access;
};

// All the querise for a particular thread.
class Query_thd {
public:
	void init(workload * h_wl, int thread_id);
	base_query * get_next_query();
#if WORKLOAD == YCSB
	ycsb_query * queries;
#else
	tpcc_query * queries;
#endif
	// Field order matters: each Query_thd is _mm_malloc'd on its own 64-byte
	// boundary and pad exists to keep everything up to it inside that one
	// cache line.  Putting the 8-byte members first leaves no alignment hole,
	// so 8 + 8 + 8 + 4 + 36 is exactly CL_SIZE.  (With q_idx first the
	// compiler inserts 4 bytes of padding before request_cnt and the struct
	// spills into a second line, which is what pad is there to prevent.)
	uint64_t request_cnt;
	uint64_t wrap_cnt;
	int q_idx;
	char pad[CL_SIZE - sizeof(void *) - 2 * sizeof(uint64_t) - sizeof(int)];
	drand48_data buffer;
};

// TODO we assume a separate task queue for each thread in order to avoid 
// contention in a centralized query queue. In reality, more sofisticated 
// queue model might be implemented.
class Query_queue {
public:
	void init(workload * h_wl);
	void alloc_thread_array(workload * h_wl);
	void init_per_thread(int thread_id);
	Query_thd *get_thread_query(uint64_t thd_id);
	base_query * get_next_query(uint64_t thd_id);
	// How often workers ran off the end of their pre-generated query stream
	// and restarted it.  Under a fixed measurement window this is not rare:
	// the stream is sized for WARMUP/thread + MAX_TXN_PER_PART queries, and a
	// worker that outruns that replays queries the warmup phase already
	// touched, which makes the measured interval more cache- and
	// DSM-friendly than a fresh stream.  Print it so the effect is visible in
	// the log instead of being invisible in the throughput number.
	void print_wrap_stats();

private:
	static void * threadInitQuery(void * This);

	Query_thd ** all_queries;
	workload * _wl;
	static int _next_tid;
};
