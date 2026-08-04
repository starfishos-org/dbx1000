#include "global.h"
#include "helper.h"
#include "wl.h"
#include "row.h"
#include "table.h"
#include "index_hash.h"
#include "index_btree.h"
#include "catalog.h"
#include "mem_alloc.h"
#include "placement.h"

RC workload::init() {
	sim_done = false;
	return RCOK;
}

RC workload::init_schema(string schema_file) {
    assert(sizeof(uint64_t) == 8);
    assert(sizeof(double) == 8);	
	string line;
	ifstream fin(schema_file);
    Catalog * schema;
    while (getline(fin, line)) {
		if (line.compare(0, 6, "TABLE=") == 0) {
			string tname;
			tname = &line[6];
			schema = static_cast<Catalog *>(dbx_shared_alloc(sizeof(Catalog)));
			new(schema) Catalog();
			getline(fin, line);
			int col_count = 0;
			// Read all fields for this table.
			vector<string> lines;
			while (line.length() > 1) {
				lines.push_back(line);
				getline(fin, line);
			}
			schema->init( tname.c_str(), lines.size() );
			for (UInt32 i = 0; i < lines.size(); i++) {
				string line = lines[i];
			    size_t pos = 0;
				string token;
				int elem_num = 0;
				int size = 0;
				string type;
				string name;
				while (line.length() != 0) {
					pos = line.find(",");
					if (pos == string::npos)
						pos = line.length();
	    			token = line.substr(0, pos);
			    	line.erase(0, pos + 1);
					switch (elem_num) {
					case 0: size = atoi(token.c_str()); break;
					case 1: type = token; break;
					case 2: name = token; break;
					default: assert(false);
					}
					elem_num ++;
				}
				assert(elem_num == 3);
                schema->add_col((char *)name.c_str(), size, (char *)type.c_str());
				col_count ++;
			}
			table_t * cur_tab = static_cast<table_t *>(
				dbx_shared_alloc(sizeof(table_t)));
			new(cur_tab) table_t();
			cur_tab->init(schema);
			tables[tname] = cur_tab;
        } else if (!line.compare(0, 6, "INDEX=")) {
			string iname;
			iname = &line[6];
			getline(fin, line);

			vector<string> items;
			string token;
			size_t pos;
			while (line.length() != 0) {
				pos = line.find(",");
				if (pos == string::npos)
					pos = line.length();
	    		token = line.substr(0, pos);
				items.push_back(token);
		    	line.erase(0, pos + 1);
			}
			
			string tname(items[0]);
			INDEX * index = static_cast<INDEX *>(dbx_shared_alloc(sizeof(INDEX)));
			new(index) INDEX();
			int part_cnt = (CENTRAL_INDEX)? 1 : g_part_cnt;
			if (tname == "ITEM") {
#ifdef DBX_LOCAL_ITEM_REPLICA
				part_cnt = g_part_cnt;
#else
				part_cnt = 1;
#endif
			}
#if INDEX_STRUCT == IDX_HASH
	#if WORKLOAD == YCSB
			index->init(part_cnt, tables[tname], g_synth_table_size * 2);
	#elif WORKLOAD == TPCC
			assert(tables[tname] != NULL);
			// Load-adaptive bucket sizing: scale total buckets with the table's
			// expected key count so the per-partition load factor stays ~1 regardless
			// of dataset scale (g_max_items / g_cust_per_dist) or part_cnt. A single
			// machine (part_cnt=1) concentrates all warehouses' keys into one partition,
			// so a fixed per-partition bucket count would otherwise overload it.
			uint64_t est_keys;
			if (tname == "ITEM")           est_keys = (uint64_t)g_max_items * part_cnt;
			else if (tname == "STOCK")     est_keys = (uint64_t)g_max_items * g_num_wh;
			else if (tname == "CUSTOMER")  est_keys = (uint64_t)g_cust_per_dist * DIST_PER_WARE * g_num_wh;
			else if (tname == "DISTRICT")  est_keys = (uint64_t)DIST_PER_WARE * g_num_wh;
			else if (tname == "WAREHOUSE") est_keys = (uint64_t)g_num_wh;
			else                           est_keys = (uint64_t)stoi( items[1] ) * part_cnt;
			// Floor at the schema-provided count (x part_cnt); grow to about one key per bucket when scaled up.
			uint64_t bucket_cnt = (uint64_t)stoi( items[1] ) * part_cnt;
			if (est_keys > bucket_cnt) bucket_cnt = est_keys;
			index->init(part_cnt, tables[tname], bucket_cnt);
	#endif
#else
			index->init(part_cnt, tables[tname]);
#endif
			indexes[iname] = index;
		}
    }
	fin.close();
	return RCOK;
}



void workload::index_insert(string index_name, uint64_t key, row_t * row) {
	assert(false);
	INDEX * index = (INDEX *) indexes[index_name];
	index_insert(index, key, row);
}

void workload::index_insert(INDEX * index, uint64_t key, row_t * row, int64_t part_id) {
	uint64_t pid = part_id;
	if (part_id == -1)
		pid = get_part_id(row);
	itemid_t * m_item =
		(itemid_t *) mem_allocator.alloc( sizeof(itemid_t), pid );
	m_item->init();
	m_item->type = DT_row;
	m_item->location = row;
	m_item->valid = true;

    assert( index->index_insert(key, m_item, pid) == RCOK );
}
