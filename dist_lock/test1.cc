#include <stdio.h>
#include <unistd.h>
#include "psu_lock.h"

int main() {
  char host[256];
  gethostname(host, sizeof(host));

  psu_init_lock(0);
  printf("[%s] init done, asking for the lock...\n", host);
  fflush(stdout);

  psu_mutex_lock(0);
  printf("[%s] GOT the lock, inside critical section\n", host);
  fflush(stdout);
  sleep(2);                      // hold it for 2 seconds
  printf("[%s] releasing the lock\n", host);
  fflush(stdout);
  psu_mutex_unlock(0);

  // Stay alive so the other nodes can still get replies from us.
  sleep(10);
  printf("[%s] done\n", host);
  return 0;
}