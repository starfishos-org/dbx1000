#include "global.h"
#include "helper.h"
#include "tpcc.h"
#include "wl.h"
#include "thread.h"
#include "table.h"
#include "index_hash.h"
#include "index_btree.h"
#include "tpcc_helper.h"
#include "row.h"
#include "query.h"
#include "txn.h"
#include "mem_alloc.h"
#include "placement.h"
#include "tpcc_const.h"

RC tpcc_wl::init() {
	workload::init();
	string path;
	#ifdef CHCORE
		path = "./";
	#else
		path = "./benchmarks/";
	#endif
	#if TPCC_SMALL
		path += "TPCC_short_schema.txt";
	#else
		path += "TPCC_full_schema.txt";
	#endif
	cout << "reading schema file: " << path << endl;
	init_schema( path.c_str() );
	cout << "TPCC schema initialized" << endl;
	
	// Table initialization will be done by worker threads
	// via init_table_with_worker_threads()
	next_tid = 0;
	return RCOK;
}

void tpcc_wl::init_table_with_worker_threads() {
	num_wh = g_num_wh;
	tpcc_buffer = static_cast<drand48_data **>(
		dbx_shared_calloc(g_num_wh, sizeof(*tpcc_buffer)));
	// Initialize all buffer pointers to NULL
	machine_states = static_cast<tpcc_machine_state **>(
		dbx_shared_calloc(g_num_machines, sizeof(*machine_states)));
	next_tid = 0;
	printf("TPCC init: g_thread_cnt=%u, g_num_wh=%u, "
	       "transaction_cross_warehouse_mode=%u, "
	       "cross_warehouse_txn_pct=%u, warmup=%llu, "
	       "max_txn_per_part=%llu, load_unused_tables=%u, "
	       "measure_duration_sec=%u\n",
	       g_thread_cnt,
	       g_num_wh,
	       (unsigned)USE_TRANSACTION_CROSS_WAREHOUSE_RATIO,
	       (unsigned)PERC_CROSS_WAREHOUSE_TXN,
	       (unsigned long long)WARMUP,
	       (unsigned long long)MAX_TXN_PER_PART,
	       (unsigned)LOAD_UNUSED_TABLES,
	       (unsigned)MEASURE_DURATION_SEC);
	// Worker threads will call init_warehouse_slice() during PHASE_WORKLOAD_INIT
}

void tpcc_wl::init_machine_partition(uint64_t machine_id) {
	assert(machine_id < g_num_machines && machine_states[machine_id] == NULL);
	tpcc_machine_state *state = new tpcc_machine_state();

	state->t_warehouse = t_warehouse->clone_local();
	state->t_district = t_district->clone_local();
	state->t_customer = t_customer->clone_local();
	state->t_history = t_history->clone_local();
	state->t_neworder = t_neworder->clone_local();
	state->t_order = t_order->clone_local();
	state->t_orderline = t_orderline->clone_local();
	state->t_item = t_item->clone_local();
	state->t_stock = t_stock->clone_local();

	IndexHash *item_index = static_cast<IndexHash *>(i_item);
	state->item_part = item_index->part_count() == 1 ? 0 : machine_id;
	state->owns_item_replica = item_index->part_count() > 1 || machine_id == 0;
	state->sim_done = false;
	if (state->owns_item_replica)
		item_index->init_part(state->item_part, "ITEM_IDX");
	static_cast<IndexHash *>(i_warehouse)->init_part(machine_id, "WAREHOUSE_IDX");
	static_cast<IndexHash *>(i_district)->init_part(machine_id, "DISTRICT_IDX");
	static_cast<IndexHash *>(i_customer_id)->init_part(machine_id, "CUSTOMER_ID_IDX");
	static_cast<IndexHash *>(i_customer_last)->init_part(machine_id, "CUSTOMER_LAST_IDX");
	static_cast<IndexHash *>(i_stock)->init_part(machine_id, "STOCK_IDX");
	machine_states[machine_id] = state;
}

