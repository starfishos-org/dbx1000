#include "global.h"
#include "mem_alloc.h"
#include "stats.h"
#include "dl_detect.h"
#include "manager.h"
#include "query.h"
#include "plock.h"
#include "occ.h"
#include "vll.h"

mem_alloc mem_allocator;
Stats stats;
DL_detect dl_detector;
Manager * glob_manager;
Query_queue * query_queue;
Plock part_lock_man;
OptCC occ_man;
#if CC_ALG == VLL
VLLMan vll_man;
#endif 

bool volatile warmup_finish = false;
bool volatile enable_thread_mem_pool = false;
pthread_barrier_t warmup_bar;
#ifndef NOGRAPHITE
carbon_barrier_t enable_barrier;
#endif

std::atomic<bool> start_exec(false);

// Worker thread task management
std::atomic<WorkPhase> current_work_phase(PHASE_WORKLOAD_INIT);
pthread_barrier_t phase_barrier;

ts_t g_abort_penalty = ABORT_PENALTY;
bool g_central_man = CENTRAL_MAN;
UInt32 g_ts_alloc = TS_ALLOC;
bool g_key_order = KEY_ORDER;
bool g_no_dl = NO_DL;
ts_t g_timeout = TIMEOUT;
ts_t g_dl_loop_detect = DL_LOOP_DETECT;
bool g_ts_batch_alloc = TS_BATCH_ALLOC;
UInt32 g_ts_batch_num = TS_BATCH_NUM;

bool g_part_alloc = PART_ALLOC;
bool g_mem_pad = MEM_PAD;
UInt32 g_cc_alg = CC_ALG;
ts_t g_query_intvl = QUERY_INTVL;
UInt32 g_part_per_txn = PART_PER_TXN;
double g_perc_multi_part = PERC_MULTI_PART;
double g_read_perc = READ_PERC;
double g_write_perc = WRITE_PERC;
double g_zipf_theta = ZIPF_THETA;
bool g_prt_lat_distr = PRT_LAT_DISTR;
UInt32 g_part_cnt = PART_CNT;
UInt32 g_virtual_part_cnt = VIRTUAL_PART_CNT;
UInt32 g_thread_cnt = THREAD_CNT;
UInt64 g_synth_table_size = SYNTH_TABLE_SIZE;
UInt32 g_req_per_query = REQ_PER_QUERY;
UInt32 g_field_per_tuple = FIELD_PER_TUPLE;
UInt32 g_init_parallelism = INIT_PARALLELISM;
UInt32 g_core_per_numa = CORE_PER_NUMA;

UInt32 g_num_wh = NUM_WH;
double g_perc_payment = PERC_PAYMENT;
double g_perc_remote_payment = PERC_REMOTE_PAYMENT;
double g_perc_remote_new_order = PERC_REMOTE_NEW_ORDER;
bool g_wh_update = WH_UPDATE;
char * output_file = NULL;

// Distributed/NUMA configuration
UInt32 g_num_machines = NUM_MACHINES;
UInt32 g_threads_per_machine = THREADS_PER_MACHINE;

map<string, string> g_params;

#if TPCC_SMALL
UInt32 g_max_items = 120000;
UInt32 g_cust_per_dist = 24000;
#else
UInt32 g_max_items = 120000;
UInt32 g_cust_per_dist = 24000;
#endif

#ifdef CHCORE
int
drand48_r (struct drand48_data *buffer, double *result)
{
	if (buffer == NULL)
   return -1;
	*result = drand48();
  return 0;
}

int
lrand48_r (struct drand48_data *buffer, long int *result)
{
  /* Be generous for the arguments, detect some errors.  */
  if (buffer == NULL)
   return -1;
	*result = lrand48();
  return 0;
}

int
srand48_r (long int seedval, struct drand48_data *buffer)
{
  /* The standards say we only have 32 bits.  */
  if (sizeof (long int) > 4)
    seedval &= 0xffffffffl;
  buffer->__x[2] = seedval >> 16;
  buffer->__x[1] = seedval & 0xffffl;
  buffer->__x[0] = 0x330e;
  buffer->__a = 0x5deece66dull;
  buffer->__c = 0xb;
  buffer->__init = 1;
  return 0;
}
#endif
