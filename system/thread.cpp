#include <sched.h>
#include "global.h"
#include "manager.h"
#include "thread.h"
#include "txn.h"
#include "wl.h"
#include "query.h"
#include "plock.h"
#include "occ.h"
#include "vll.h"
#include "ycsb_query.h"
#include "tpcc_query.h"
#include "mem_alloc.h"
#include "test.h"
#include "ycsb.h"
#include "tpcc.h"
#include "cxl_access_prof.h"

void thread_t::init(uint64_t thd_id, workload * workload) {
	_thd_id = thd_id;
	_wl = workload;
	srand48_r((_thd_id + 1) * get_sys_clock(), &buffer);
	_abort_buffer_size = ABORT_BUFFER_SIZE;
	_abort_buffer = (AbortBufferEntry *) _mm_malloc(sizeof(AbortBufferEntry) * _abort_buffer_size, 64); 
	for (int i = 0; i < _abort_buffer_size; i++)
		_abort_buffer[i].query = NULL;
	_abort_buffer_empty_slots = _abort_buffer_size;
	_abort_buffer_enable = (g_params["abort_buffer_enable"] == "true");
	_query_stream = NULL;
}

uint64_t thread_t::get_thd_id() { return _thd_id; }
uint64_t thread_t::get_host_cid() {	return _host_cid; }
void thread_t::set_host_cid(uint64_t cid) { _host_cid = cid; }
uint64_t thread_t::get_cur_cid() { return _cur_cid; }
void thread_t::set_cur_cid(uint64_t cid) {_cur_cid = cid; }

RC thread_t::run() {
#if !NOGRAPHITE
	_thd_id = CarbonGetTileId();
#endif
	#ifdef CHCORE
		int aff = get_bind_cpu_id(get_thd_id());
		// DBX_ELOG("work thread %lu get_bind_cpu_id %d\n", get_thd_id(), aff);
		set_affinity(aff);
		DBX_ELOG("work thread %lu bind cpu %d\n", get_thd_id(), aff);
	#endif

	// Wait for all threads to be created and main thread to be ready
	// This ensures all data structures are initialized before any work begins
	DBX_ELOG( "work thread %lu wait at phase_barrier\n", get_thd_id());
	pthread_barrier_wait(&phase_barrier);
	DBX_ELOG( "work thread %lu wait at phase_barrier done\n", get_thd_id());

	// Main worker loop: execute different phases based on current_work_phase
	while (true) {
		// Wait for main thread to set the next phase
		DBX_ELOG( "[Thread %lu] Waiting at phase_barrier before reading phase\n", get_thd_id());
		pthread_barrier_wait(&phase_barrier);
		
		WorkPhase phase = current_work_phase.load();
		DBX_ELOG( "[Thread %lu] Read phase = %d\n", get_thd_id(), (int)phase);
		
		if (phase == PHASE_EXIT) {
			DBX_ELOG( "[Thread %lu] Exiting\n", get_thd_id());
			return FINISH;
		}
		
		switch (phase) {
			case PHASE_WORKLOAD_INIT:
				DBX_ELOG( "[Thread %lu] Starting WORKLOAD_INIT\n", get_thd_id());
				do_workload_init();
				DBX_ELOG( "[Thread %lu] Finished WORKLOAD_INIT\n", get_thd_id());
				break;
			case PHASE_QUERY_INIT:
				DBX_ELOG( "[Thread %lu] Starting QUERY_INIT\n", get_thd_id());
				do_query_init();
				DBX_ELOG( "[Thread %lu] Finished QUERY_INIT\n", get_thd_id());
				break;
			case PHASE_WARMUP:
				DBX_ELOG( "[Thread %lu] Starting WARMUP\n", get_thd_id());
				do_warmup();
				DBX_ELOG( "[Thread %lu] Finished WARMUP\n", get_thd_id());
				break;
			case PHASE_CXL_SNAPSHOT:
				DBX_ELOG( "[Thread %lu] Starting CXL_SNAPSHOT\n", get_thd_id());
				cxlprof_snapshot_local("post-warmup");
				DBX_ELOG( "[Thread %lu] Finished CXL_SNAPSHOT\n", get_thd_id());
				break;
			case PHASE_EXEC:
				DBX_ELOG( "[Thread %lu] Starting EXEC\n", get_thd_id());
				do_exec();
				DBX_ELOG( "[Thread %lu] Finished EXEC\n", get_thd_id());
				break;
			case PHASE_CXL_VALIDATE:
				DBX_ELOG( "[Thread %lu] Starting CXL_VALIDATE\n", get_thd_id());
				cxlprof_snapshot_local("post-exec");
				DBX_ELOG( "[Thread %lu] Finished CXL_VALIDATE\n", get_thd_id());
				break;
			default:
				DBX_ELOG( "[Thread %lu] Unknown phase %d\n", get_thd_id(), (int)phase);
				break;
		}
		
		// Notify main thread that work is complete
		DBX_ELOG( "[Thread %lu] Waiting at phase_barrier after completing work\n", get_thd_id());
		pthread_barrier_wait(&phase_barrier);
	}
	
	return FINISH;
}