void tpcc_wl::init_machine_views(uint64_t machine_id) {
	tpcc_machine_state *state = state_for_machine(machine_id);

	state->i_item = static_cast<IndexHash *>(i_item)->clone_local(state->t_item);
	state->i_warehouse = static_cast<IndexHash *>(i_warehouse)->clone_local(
		state->t_warehouse);
	state->i_district = static_cast<IndexHash *>(i_district)->clone_local(
		state->t_district);
	state->i_customer_id = static_cast<IndexHash *>(i_customer_id)->clone_local(
		state->t_customer);
	state->i_customer_last = static_cast<IndexHash *>(i_customer_last)->clone_local(
		state->t_customer);
	state->i_stock = static_cast<IndexHash *>(i_stock)->clone_local(state->t_stock);
	printf("[DBX1000 placement] machine=%lu state=%p policy=default "
	       "indexes=local-views tables=local-metadata\n",
	       (unsigned long)machine_id, (void *)state);
}

tpcc_machine_state *tpcc_wl::state_for_machine(uint64_t machine_id) const {
	assert(machine_id < g_num_machines);
	tpcc_machine_state *state = machine_states[machine_id];
	assert(state != NULL);
	return state;
}

void * tpcc_wl::init_warehouse_slice(uint64_t thd_id) {
	#ifdef CHCORE
		// int aff = get_bind_cpu_id(thd_id);
		// set_affinity(aff);
		// fprintf(stderr, "init warehouse thread %lu bind cpu %d\n", thd_id, aff);
	#endif
	
	// Match warehouse initialization to the FIRST_PART_LOCAL access pattern
	// When FIRST_PART_LOCAL=true, threads access warehouses based on machine_id
	int machine_id = get_machine_id(thd_id);
	int local_wh_start = get_local_wh_start(machine_id);
	int local_wh_count = get_local_wh_count(machine_id);
	int local_thd_id = thd_id % g_threads_per_machine;
	
#if FIRST_PART_LOCAL
	// Each thread within a machine handles a subset of local warehouses
	// to match the access pattern during execution
	// Thread i in machine m handles warehouses: 
	//   local_wh_start + i, local_wh_start + i + g_threads_per_machine, ...
	for (uint32_t offset = local_thd_id; offset < local_wh_count; offset += g_threads_per_machine) {
		uint32_t wid = local_wh_start + offset;
		uint32_t buf_idx = wid - 1;
		
		// Initialize random buffer for this warehouse
		if (tpcc_buffer[buf_idx] == NULL) {
			tpcc_buffer[buf_idx] = (drand48_data *) _mm_malloc(sizeof(drand48_data), 64);
		}
		srand48_r(wid, tpcc_buffer[buf_idx]);
		
		// Thread 0 initializes the ITEM table (shared by all warehouses)
		// Must be done after tpcc_buffer[0] is initialized, as init_tab_item() uses URand(..., 0)
		if (local_thd_id == 0 && offset == 0 &&
		    state_for_machine(machine_id)->owns_item_replica) {
			srand48_r(1, tpcc_buffer[buf_idx]);
			init_tab_item(machine_id);
			srand48_r(wid, tpcc_buffer[buf_idx]);
		}
		
		DBX_ELOG("Thread %lu (machine %d, local_id %d) initializing warehouse %u\n",
		        thd_id, machine_id, local_thd_id, wid);
		
		// Initialize tables for this warehouse
		init_tab_wh( wid );
		init_tab_dist( wid );
		init_tab_stock( wid );
		for (uint64_t did = 1; did <= DIST_PER_WARE; did++) {
			init_tab_cust(did, wid);
#if LOAD_UNUSED_TABLES
			init_tab_order(did, wid);
			for (uint64_t cid = 1; cid <= g_cust_per_dist; cid++)
				init_tab_hist(cid, did, wid);
#endif
		}
	}
#else
	// Round-robin allocation when FIRST_PART_LOCAL=false
	for (uint32_t wid = thd_id + 1; wid <= g_num_wh; wid += g_thread_cnt) {
		uint32_t buf_idx = wid - 1;
		
		if (tpcc_buffer[buf_idx] == NULL) {
			tpcc_buffer[buf_idx] = (drand48_data *) _mm_malloc(sizeof(drand48_data), 64);
		}
		srand48_r(wid, tpcc_buffer[buf_idx]);
		
		// Thread 0 initializes the ITEM table (shared by all warehouses)
		// Must be done after tpcc_buffer[0] is initialized, as init_tab_item() uses URand(..., 0)
		if (local_thd_id == 0 && wid == (uint32_t)local_wh_start &&
		    state_for_machine(machine_id)->owns_item_replica) {
			srand48_r(1, tpcc_buffer[buf_idx]);
			init_tab_item(machine_id);
			srand48_r(wid, tpcc_buffer[buf_idx]);
		}
		
		DBX_ELOG("Thread %lu initializing warehouse %u\n", thd_id, wid);
		
		init_tab_wh( wid );
		init_tab_dist( wid );
		init_tab_stock( wid );
		for (uint64_t did = 1; did <= DIST_PER_WARE; did++) {
			init_tab_cust(did, wid);
#if LOAD_UNUSED_TABLES
			init_tab_order(did, wid);
			for (uint64_t cid = 1; cid <= g_cust_per_dist; cid++)
				init_tab_hist(cid, did, wid);
#endif
		}
	}
#endif
	
	return NULL;
}

