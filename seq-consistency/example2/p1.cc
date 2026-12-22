//Program 1 of the sequential consistency check

#include <stdlib.h>
#include <stdio.h>
#include <unistd.h>
#include "psu_dsm_system.h"

int a __attribute__ ((aligned (4096)));
int b __attribute__ ((aligned (4096)));

int main(int argc, char* argv[])
{
	psu_dsm_register_datasegment(&a, 4096*2);
	a = 1;
	sleep(30);
	return 0;
}