void thread_t::do_workload_init() {
	// Workload table initialization
	// Each workload uses worker threads for parallel initialization
	if (WORKLOAD == YCSB) {
#if WORKLOAD == YCSB
		ycsb_wl * ycsb_workload = (ycsb_wl *)_wl;
		// All threads participate, init_table_slice() handles distribution
		ycsb_workload->init_table_slice();
#endif
	} else if (WORKLOAD == TPCC) {
#if WORKLOAD == TPCC
		tpcc_wl * tpcc_workload = (tpcc_wl *)_wl;
		int machine_id = get_machine_id(get_thd_id());
		int local_thd_id = get_thd_id() % g_threads_per_machine;
		if (local_thd_id == 0)
			tpcc_workload->init_machine_partition(machine_id);
		pthread_barrier_wait(&warmup_bar);
		if (local_thd_id == 0)
			tpcc_workload->init_machine_views(machine_id);
		pthread_barrier_wait(&warmup_bar);
		// All threads participate, init_warehouse_slice() handles distribution
		tpcc_workload->init_warehouse_slice(get_thd_id());
#endif
	}
	// TEST workload doesn't need parallel initialization
}

void thread_t::do_query_init() {
	DBX_ELOG( "[Thread %lu] do_query_init: Entry point\n", get_thd_id());
	// Initialize query queue for this thread
	if (WORKLOAD != TEST && query_queue != NULL) {
		DBX_ELOG( "[Thread %lu] do_query_init: Calling query_queue->init_per_thread\n", get_thd_id());
		query_queue->init_per_thread(get_thd_id());
		_query_stream = query_queue->get_thread_query(get_thd_id());
		DBX_ELOG( "[Thread %lu] do_query_init: Finished init_per_thread\n", get_thd_id());
	}
	DBX_ELOG( "[Thread %lu] do_query_init: Exit\n", get_thd_id());
}

