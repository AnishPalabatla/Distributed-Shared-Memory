//Program 1 of the sequential consistency check
#include <unistd.h>
#include <stdlib.h>
#include <stdio.h>
#include "psu_dsm_system.h"

int a __attribute__ ((aligned (4096)));
int flag __attribute__ ((aligned (4096)));

int main(int argc, char* argv[])
{
	psu_dsm_register_datasegment(&a, 4096*2);
	a = 1;
	flag = 1;
	sleep(30);
	return 0;
}
