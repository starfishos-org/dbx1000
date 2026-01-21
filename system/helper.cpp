#include "global.h"
#include "helper.h"
#include "mem_alloc.h"
#include "time.h"

std::vector<int> thread_bind_cpu_list;
bool external_thread_bind_cpu = false;
std::string thread_bind_cpu_list_filename;

int get_bind_cpu_id(int tid) {
	return external_thread_bind_cpu ? thread_bind_cpu_list[tid % g_thread_cnt] : tid;
}

// Get the machine ID that a thread belongs to
int get_machine_id(int thd_id) {
	return thd_id / g_threads_per_machine;
}

// Get the starting warehouse ID for a machine (1-indexed)
int get_local_wh_start(int machine_id) {
	int wh_per_machine = g_num_wh / g_num_machines;
	return machine_id * wh_per_machine + 1;
}

// Get the number of warehouses for a machine
int get_local_wh_count(int machine_id) {
	return g_num_wh / g_num_machines;
}

bool itemid_t::operator==(const itemid_t &other) const {
	return (type == other.type && location == other.location);
}

bool itemid_t::operator!=(const itemid_t &other) const {
	return !(*this == other);
}

void itemid_t::operator=(const itemid_t &other){
	this->valid = other.valid;
	this->type = other.type;
	this->location = other.location;
	assert(*this == other);
	assert(this->valid);
}

void itemid_t::init() {
	valid = false;
	location = 0;
	next = NULL;
}

int get_thdid_from_txnid(uint64_t txnid) {
	return txnid % g_thread_cnt;
}

uint64_t get_part_id(void * addr) {
	return ((uint64_t)addr / PAGE_SIZE) % g_part_cnt; 
}

uint64_t key_to_part(uint64_t key) {
	if (g_part_alloc)
		return key % g_part_cnt;
	else 
		return 0;
}

uint64_t merge_idx_key(UInt64 key_cnt, UInt64 * keys) {
	UInt64 len = 64 / key_cnt;
	UInt64 key = 0;
	for (UInt32 i = 0; i < len; i++) {
		assert(keys[i] < (1UL << len));
		key = (key << len) | keys[i];
	}
	return key;
}

uint64_t merge_idx_key(uint64_t key1, uint64_t key2) {
	assert(key1 < (1UL << 32) && key2 < (1UL << 32));
	return key1 << 32 | key2;
}

uint64_t merge_idx_key(uint64_t key1, uint64_t key2, uint64_t key3) {
	assert(key1 < (1 << 21) && key2 < (1 << 21) && key3 < (1 << 21));
	return key1 << 42 | key2 << 21 | key3;
}

/****************************************************/
// Global Clock!
/****************************************************/
/*
inline uint64_t get_server_clock() {
#if defined(__i386__)
    uint64_t ret;
    __asm__ __volatile__("rdtsc" : "=A" (ret));
#elif defined(__x86_64__)
    unsigned hi, lo;
    __asm__ __volatile__ ("rdtsc" : "=a"(lo), "=d"(hi));
    uint64_t ret = ( (uint64_t)lo)|( ((uint64_t)hi)<<32 );
	ret = (uint64_t) ((double)ret / CPU_FREQ);
#else 
	timespec * tp = new timespec;
    clock_gettime(CLOCK_REALTIME, tp);
    uint64_t ret = tp->tv_sec * 1000000000 + tp->tv_nsec;
#endif
    return ret;
}

inline uint64_t get_sys_clock() {
#ifndef NOGRAPHITE
	static volatile uint64_t fake_clock = 0;
	if (warmup_finish)
		return CarbonGetTime();   // in ns
	else {
		return ATOM_ADD_FETCH(fake_clock, 100);
	}
#else
	if (TIME_ENABLE) 
		return get_server_clock();
	return 0;
#endif
}
*/
void myrand::init(uint64_t seed) {
	this->seed = seed;
}

uint64_t myrand::next() {
	seed = (seed * 1103515247UL + 12345UL) % (1UL<<63);
	return (seed / 65537) % RAND_MAX;
}

int parse_cpu_bind_file(const std::string& filename) {
    std::ifstream file(filename);
    if (!file.is_open()) {
        std::cerr << "Failed to open CPU bind file: " << filename << std::endl;
        return -1;
    }

    external_thread_bind_cpu = true;

    std::string line;
    if (std::getline(file, line)) {
        std::istringstream iss(line);
        std::string token;
        while (std::getline(iss, token, ',')) {
            // 去除前后空白
            token.erase(0, token.find_first_not_of(" \t"));
            token.erase(token.find_last_not_of(" \t") + 1);

            size_t dash_pos = token.find('-');
            if (dash_pos != std::string::npos) {
                try {
                    int start = std::stoi(token.substr(0, dash_pos));
                    int end = std::stoi(token.substr(dash_pos + 1));
                    if (start > end) {
                        std::cerr << "Invalid range: " << token << std::endl;
                        continue;
                    }
                    for (int i = start; i <= end; ++i) {
                        thread_bind_cpu_list.push_back(i);
                    }
                } catch (const std::exception& e) {
                    std::cerr << "Invalid range token: " << token << " (" << e.what() << ")" << std::endl;
                    continue;
                }
            } else {
                try {
                    int cpu = std::stoi(token);
                    thread_bind_cpu_list.push_back(cpu);
                } catch (const std::exception& e) {
                    std::cerr << "Invalid number: " << token << " (" << e.what() << ")" << std::endl;
                    continue;
                }
            }
        }
    }

    if (thread_bind_cpu_list.empty()) {
        std::cerr << "No CPU bind data found\n";
        return -1;
    }

    if (thread_bind_cpu_list.size() < static_cast<size_t>(g_thread_cnt)) {
        std::cerr << "CPU bind file size is less than thread number\n";
        return -1;
    }

    std::cerr << "bind " << thread_bind_cpu_list.size() << " cpu: ";
    for (int cpu : thread_bind_cpu_list) {
        std::cerr << cpu << " ";
    }
    std::cerr << std::endl;

    return 0;
}