RC tpcc_wl::init_schema(const char * schema_file) {
	workload::init_schema(schema_file);
	t_warehouse = tables["WAREHOUSE"];
	t_district = tables["DISTRICT"];
	t_customer = tables["CUSTOMER"];
	t_history = tables["HISTORY"];
	t_neworder = tables["NEW-ORDER"];
	t_order = tables["ORDER"];
	t_orderline = tables["ORDER-LINE"];
	t_item = tables["ITEM"];
	t_stock = tables["STOCK"];

	i_item = indexes["ITEM_IDX"];
	i_warehouse = indexes["WAREHOUSE_IDX"];
	i_district = indexes["DISTRICT_IDX"];
	i_customer_id = indexes["CUSTOMER_ID_IDX"];
	i_customer_last = indexes["CUSTOMER_LAST_IDX"];
	i_stock = indexes["STOCK_IDX"];
	return RCOK;
}

RC tpcc_wl::init_table() {
	num_wh = g_num_wh;

/******** fill in data ************/
// data filling process:
//- item
//- wh
//	- stock
// 	- dist
//  	- cust
//	  	- hist
//		- order 
//		- new order
//		- order line
/**********************************/
	tpcc_buffer = new drand48_data * [g_num_wh];
	pthread_t * p_thds = new pthread_t[g_num_wh];
	for (uint32_t i = 0; i < g_num_wh; i++) 
		pthread_create(&p_thds[i], NULL, threadInitWarehouse, this);
	// threadInitWarehouse(this);
	for (uint32_t i = 0; i < g_num_wh; i++) 
		pthread_join(p_thds[i], NULL);

	printf("TPCC Data Initialization Complete!\n");
	return RCOK;
}

RC tpcc_wl::get_txn_man(txn_man *& txn_manager, thread_t * h_thd) {
	DBX_ELOG("[Thread %lu] tpcc_wl::get_txn_man: Entry\n", h_thd->get_thd_id());
	txn_manager = (tpcc_txn_man *) _mm_malloc( sizeof(tpcc_txn_man), 64);
	new(txn_manager) tpcc_txn_man();
	txn_manager->init(h_thd, this, h_thd->get_thd_id());
	DBX_ELOG("[Thread %lu] tpcc_wl::get_txn_man: Exit\n", h_thd->get_thd_id());
	return RCOK;
}

// TODO ITEM table is assumed to be in partition 0
void tpcc_wl::init_tab_item(uint64_t machine_id) {
	tpcc_machine_state *state = state_for_machine(machine_id);
	uint64_t random_id = get_local_wh_start(machine_id) - 1;
	assert(state->owns_item_replica);
	for (UInt32 i = 1; i <= g_max_items; i++) {
		row_t * row;
		uint64_t row_id;
		state->t_item->get_new_row(row, state->item_part, row_id);
		row->set_primary_key(i);
		row->set_value(I_ID, i);
		row->set_value(I_IM_ID, URand(1L,10000L, random_id));
		char name[24];
		MakeAlphaString(14, 24, name, random_id);
		row->set_value(I_NAME, name);
		row->set_value(I_PRICE, URand(1, 100, random_id));
		char data[ITEM_I_DATA_LEN];
		MakeAlphaString(26, ITEM_I_DATA_LEN, data, random_id);
		// TODO in TPCC, "original" should start at a random position
		if (RAND(10, random_id) == 0)
			strcpy(data, "original");		
		row->set_value(I_DATA, data);
		
		index_insert(state->i_item, i, row, state->item_part);
	}
	printf("[DBX1000 placement] machine=%lu table=ITEM rows=%u "
	       "policy=default replica=local\n",
	       (unsigned long)machine_id, g_max_items);
}

