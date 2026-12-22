#pragma once

void psu_mr_setup(unsigned int nthreads);
void psu_mr_map(void* (*map_fp)(void*, void*), void *inpdata, void *opdata);
void psu_mr_reduce(void* (*reduce_fp)(void*, void*), void *ipdata, void *opdata);

void task_split(int size_of_data, int *start, int *end);
int get_worker_id();