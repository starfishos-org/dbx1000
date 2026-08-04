#include "catalog.h"
#include "global.h"
#include "helper.h"
#include "placement.h"

void 
Catalog::init(const char * table_name, int field_cnt) {
	size_t name_len = strlen(table_name) + 1;
	char *shared_name = static_cast<char *>(dbx_shared_alloc(name_len));
	memcpy(shared_name, table_name, name_len);
	this->table_name = shared_name;
	this->field_cnt = 0;
	this->_columns = static_cast<Column *>(
		dbx_shared_calloc(field_cnt, sizeof(Column)));
	for (int i = 0; i < field_cnt; ++i) {
		this->_columns[i].type = static_cast<char *>(dbx_shared_alloc(80));
		this->_columns[i].name = static_cast<char *>(dbx_shared_alloc(80));
	}
	this->tuple_size = 0;
}

Catalog *Catalog::clone_local() const {
	Catalog *copy = new Catalog;
	size_t name_len = strlen(table_name) + 1;
	char *local_name = new char[name_len];

	memcpy(local_name, table_name, name_len);
	copy->table_name = local_name;
	copy->field_cnt = field_cnt;
	copy->tuple_size = tuple_size;
	copy->_columns = new Column[field_cnt];
	for (UInt32 i = 0; i < field_cnt; ++i) {
		copy->_columns[i].id = _columns[i].id;
		copy->_columns[i].size = _columns[i].size;
		copy->_columns[i].index = _columns[i].index;
		strcpy(copy->_columns[i].type, _columns[i].type);
		strcpy(copy->_columns[i].name, _columns[i].name);
	}
	return copy;
}

void Catalog::add_col(char * col_name, uint64_t size, char * type) {
	_columns[field_cnt].size = size;
	strcpy(_columns[field_cnt].type, type);
	strcpy(_columns[field_cnt].name, col_name);
	_columns[field_cnt].id = field_cnt;
	_columns[field_cnt].index = tuple_size;
	tuple_size += size;
	field_cnt ++;
}

uint64_t Catalog::get_field_id(const char * name) {
	UInt32 i;
	for (i = 0; i < field_cnt; i++) {
		if (strcmp(name, _columns[i].name) == 0)
			break;
	}
	assert (i < field_cnt);
	return i;
}

char * Catalog::get_field_type(uint64_t id) {
	return _columns[id].type;
}

char * Catalog::get_field_name(uint64_t id) {
	return _columns[id].name;
}


char * Catalog::get_field_type(char * name) {
	return get_field_type( get_field_id(name) );
}

uint64_t Catalog::get_field_index(char * name) {
	return get_field_index( get_field_id(name) );
}

void Catalog::print_schema() {
	printf("\n[Catalog] %s\n", table_name);
	for (UInt32 i = 0; i < field_cnt; i++) {
		printf("\t%s\t%s\t%ld\n", get_field_name(i), 
			get_field_type(i), get_field_size(i));
	}
}