void tpcc_wl::init_tab_wh(uint32_t wid) {
	assert(wid >= 1 && wid <= g_num_wh);
	uint64_t part_id = wh_to_part(wid);
	tpcc_machine_state *machine_state = state_for_machine(part_id);
	row_t * row;
	uint64_t row_id;
	machine_state->t_warehouse->get_new_row(row, part_id, row_id);
	row->set_primary_key(wid);

	row->set_value(W_ID, wid);
	char name[10];
    MakeAlphaString(6, 10, name, wid-1);
	row->set_value(W_NAME, name);
	char street[20];
    MakeAlphaString(10, 20, street, wid-1);
	row->set_value(W_STREET_1, street);
    MakeAlphaString(10, 20, street, wid-1);
	row->set_value(W_STREET_2, street);
    MakeAlphaString(10, 20, street, wid-1);
	row->set_value(W_CITY, street);
	char state[2];
	MakeAlphaString(2, 2, state, wid-1); /* State */
	row->set_value(W_STATE, state);
	char zip[9];
   	MakeNumberString(9, 9, zip, wid-1); /* Zip */
	row->set_value(W_ZIP, zip);
   	double tax = (double)URand(0L,200L,wid-1)/1000.0;
   	double w_ytd=300000.00;
	row->set_value(W_TAX, tax);
	row->set_value(W_YTD, w_ytd);
	
	index_insert(machine_state->i_warehouse, wid, row, part_id);
	return;
}

void tpcc_wl::init_tab_dist(uint64_t wid) {
	uint64_t part_id = wh_to_part(wid);
	tpcc_machine_state *machine_state = state_for_machine(part_id);
	for (uint64_t did = 1; did <= DIST_PER_WARE; did++) {
		row_t * row;
		uint64_t row_id;
		machine_state->t_district->get_new_row(row, part_id, row_id);
		row->set_primary_key(did);
		
		row->set_value(D_ID, did);
		row->set_value(D_W_ID, wid);
		char name[10];
		MakeAlphaString(6, 10, name, wid-1);
		row->set_value(D_NAME, name);
		char street[20];
        MakeAlphaString(10, 20, street, wid-1);
		row->set_value(D_STREET_1, street);
        MakeAlphaString(10, 20, street, wid-1);
		row->set_value(D_STREET_2, street);
        MakeAlphaString(10, 20, street, wid-1);
		row->set_value(D_CITY, street);
		char state[2];
		MakeAlphaString(2, 2, state, wid-1); /* State */
		row->set_value(D_STATE, state);
		char zip[9];
    	MakeNumberString(9, 9, zip, wid-1); /* Zip */
		row->set_value(D_ZIP, zip);
    	double tax = (double)URand(0L,200L,wid-1)/1000.0;
    	double w_ytd=30000.00;
		row->set_value(D_TAX, tax);
		row->set_value(D_YTD, w_ytd);
		row->set_value(D_NEXT_O_ID, 3001);
		
		index_insert(machine_state->i_district, distKey(did, wid), row, part_id);
	}
}

void tpcc_wl::init_tab_stock(uint64_t wid) {
	uint64_t part_id = wh_to_part(wid);
	tpcc_machine_state *machine_state = state_for_machine(part_id);
	for (UInt32 sid = 1; sid <= g_max_items; sid++) {
		row_t * row;
		uint64_t row_id;
		machine_state->t_stock->get_new_row(row, part_id, row_id);
		row->set_primary_key(sid);
		row->set_value(S_I_ID, sid);
		row->set_value(S_W_ID, wid);
		row->set_value(S_QUANTITY, URand(10, 100, wid-1));
		row->set_value(S_REMOTE_CNT, 0);
#if !TPCC_SMALL
		char s_dist[25];
		char row_name[10] = "S_DIST_";
		for (int i = 1; i <= 10; i++) {
			if (i < 10) {
				row_name[7] = '0';
				row_name[8] = i + '0';
			} else {
				row_name[7] = '1';
				row_name[8] = '0';
			}
			row_name[9] = '\0';
			MakeAlphaString(24, 24, s_dist, wid-1);
			row->set_value(row_name, s_dist);
		}
		row->set_value(S_YTD, 0);
		row->set_value(S_ORDER_CNT, 0);
		char s_data[50];
		int len = MakeAlphaString(26, 50, s_data, wid-1);
		if (rand() % 100 < 10) {
			int idx = URand(0, len - 8, wid-1);
			strcpy(&s_data[idx], "original");
		}
		row->set_value(S_DATA, s_data);
#endif
		index_insert(machine_state->i_stock, stockKey(sid, wid), row, part_id);
	}
}

