#include "psu_mr.h"
#include "psu_dsm_system.h"
#include "psu_lock.h"

#include <unistd.h>
#include <stdlib.h>
#include <iostream>
#include <string>
#include <fstream>
#include <vector>

using namespace std;

static int TOTAL_THREADS = 0;
const unsigned int DIST_LOCKNO = 0;
int worker_id = -1;

volatile int map_barrier[1024] __attribute__ ((aligned (4096)));
volatile int red_barrier[1024] __attribute__ ((aligned (4096)));

void psu_mr_setup(unsigned int nthreads) {
    TOTAL_THREADS = nthreads;
    map_barrier[0] = TOTAL_THREADS;
    red_barrier[0] = TOTAL_THREADS;

    vector<string> nodes;
    ifstream in("node_list.txt");
    string line;
    while (getline(in, line)) {
        if (!line.empty()) nodes.push_back(line);
    }
    nodes.pop_back();
    if(TOTAL_THREADS != (int)nodes.size()){
        cout << "TOTAL_THREADS: " << TOTAL_THREADS << "do not match nodes_list.txt size: " << nodes.size() << endl;
        exit(1);
    }
    char name[256];
    gethostname(name, sizeof(name));
    for (int i = 0; i < TOTAL_THREADS; i++) {
        if (nodes[i].find(name) == 0) {
            worker_id = i;
            break;
        }
    }
    if (worker_id == -1) {
    cout << "This machine (" << name << ") is not present in node_list.txt" << endl;
    exit(1);
    }

    psu_init_lock(DIST_LOCKNO);
    psu_dsm_register_datasegment((void*)map_barrier, 4096);
    psu_dsm_register_datasegment((void*)red_barrier, 4096);
}

void barrier(volatile int *counter) {
    psu_mutex_lock(DIST_LOCKNO);
    *counter = *counter - 1;
    psu_mutex_unlock(DIST_LOCKNO);

    while(*counter > 0){
        usleep(10000);
    }
}

int get_worker_id() {
    return worker_id;
}

void task_split(int size_of_data, int *start, int *end) {
    *start = (worker_id * size_of_data) / TOTAL_THREADS;
    *end = ((worker_id + 1) * size_of_data) / TOTAL_THREADS;
}

void psu_mr_map(void* (*map_fp)(void*, void*), void *inpdata, void *opdata) {
    map_fp(inpdata, opdata);
    barrier(&map_barrier[0]);
}

void psu_mr_reduce(void* (*reduce_fp)(void*, void*), void *ipdata, void *opdata) {
    reduce_fp(ipdata, opdata);
    barrier(&red_barrier[0]);
}