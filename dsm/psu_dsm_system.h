#pragma once
#include <stddef.h>

typedef void* psu_dsm_ptr_t;

psu_dsm_ptr_t psu_dsm_malloc(char* name, size_t size);
void psu_dsm_register_datasegment(void* psu_ds_start, size_t psu_ds_size);