void tpcc_wl::init_tab_cust(uint64_t did, uint64_t wid) {
	assert(g_cust_per_dist >= 1000);
	uint64_t part_id = wh_to_part(wid);
	tpcc_machine_state *machine_state = state_for_machine(part_id);
	for (UInt32 cid = 1; cid <= g_cust_per_dist; cid++) {
		row_t * row;
		uint64_t row_id;
		machine_state->t_customer->get_new_row(row, part_id, row_id);
		row->set_primary_key(cid);

		row->set_value(C_ID, cid);		
		row->set_value(C_D_ID, did);
		row->set_value(C_W_ID, wid);
		char c_last[LASTNAME_LEN];
		if (cid <= 1000)
			Lastname(cid - 1, c_last);
		else
			Lastname(NURand(255,0,999,wid-1), c_last);
		row->set_value(C_LAST, c_last);
#if !TPCC_SMALL
		char tmp[3] = "OE";
		row->set_value(C_MIDDLE, tmp);
		char c_first[FIRSTNAME_LEN];
		MakeAlphaString(FIRSTNAME_MINLEN, sizeof(c_first), c_first, wid-1);
		row->set_value(C_FIRST, c_first);
		char street[20];
        MakeAlphaString(10, 20, street, wid-1);
		row->set_value(C_STREET_1, street);
        MakeAlphaString(10, 20, street, wid-1);
		row->set_value(C_STREET_2, street);
        MakeAlphaString(10, 20, street, wid-1);
		row->set_value(C_CITY, street); 
		char state[2];
		MakeAlphaString(2, 2, state, wid-1); /* State */
		row->set_value(C_STATE, state);
		char zip[9];
    	MakeNumberString(9, 9, zip, wid-1); /* Zip */
		row->set_value(C_ZIP, zip);
		char phone[16];
  		MakeNumberString(16, 16, phone, wid-1); /* Zip */
		row->set_value(C_PHONE, phone);
		row->set_value(C_SINCE, 0);
		row->set_value(C_CREDIT_LIM, 50000);
		row->set_value(C_DELIVERY_CNT, 0);
		char c_data[500];
        MakeAlphaString(300, 500, c_data, wid-1);
		row->set_value(C_DATA, c_data);
#endif
		if (RAND(10, wid-1) == 0) {
			char tmp[] = "GC";
			row->set_value(C_CREDIT, tmp);
		} else {
			char tmp[] = "BC";
			row->set_value(C_CREDIT, tmp);
		}
		row->set_value(C_DISCOUNT, (double)RAND(5000,wid-1) / 10000);
		row->set_value(C_BALANCE, -10.0);
		row->set_value(C_YTD_PAYMENT, 10.0);
		row->set_value(C_PAYMENT_CNT, 1);
		uint64_t key;
		key = custNPKey(c_last, did, wid);
		index_insert(machine_state->i_customer_last, key, row, part_id);
		key = custKey(cid, did, wid);
		index_insert(machine_state->i_customer_id, key, row, part_id);
	}
}

void tpcc_wl::init_tab_hist(uint64_t c_id, uint64_t d_id, uint64_t w_id) {
	uint64_t part_id = wh_to_part(w_id);
	tpcc_machine_state *machine_state = state_for_machine(part_id);
	row_t * row;
	uint64_t row_id;
	machine_state->t_history->get_new_row(row, part_id, row_id);
	row->set_primary_key(0);
	row->set_value(H_C_ID, c_id);
	row->set_value(H_C_D_ID, d_id);
	row->set_value(H_D_ID, d_id);
	row->set_value(H_C_W_ID, w_id);
	row->set_value(H_W_ID, w_id);
	row->set_value(H_DATE, 0);
	row->set_value(H_AMOUNT, 10.0);
#if !TPCC_SMALL
	char h_data[24];
	MakeAlphaString(12, 24, h_data, w_id-1);
	row->set_value(H_DATA, h_data);
#endif

}

