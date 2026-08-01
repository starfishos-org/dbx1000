#include "global.h"
#include "ycsb.h"
#include "tpcc.h"
#include "test.h"
#include "thread.h"
#include "manager.h"
#include "mem_alloc.h"
#include "query.h"
#include "plock.h"
#include "occ.h"
#include "vll.h"

void * f(void *);

thread_t ** m_thds;

#ifdef CHCORE
extern "C" {
	extern int usys_print_vmspace_stats(void);
}
#endif

// defined in parser.cpp
void parser(int argc, char * argv[]);

int main(int argc, char* argv[])
{
	parser(argc, argv);

	#ifdef CHCORE
		// int aff = get_bind_cpu_id(0);
		int aff = 0;
		set_affinity(aff);
		DBX_LOG("main thread bind cpu %d\n", aff);
	#endif
	
	mem_allocator.init(g_part_cnt, MEM_SIZE / g_part_cnt); 
	stats.init();
	glob_manager = (Manager *) _mm_malloc(sizeof(Manager), 64);
	glob_manager->init();
	if (g_cc_alg == DL_DETECT) 
		dl_detector.init();
	DBX_LOG("mem_allocator initialized!\n");
	workload * m_wl;
	switch (WORKLOAD) {
		case YCSB :
			m_wl = new ycsb_wl; break;
		case TPCC :
			m_wl = new tpcc_wl; break;
		case TEST :
			m_wl = new TestWorkload; 
			((TestWorkload *)m_wl)->tick();
			break;
		default:
			assert(false);
	}
	// Initialize workload schema (without table data)
	m_wl->init();
	DBX_LOG("workload schema initialized!\n");
	
	uint64_t thd_cnt = g_thread_cnt;
	pthread_t p_thds[thd_cnt];
	m_thds = new thread_t * [thd_cnt];
	for (uint32_t i = 0; i < thd_cnt; i++)
		m_thds[i] = (thread_t *) _mm_malloc(sizeof(thread_t), 64);
	
	// query_queue should be the last one to be initialized!!!
	// because it collects txn latency
	query_queue = (Query_queue *) _mm_malloc(sizeof(Query_queue), 64);
	if (WORKLOAD != TEST) {
		query_queue->alloc_thread_array(m_wl);
	}
	
	pthread_barrier_init( &warmup_bar, NULL, g_thread_cnt );
	pthread_barrier_init( &phase_barrier, NULL, g_thread_cnt + 1 ); // +1 for main thread
	
#if CC_ALG == HSTORE
	part_lock_man.init();
#elif CC_ALG == OCC
	occ_man.init();
#elif CC_ALG == VLL
	vll_man.init();
#endif

	for (uint32_t i = 0; i < thd_cnt; i++) 
		m_thds[i]->init(i, m_wl);

	// Prepare workload data structures BEFORE creating threads
	DBX_LOG("Preparing workload data structures...\n");
	#if WORKLOAD == YCSB
		((ycsb_wl *)m_wl)->init_table_with_worker_threads();
	#elif WORKLOAD == TPCC
		((tpcc_wl *)m_wl)->init_table_with_worker_threads();
	#endif
	
	// Create worker threads once
	DBX_LOG("Creating worker threads...\n");
	for (uint32_t i = 0; i < thd_cnt; i++) {
		uint64_t vid = i;
		DBX_LOG("Creating worker thread %lu\n", vid);
		pthread_create(&p_thds[i], NULL, f, (void *)vid);
	}
	
	// Wait for all worker threads to be ready (initial synchronization)
	DBX_LOG("Waiting for all worker threads to be ready...\n");
	pthread_barrier_wait(&phase_barrier);
	
	// Phase 0: Workload table initialization
	DBX_LOG("Phase 0: Workload table initialization start!\n");
	// current_work_phase is already PHASE_WORKLOAD_INIT (initial value)
	DBX_LOG("[Main] Releasing workers for WORKLOAD_INIT\n");
	pthread_barrier_wait(&phase_barrier);  // Release workers to start
	DBX_LOG("[Main] Waiting for workers to complete WORKLOAD_INIT\n");
	pthread_barrier_wait(&phase_barrier);  // Wait for workers to complete
	#if WORKLOAD == YCSB
		enable_thread_mem_pool = false;
		mem_allocator.unregister();
	#endif
	DBX_LOG("Phase 0: Workload table initialization finished!\n");
	fflush(stdout);
	
	#ifdef CHCORE
		usys_print_vmspace_stats();
	#endif
	
	// Phase 1: Query initialization
	DBX_LOG("Phase 1: Query initialization start!\n");
	DBX_LOG("[Main] Setting phase to QUERY_INIT\n");
	current_work_phase.store(PHASE_QUERY_INIT);
	DBX_LOG("[Main] main thread executed set phase=%d (!= 0)\n", (int)PHASE_QUERY_INIT);
	DBX_LOG("[Main] Releasing workers for QUERY_INIT\n");
	pthread_barrier_wait(&phase_barrier);  // Release workers to start
	DBX_LOG("[Main] Waiting for workers to complete QUERY_INIT\n");
	pthread_barrier_wait(&phase_barrier);  // Wait for workers to complete
	DBX_LOG("Phase 1: Query initialization finished!\n");

	// Phase 2: Warmup
	if (WARMUP > 0) {
		DBX_LOG("Phase 2: WARMUP start!\n");
		DBX_LOG("[Main] Setting phase to WARMUP\n");
		current_work_phase.store(PHASE_WARMUP);
		DBX_LOG("[Main] main thread executed set phase=%d (!= 0)\n", (int)PHASE_WARMUP);
		DBX_LOG("[Main] Releasing workers for WARMUP\n");
		pthread_barrier_wait(&phase_barrier);  // Release workers to start
		DBX_LOG("[Main] Waiting for workers to complete WARMUP\n");
		pthread_barrier_wait(&phase_barrier);  // Wait for workers to complete
		DBX_LOG("Phase 2: WARMUP finished!\n");
	}
	
	warmup_finish = true;
	pthread_barrier_init( &warmup_bar, NULL, g_thread_cnt );
#ifndef NOGRAPHITE
	CarbonBarrierInit(&enable_barrier, g_thread_cnt);
#endif

	#ifdef CHCORE
		usys_print_vmspace_stats();
	#endif

	// Phase 3: Execution
	DBX_LOG("Phase 3: Execution start!\n");
	DBX_LOG("[Main] Setting phase to EXEC\n");
	current_work_phase.store(PHASE_EXEC);
	DBX_LOG("[Main] main thread executed set phase=%d (!= 0)\n", (int)PHASE_EXEC);
	DBX_LOG("[Main] Setting start_exec flag\n");
	start_exec = true;
	DBX_LOG("[Main] Releasing workers for EXEC\n");
	pthread_barrier_wait(&phase_barrier);  // Release workers to start
	DBX_LOG("[Main] Workers released, starting timer\n");
	int64_t starttime = get_server_clock();
	DBX_LOG("[Main] Waiting for workers to complete EXEC\n");
	pthread_barrier_wait(&phase_barrier);  // Wait for workers to complete
	int64_t endtime = get_server_clock();

	#ifdef CHCORE
		// Steady-state footprint: CXL/shared usage AFTER the measurement phase
		printf("[Main] Steady-state vmspace stats (post-execution):\n");
		usys_print_vmspace_stats();
	#endif

	// Phase 4: Exit
	DBX_LOG("[Main] Setting phase to EXIT\n");
	current_work_phase.store(PHASE_EXIT);
	DBX_LOG("[Main] main thread executed set phase=%d (!= 0)\n", (int)PHASE_EXIT);
	DBX_LOG("[Main] Releasing workers to exit\n");
	pthread_barrier_wait(&phase_barrier);  // Release workers to exit
	
	// Wait for all threads to finish
	for (uint32_t i = 0; i < thd_cnt; i++) 
		pthread_join(p_thds[i], NULL);
	
	if (WORKLOAD != TEST) {
		printf("PASS! SimTime = %ld\n", endtime - starttime);
		if (STATS_ENABLE)
			stats.print();
		query_queue->print_wrap_stats();
	} else {
		((TestWorkload *)m_wl)->summarize();
	}
	printf("done\n");
	return 0;
}

void * f(void * id) {
	uint64_t tid = (uint64_t)id;
	m_thds[tid]->run();
	return NULL;
}