void thread_t::do_warmup() {
	DBX_ELOG( "[Thread %lu] do_warmup: Entry point\n", get_thd_id());
	if (WARMUP == 0) {
		DBX_ELOG( "[Thread %lu] do_warmup: WARMUP=0, skipping\n", get_thd_id());
		return;
	}
	
	DBX_ELOG( "[Thread %lu] do_warmup: Waiting at warmup_bar (1/2)\n", get_thd_id());
	pthread_barrier_wait( &warmup_bar );
	DBX_ELOG( "[Thread %lu] do_warmup: Initializing stats\n", get_thd_id());
	stats.init(get_thd_id());
	DBX_ELOG( "[Thread %lu] do_warmup: Waiting at warmup_bar (2/2)\n", get_thd_id());
	pthread_barrier_wait( &warmup_bar );

	myrand rdm;
	rdm.init(get_thd_id());
	RC rc = RCOK;
	txn_man * m_txn;
	rc = _wl->get_txn_man(m_txn, this);
	assert (rc == RCOK);
	glob_manager->set_txn_man(m_txn);

	base_query * m_query = NULL;
	uint64_t thd_txn_id = 0;
	UInt64 txn_cnt = 0;

	// WARMUP execution loop
	while (txn_cnt < WARMUP / g_thread_cnt) {
		ts_t starttime = get_sys_clock();
		if (WORKLOAD != TEST) {
			int trial = 0;
			if (_abort_buffer_enable) {
				m_query = NULL;
				while (trial < 2) {
					ts_t curr_time = get_sys_clock();
					ts_t min_ready_time = UINT64_MAX;
					if (_abort_buffer_empty_slots < _abort_buffer_size) {
						for (int i = 0; i < _abort_buffer_size; i++) {
							if (_abort_buffer[i].query != NULL && curr_time > _abort_buffer[i].ready_time) {
								m_query = _abort_buffer[i].query;
								_abort_buffer[i].query = NULL;
								_abort_buffer_empty_slots ++;
								break;
							} else if (_abort_buffer_empty_slots == 0 
									  && _abort_buffer[i].ready_time < min_ready_time) 
								min_ready_time = _abort_buffer[i].ready_time;
						}
					}
					if (m_query == NULL && _abort_buffer_empty_slots == 0) {
						assert(trial == 0);
						M_ASSERT(min_ready_time >= curr_time, "min_ready_time=%ld, curr_time=%ld\n", min_ready_time, curr_time);
						usleep((min_ready_time - curr_time) / 1000);
					}
					else if (m_query == NULL) {
						m_query = _query_stream->get_next_query();
					#if CC_ALG == WAIT_DIE
						m_txn->set_ts(get_next_ts());
					#endif
					}
					if (m_query != NULL)
						break;
				}
			} else {
				if (rc == RCOK)
				m_query = _query_stream->get_next_query();
			}
		}
		INC_STATS(_thd_id, time_query, get_sys_clock() - starttime);
		m_txn->abort_cnt = 0;
//#if CC_ALG == VLL
//		_wl->get_txn_man(m_txn, this);
//#endif
		m_txn->set_txn_id(get_thd_id() + thd_txn_id * g_thread_cnt);
		thd_txn_id ++;

		if ((CC_ALG == HSTORE && !HSTORE_LOCAL_TS)
				|| CC_ALG == MVCC 
				|| CC_ALG == HEKATON
				|| CC_ALG == TIMESTAMP) 
			m_txn->set_ts(get_next_ts());

		rc = RCOK;
#if CC_ALG == HSTORE
		if (WORKLOAD == TEST) {
			uint64_t part_to_access[1] = {0};
			rc = part_lock_man.lock(m_txn, &part_to_access[0], 1);
		} else 
			rc = part_lock_man.lock(m_txn, m_query->part_to_access, m_query->part_num);
#elif CC_ALG == VLL
		vll_man.vllMainLoop(m_txn, m_query);
#elif CC_ALG == MVCC || CC_ALG == HEKATON
		glob_manager->add_ts(get_thd_id(), m_txn->get_ts());
#elif CC_ALG == OCC
		// In the original OCC paper, start_ts only reads the current ts without advancing it.
		// But we advance the global ts here to simplify the implementation. However, the final
		// results should be the same.
		m_txn->start_ts = get_next_ts(); 
#endif
		if (rc == RCOK) 
		{
#if CC_ALG != VLL
			if (WORKLOAD == TEST)
				rc = runTest(m_txn);
			else 
				rc = m_txn->run_txn(m_query);
#endif
#if CC_ALG == HSTORE
			if (WORKLOAD == TEST) {
				uint64_t part_to_access[1] = {0};
				part_lock_man.unlock(m_txn, &part_to_access[0], 1);
			} else 
				part_lock_man.unlock(m_txn, m_query->part_to_access, m_query->part_num);
#endif
		}
		if (rc == Abort) {
			uint64_t penalty = 0;
			if (ABORT_PENALTY != 0)  {
				double r;
				drand48_r(&buffer, &r);
				penalty = r * ABORT_PENALTY;
			}
			if (!_abort_buffer_enable)
				usleep(penalty / 1000);
			else {
				assert(_abort_buffer_empty_slots > 0);
				for (int i = 0; i < _abort_buffer_size; i ++) {
					if (_abort_buffer[i].query == NULL) {
						_abort_buffer[i].query = m_query;
						_abort_buffer[i].ready_time = get_sys_clock() + penalty;
						_abort_buffer_empty_slots --;
						break;
					}
				}
			}
		}

		ts_t endtime = get_sys_clock();
		uint64_t timespan = endtime - starttime;
		INC_STATS(get_thd_id(), run_time, timespan);
		INC_STATS(get_thd_id(), latency, timespan);
		//stats.add_lat(get_thd_id(), timespan);
		if (rc == RCOK) {
			INC_STATS(get_thd_id(), txn_cnt, 1);
			stats.commit(get_thd_id());
			txn_cnt ++;
		} else if (rc == Abort) {
			INC_STATS(get_thd_id(), time_abort, timespan);
			INC_STATS(get_thd_id(), abort_cnt, 1);
			stats.abort(get_thd_id());
			m_txn->abort_cnt ++;
		}

		if (rc == FINISH)
			break;
		if (txn_cnt >= WARMUP / g_thread_cnt) 
		{
			stats.clear( get_thd_id() );
			break;
		}
	}
}