void tpcc_wl::init_tab_order(uint64_t did, uint64_t wid) {
	uint64_t part_id = wh_to_part(wid);
	tpcc_machine_state *machine_state = state_for_machine(part_id);
	uint64_t perm[g_cust_per_dist]; 
	init_permutation(perm, wid); /* initialize permutation of customer numbers */
	for (UInt32 oid = 1; oid <= g_cust_per_dist; oid++) {
		row_t * row;
		uint64_t row_id;
		machine_state->t_order->get_new_row(row, part_id, row_id);
		row->set_primary_key(oid);
		uint64_t o_ol_cnt = 1;
		uint64_t cid = perm[oid - 1]; //get_permutation();
		row->set_value(O_ID, oid);
		row->set_value(O_C_ID, cid);
		row->set_value(O_D_ID, did);
		row->set_value(O_W_ID, wid);
		uint64_t o_entry = 2013;
		row->set_value(O_ENTRY_D, o_entry);
		if (oid < 2101)
			row->set_value(O_CARRIER_ID, URand(1, 10, wid-1));
		else 
			row->set_value(O_CARRIER_ID, 0);
		o_ol_cnt = URand(5, 15, wid-1);
		row->set_value(O_OL_CNT, o_ol_cnt);
		row->set_value(O_ALL_LOCAL, 1);
		
		// ORDER-LINE	
#if !TPCC_SMALL
		for (uint32_t ol = 1; ol <= o_ol_cnt; ol++) {
			machine_state->t_orderline->get_new_row(row, part_id, row_id);
			row->set_value(OL_O_ID, oid);
			row->set_value(OL_D_ID, did);
			row->set_value(OL_W_ID, wid);
			row->set_value(OL_NUMBER, ol);
			row->set_value(OL_I_ID, URand(1, 100000, wid-1));
			row->set_value(OL_SUPPLY_W_ID, wid);
			if (oid < 2101) {
				row->set_value(OL_DELIVERY_D, o_entry);
				row->set_value(OL_AMOUNT, 0);
			} else {
				row->set_value(OL_DELIVERY_D, 0);
				row->set_value(OL_AMOUNT, (double)URand(1, 999999, wid-1)/100);
			}
			row->set_value(OL_QUANTITY, 5);
			char ol_dist_info[24];
	        MakeAlphaString(24, 24, ol_dist_info, wid-1);
			row->set_value(OL_DIST_INFO, ol_dist_info);
		}
#endif
		// NEW ORDER
		if (oid > 2100) {
			machine_state->t_neworder->get_new_row(row, part_id, row_id);
			row->set_value(NO_O_ID, oid);
			row->set_value(NO_D_ID, did);
			row->set_value(NO_W_ID, wid);
		}
	}
}

/*==================================================================+
| ROUTINE NAME
| InitPermutation
+==================================================================*/

void 
tpcc_wl::init_permutation(uint64_t * perm_c_id, uint64_t wid) {
	uint32_t i;
	// Init with consecutive values
	for(i = 0; i < g_cust_per_dist; i++) 
		perm_c_id[i] = i+1;

	// shuffle
	for(i=0; i < g_cust_per_dist-1; i++) {
		uint64_t j = URand(i+1, g_cust_per_dist-1, wid-1);
		uint64_t tmp = perm_c_id[i];
		perm_c_id[i] = perm_c_id[j];
		perm_c_id[j] = tmp;
	}
}


/*==================================================================+
| ROUTINE NAME
| GetPermutation
+==================================================================*/

void * tpcc_wl::threadInitWarehouse(void * This) {
	tpcc_wl * wl = (tpcc_wl *) This;
	int tid = ATOM_FETCH_ADD(wl->next_tid, 1);
	// #ifdef CHCORE
	// 	int aff = get_bind_cpu_id(tid);
	// 	// fprintf(stderr, "threadInitWarehouse before set affinity tid %d to cpu %d\n", tid, aff);
	// 	set_affinity(aff);
	// 	fprintf(stderr, "threadInitWarehouse thread bind cpu %d\n", aff);
	// #endif
	uint32_t wid = tid + 1;
	tpcc_buffer[tid] = (drand48_data *) _mm_malloc(sizeof(drand48_data), 64);
	assert((uint64_t)tid < g_num_wh);
	srand48_r(wid, tpcc_buffer[tid]);
	
	if (tid == 0)
		wl->init_tab_item(0);
	wl->init_tab_wh( wid );
	wl->init_tab_dist( wid );
	wl->init_tab_stock( wid );
	for (uint64_t did = 1; did <= DIST_PER_WARE; did++) {
		wl->init_tab_cust(did, wid);
#if LOAD_UNUSED_TABLES
		wl->init_tab_order(did, wid);
		for (uint64_t cid = 1; cid <= g_cust_per_dist; cid++)
			wl->init_tab_hist(cid, did, wid);
#endif
	}
	return NULL;
}
