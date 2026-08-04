#include "global.h"	
#include "index_hash.h"
#include "mem_alloc.h"
#include "placement.h"
#include "table.h"

RC IndexHash::init(uint64_t bucket_cnt, int part_cnt) {
	_bucket_cnt = bucket_cnt;
	_part_cnt = part_cnt;
	assert(part_cnt > 0 && bucket_cnt >= (uint64_t)part_cnt);
	_bucket_cnt_per_part = bucket_cnt / part_cnt;
	_buckets = static_cast<BucketHeader **>(
		dbx_shared_calloc(part_cnt, sizeof(*_buckets)));
	return RCOK;
}

void IndexHash::init_part(uint64_t part_id, const char *name) {
	assert(part_id < _part_cnt && _buckets[part_id] == NULL);
	size_t bytes = sizeof(BucketHeader) * _bucket_cnt_per_part;
	_buckets[part_id] = static_cast<BucketHeader *>(
		dbx_default_calloc(_bucket_cnt_per_part, sizeof(BucketHeader)));
	printf("[DBX1000 placement] machine=%lu index=%s buckets=%p "
	       "bytes=%lu policy=default initialized=local\n",
	       (unsigned long)part_id, name, (void *)_buckets[part_id],
	       (unsigned long)bytes);
}

IndexHash *IndexHash::clone_local(table_t *local_table) const {
	IndexHash *copy = new IndexHash;
	copy->_bucket_cnt = _bucket_cnt;
	copy->_bucket_cnt_per_part = _bucket_cnt_per_part;
	copy->_part_cnt = _part_cnt;
	copy->_buckets = new BucketHeader *[_part_cnt];
	for (uint64_t part = 0; part < _part_cnt; ++part) {
		assert(_buckets[part] != NULL);
		copy->_buckets[part] = _buckets[part];
	}
	copy->table = local_table;
	return copy;
}

RC 
IndexHash::init(int part_cnt, table_t * table, uint64_t bucket_cnt) {
	init(bucket_cnt, part_cnt);
	this->table = table;
	return RCOK;
}

bool IndexHash::index_exist(idx_key_t key) {
	assert(false);
}

void 
IndexHash::get_latch(BucketHeader * bucket) {
	while (!ATOM_CAS(bucket->locked, false, true)) {}
}

void 
IndexHash::release_latch(BucketHeader * bucket) {
	bool ok = ATOM_CAS(bucket->locked, true, false);
	assert(ok);
}

	
RC IndexHash::index_insert(idx_key_t key, itemid_t * item, int part_id) {
	RC rc = RCOK;
	uint64_t bkt_idx = hash(key);
	assert(bkt_idx < _bucket_cnt_per_part);
	BucketHeader * cur_bkt = &_buckets[part_id][bkt_idx];
	// 1. get the ex latch
	get_latch(cur_bkt);
	
	// 2. update the latch list
	cur_bkt->insert_item(key, item, part_id);
	
	// 3. release the latch
	release_latch(cur_bkt);
	return rc;
}

RC IndexHash::index_read(idx_key_t key, itemid_t * &item, int part_id) {
	uint64_t bkt_idx = hash(key);
	assert(bkt_idx < _bucket_cnt_per_part);
	BucketHeader * cur_bkt = &_buckets[part_id][bkt_idx];
	RC rc = RCOK;
	// 1. get the sh latch
//	get_latch(cur_bkt);
	cur_bkt->read_item(key, item, table->get_table_name());
	// 3. release the latch
//	release_latch(cur_bkt);
	return rc;

}

RC IndexHash::index_read(idx_key_t key, itemid_t * &item, 
						int part_id, int thd_id) {
	uint64_t bkt_idx = hash(key);
	assert(bkt_idx < _bucket_cnt_per_part);
	BucketHeader * cur_bkt = &_buckets[part_id][bkt_idx];
	RC rc = RCOK;
	// 1. get the sh latch
//	get_latch(cur_bkt);
	cur_bkt->read_item(key, item, table->get_table_name());
	// 3. release the latch
//	release_latch(cur_bkt);
	return rc;
}

/************** BucketHeader Operations ******************/

void BucketHeader::init() {
	node_cnt = 0;
	first_node = NULL;
	locked = false;
}

void BucketHeader::insert_item(idx_key_t key, 
		itemid_t * item, 
		int part_id) 
{
	BucketNode * cur_node = first_node;
	BucketNode * prev_node = NULL;
	while (cur_node != NULL) {
		if (cur_node->key == key)
			break;
		prev_node = cur_node;
		cur_node = cur_node->next;
	}
	if (cur_node == NULL) {		
		BucketNode * new_node = (BucketNode *) 
			mem_allocator.alloc(sizeof(BucketNode), part_id );
		new_node->init(key);
		new_node->items = item;
		if (prev_node != NULL) {
			new_node->next = prev_node->next;
			prev_node->next = new_node;
		} else {
			new_node->next = first_node;
			first_node = new_node;
		}
	} else {
		item->next = cur_node->items;
		cur_node->items = item;
	}
}

void BucketHeader::read_item(idx_key_t key, itemid_t * &item, const char * tname) 
{
	BucketNode * cur_node = first_node;
	while (cur_node != NULL) {
		if (cur_node->key == key)
			break;
		cur_node = cur_node->next;
	}
	M_ASSERT(cur_node->key == key, "Key does not exist!");
	item = cur_node->items;
}