void thread_t::do_exec() {
	DBX_ELOG( "[Thread %lu] do_exec: Entry point\n", get_thd_id());
	
	// Note: In original design, mem_allocator registration happened here
	// But in phase-based design, this may cause issues if already registered
	// For TPCC, this is not needed as it uses _mm_malloc instead of mem_allocator
	// For YCSB, threads unregister after workload init, so re-registration is safe
	#if WORKLOAD == YCSB
		DBX_ELOG( "[Thread %lu] do_exec: Registering with mem_allocator\n", get_thd_id());
		mem_allocator.register_thread(_thd_id);
	#endif
	
	DBX_ELOG( "[Thread %lu] do_exec: Waiting at warmup_bar (1/2)\n", get_thd_id());
	pthread_barrier_wait( &warmup_bar );
	DBX_ELOG( "[Thread %lu] do_exec: Initializing stats\n", get_thd_id());
	stats.init(get_thd_id());
	DBX_ELOG( "[Thread %lu] do_exec: Waiting at warmup_bar (2/2)\n", get_thd_id());
	pthread_barrier_wait( &warmup_bar );

	DBX_ELOG( "[Thread %lu] do_exec: Initializing myrand\n", get_thd_id());
	myrand rdm;
	rdm.init(get_thd_id());
	DBX_ELOG( "[Thread %lu] do_exec: Getting txn_man\n", get_thd_id());
	RC rc = RCOK;
	txn_man * m_txn;
	rc = _wl->get_txn_man(m_txn, this);
	assert (rc == RCOK);
	DBX_ELOG( "[Thread %lu] do_exec: Setting txn_man in glob_manager\n", get_thd_id());
	glob_manager->set_txn_man(m_txn);

	DBX_ELOG( "[Thread %lu] do_exec: Setting up query loop\n", get_thd_id());
	base_query * m_query = NULL;
	uint64_t thd_txn_id = 0;
	UInt64 txn_cnt = 0;
#if MEASURE_DURATION_SEC == 0
	volatile bool *local_sim_done = &_wl->sim_done;
#if WORKLOAD == TPCC
	local_sim_done = &static_cast<tpcc_wl *>(_wl)->state_for_machine(
		get_machine_id(get_thd_id()))->sim_done;
#endif
#endif
	
	// Wait for start_exec signal from main thread
	DBX_ELOG( "[Thread %lu] do_exec: Waiting for start_exec signal\n", get_thd_id());
	while (start_exec.load() == false) { }
	DBX_ELOG( "[Thread %lu] do_exec: Got start_exec signal, entering execution loop\n", get_thd_id());

#if MEASURE_DURATION_SEC > 0
	ts_t exec_start = get_sys_clock();
	const ts_t measure_window = (ts_t)MEASURE_DURATION_SEC * 1000000000UL;
#endif

	// Execution loop
	while (true) {
		// if (txn_cnt % 10000 == 0)
			// DBX_ELOG( "[Thread %lu] do_exec: Loop iteration start (txn_cnt=%lu)\n", get_thd_id(), txn_cnt);
		ts_t starttime = get_sys_clock();
		if (WORKLOAD != TEST) {
			int trial = 0;
			if (_abort_buffer_enable) {
				m_query = NULL;
				while (trial < 2) {
					ts_t curr_time = get_sys_clock();
					ts_t min_ready_time = UINT64_MAX;
					if (_abort_buffer_empty_slots < _abort_buffer_size) {
						for (int i = 0; i < _abort_buffer_size; i++) {
							if (_abort_buffer[i].query != NULL && curr_time > _abort_buffer[i].ready_time) {
								m_query = _abort_buffer[i].query;
								_abort_buffer[i].query = NULL;
								_abort_buffer_empty_slots ++;
								break;
							} else if (_abort_buffer_empty_slots == 0 
									  && _abort_buffer[i].ready_time < min_ready_time) 
								min_ready_time = _abort_buffer[i].ready_time;
						}
					}
					if (m_query == NULL && _abort_buffer_empty_slots == 0) {
						assert(trial == 0);
						M_ASSERT(min_ready_time >= curr_time, "min_ready_time=%ld, curr_time=%ld\n", min_ready_time, curr_time);
						usleep((min_ready_time - curr_time) / 1000);
					}
					else if (m_query == NULL) {
						m_query = _query_stream->get_next_query();
					#if CC_ALG == WAIT_DIE
						m_txn->set_ts(get_next_ts());
					#endif
					}
					if (m_query != NULL)
						break;
				}
			} else {
				if (rc == RCOK)
				m_query = _query_stream->get_next_query();
			}
		}
		INC_STATS(_thd_id, time_query, get_sys_clock() - starttime);
		m_txn->abort_cnt = 0;
//#if CC_ALG == VLL
//		_wl->get_txn_man(m_txn, this);
//#endif
		m_txn->set_txn_id(get_thd_id() + thd_txn_id * g_thread_cnt);
		thd_txn_id ++;

		if ((CC_ALG == HSTORE && !HSTORE_LOCAL_TS)
				|| CC_ALG == MVCC 
				|| CC_ALG == HEKATON
				|| CC_ALG == TIMESTAMP) 
			m_txn->set_ts(get_next_ts());

		rc = RCOK;
#if CC_ALG == HSTORE
		if (WORKLOAD == TEST) {
			uint64_t part_to_access[1] = {0};
			rc = part_lock_man.lock(m_txn, &part_to_access[0], 1);
		} else 
			rc = part_lock_man.lock(m_txn, m_query->part_to_access, m_query->part_num);
#elif CC_ALG == VLL
		vll_man.vllMainLoop(m_txn, m_query);
#elif CC_ALG == MVCC || CC_ALG == HEKATON
		glob_manager->add_ts(get_thd_id(), m_txn->get_ts());
#elif CC_ALG == OCC
		// In the original OCC paper, start_ts only reads the current ts without advancing it.
		// But we advance the global ts here to simplify the implementation. However, the final
		// results should be the same.
		m_txn->start_ts = get_next_ts(); 
#endif
		if (rc == RCOK) 
		{
#if CC_ALG != VLL
			if (WORKLOAD == TEST)
				rc = runTest(m_txn);
			else 
				rc = m_txn->run_txn(m_query);
#endif
#if CC_ALG == HSTORE
			if (WORKLOAD == TEST) {
				uint64_t part_to_access[1] = {0};
				part_lock_man.unlock(m_txn, &part_to_access[0], 1);
			} else 
				part_lock_man.unlock(m_txn, m_query->part_to_access, m_query->part_num);
#endif
		}
		if (rc == Abort) {
			uint64_t penalty = 0;
			if (ABORT_PENALTY != 0)  {
				double r;
				drand48_r(&buffer, &r);
				penalty = r * ABORT_PENALTY;
			}
			if (!_abort_buffer_enable)
				usleep(penalty / 1000);
			else {
				assert(_abort_buffer_empty_slots > 0);
				for (int i = 0; i < _abort_buffer_size; i ++) {
					if (_abort_buffer[i].query == NULL) {
						_abort_buffer[i].query = m_query;
						_abort_buffer[i].ready_time = get_sys_clock() + penalty;
						_abort_buffer_empty_slots --;
						break;
					}
				}
			}
		}

		ts_t endtime = get_sys_clock();
		uint64_t timespan = endtime - starttime;
		INC_STATS(get_thd_id(), run_time, timespan);
		INC_STATS(get_thd_id(), latency, timespan);
		//stats.add_lat(get_thd_id(), timespan);
		if (rc == RCOK) {
			INC_STATS(get_thd_id(), txn_cnt, 1);
			stats.commit(get_thd_id());
			txn_cnt ++;
		} else if (rc == Abort) {
			INC_STATS(get_thd_id(), time_abort, timespan);
			INC_STATS(get_thd_id(), abort_cnt, 1);
			stats.abort(get_thd_id());
			m_txn->abort_cnt ++;
		}

		if (rc == FINISH)
			break;

#if MEASURE_DURATION_SEC > 0
		// Every worker measures the same interval and stops on its own clock.
		// Nothing shared is read here, so the hot loop no longer polls a
		// cluster-wide flag, and the window length no longer depends on which
		// worker happens to reach its quota first.
		if (get_sys_clock() - exec_start >= measure_window)
			break;
#else
		if (txn_cnt >= MAX_TXN_PER_PART) {
			assert(txn_cnt == MAX_TXN_PER_PART);
	        if( !ATOM_CAS(_wl->sim_done, false, true) )
				assert( _wl->sim_done);
			__atomic_store_n(local_sim_done, true, __ATOMIC_RELEASE);
		}
		if ((txn_cnt & 63) == 0 &&
		    __atomic_load_n(&_wl->sim_done, __ATOMIC_ACQUIRE))
			__atomic_store_n(local_sim_done, true, __ATOMIC_RELEASE);
		if (__atomic_load_n(local_sim_done, __ATOMIC_ACQUIRE))
			break;
#endif
	}
}


ts_t
thread_t::get_next_ts() {
	if (g_ts_batch_alloc) {
		if (_curr_ts % g_ts_batch_num == 0) {
			_curr_ts = glob_manager->get_ts(get_thd_id());
			_curr_ts ++;
		} else {
			_curr_ts ++;
		}
		return _curr_ts - 1;
	} else {
		_curr_ts = glob_manager->get_ts(get_thd_id());
		return _curr_ts;
	}
}

RC thread_t::runTest(txn_man * txn)
{
	RC rc = RCOK;
	if (g_test_case == READ_WRITE) {
		rc = ((TestTxnMan *)txn)->run_txn(g_test_case, 0);
#if CC_ALG == OCC
		txn->start_ts = get_next_ts(); 
#endif
		rc = ((TestTxnMan *)txn)->run_txn(g_test_case, 1);
		printf("READ_WRITE TEST PASSED\n");
		return FINISH;
	}
	else if (g_test_case == CONFLICT) {
		rc = ((TestTxnMan *)txn)->run_txn(g_test_case, 0);
		if (rc == RCOK)
			return FINISH;
		else 
			return rc;
	}
	assert(false);
	return RCOK;
}
