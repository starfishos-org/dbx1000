#include <sched.h>
#include "query.h"
#include "mem_alloc.h"
#include "wl.h"
#include "table.h"
#include "ycsb_query.h"
#include "tpcc_query.h"
#include "tpcc_helper.h"
#include "placement.h"

/*************************************************/
//     class Query_queue
/*************************************************/
int Query_queue::_next_tid;

void 
Query_queue::alloc_thread_array(workload * h_wl) {
	all_queries = static_cast<Query_thd **>(
		dbx_shared_calloc(g_thread_cnt, sizeof(*all_queries)));
	_wl = h_wl;
	_next_tid = 0;

#if WORKLOAD == YCSB	
	ycsb_query::calculateDenom();
#elif WORKLOAD == TPCC
	// tpcc_buffer will be allocated later in PHASE_WORKLOAD_INIT
	// No need to check it here
#endif
}

void 
Query_queue::init(workload * h_wl) {
	all_queries = static_cast<Query_thd **>(
		dbx_shared_calloc(g_thread_cnt, sizeof(*all_queries)));
	_wl = h_wl;
	_next_tid = 0;
	

#if WORKLOAD == YCSB	
	ycsb_query::calculateDenom();
#elif WORKLOAD == TPCC
	// Note: This old init() function is not used in the new design
	// We use alloc_thread_array() + worker threads instead
	assert(tpcc_buffer != NULL);
#endif
	int64_t begin = get_server_clock();
	pthread_t p_thds[g_thread_cnt];
	for (UInt32 i = 0; i < g_thread_cnt; i++) {
		pthread_create(&p_thds[i], NULL, threadInitQuery, this);
	}
	// threadInitQuery(this);
	for (uint32_t i = 0; i < g_thread_cnt; i++) {
		pthread_join(p_thds[i], NULL);
	}
	int64_t end = get_server_clock();
	printf("Query Queue Init Time %f\n", 1.0 * (end - begin) / 1000000000UL);
}

void 
Query_queue::init_per_thread(int thread_id) {	
	all_queries[thread_id] = (Query_thd *) _mm_malloc(sizeof(Query_thd), 64);
	all_queries[thread_id]->init(_wl, thread_id);
}

base_query *
Query_queue::get_next_query(uint64_t thd_id) {
	base_query * query = get_thread_query(thd_id)->get_next_query();
	return query;
}

Query_thd *Query_queue::get_thread_query(uint64_t thd_id) {
	assert(thd_id < g_thread_cnt && all_queries[thd_id] != NULL);
	return all_queries[thd_id];
}

void
Query_queue::print_wrap_stats() {
	uint64_t total = 0;
	uint64_t worst = 0;
	for (uint32_t tid = 0; tid < g_thread_cnt; tid ++) {
		uint64_t w = all_queries[tid]->wrap_cnt;
		total += w;
		if (w > worst)
			worst = w;
	}
	printf("[query] stream_len=%lu wraps_total=%lu wraps_max_per_thread=%lu\n",
	       (unsigned long)all_queries[0]->request_cnt,
	       (unsigned long)total,
	       (unsigned long)worst);
	if (worst > 0)
		printf("[query] NOTE: workers replayed their pre-generated query "
		       "stream; the measured interval is not a fresh stream\n");
}

void *
Query_queue::threadInitQuery(void * This) {
	Query_queue * query_queue = (Query_queue *)This;
	uint32_t tid = ATOM_FETCH_ADD(_next_tid, 1);

	query_queue->init_per_thread(tid);
	return NULL;
}

/*************************************************/
//     class Query_thd
/*************************************************/

void 
Query_thd::init(workload * h_wl, int thread_id) {
	q_idx = 0;
	wrap_cnt = 0;
	request_cnt = WARMUP / g_thread_cnt + MAX_TXN_PER_PART + 4;
#if ABORT_BUFFER_ENABLE
    request_cnt += ABORT_BUFFER_SIZE;
#endif
#if WORKLOAD == YCSB	
	queries = (ycsb_query *) 
		mem_allocator.alloc(sizeof(ycsb_query) * request_cnt, thread_id);
	srand48_r(thread_id + 1, &buffer);
#elif WORKLOAD == TPCC
	queries = (tpcc_query *) _mm_malloc(sizeof(tpcc_query) * request_cnt, 64);
#endif
	for (UInt32 qid = 0; qid < request_cnt; qid ++) {
#if WORKLOAD == YCSB	
		new(&queries[qid]) ycsb_query();
		queries[qid].init(thread_id, h_wl, this);
#elif WORKLOAD == TPCC
		new(&queries[qid]) tpcc_query();
		queries[qid].init(thread_id, h_wl);
#endif
	}
}

base_query *
Query_thd::get_next_query() {
	// Under a fixed-duration window a worker can outlive its pre-generated
	// query stream, so wrap instead of running off the end of the array.
	// Counted, not silent: see Query_queue::print_wrap_stats().
	if ((uint64_t)q_idx >= request_cnt) {
		q_idx = 0;
		wrap_cnt ++;
	}
	base_query * query = &queries[q_idx++];
	return query;
}
