// test_lock.cc - multi-machine test for the distributed mutex (Ricart-Agrawala)
//
// Run the SAME binary on every participating machine, from the same directory
// (which must be shared between the machines, e.g. an NFS home directory) and
// with the same node_list.txt.
//
//   ./test_lock <iterations> <hold_ms> <num_nodes> [startup_delay_s] [lockno]
//
// How violations are detected (two independent checks):
//   1. GUARD FILE: inside the critical section every node creates a guard file
//      with O_CREAT|O_EXCL. If the file already exists, another node is
//      (wrongly) inside the critical section at the same time -> VIOLATION.
//   2. SHARED COUNTER: inside the critical section every node does a slow
//      read-modify-write (read, sleep hold_ms, write+1) on a counter file.
//      If mutual exclusion is broken, increments get lost and the final value
//      is less than iterations * num_nodes.

#include "psu_lock.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

static char counter_file[128];
static char guard_file[128];

static int read_counter() {
  FILE* f = fopen(counter_file, "r");
  int v = 0;
  if (f) {
    if (fscanf(f, "%d", &v) != 1) v = 0;
    fclose(f);
  }
  return v;
}

static void write_counter(int v) {
  FILE* f = fopen(counter_file, "w");
  if (!f) {
    perror("fopen counter");
    exit(1);
  }
  fprintf(f, "%d\n", v);
  fclose(f);   // close flushes to the file server (NFS close-to-open consistency)
}

static double now() {
  struct timeval tv;
  gettimeofday(&tv, nullptr);
  return tv.tv_sec + tv.tv_usec / 1e6;
}

int main(int argc, char* argv[]) {
  int iterations = argc > 1 ? atoi(argv[1]) : 5;
  int hold_ms    = argc > 2 ? atoi(argv[2]) : 200;
  int num_nodes  = argc > 3 ? atoi(argv[3]) : 3;
  int delay_s    = argc > 4 ? atoi(argv[4]) : 0;
  unsigned lockno = argc > 5 ? (unsigned)atoi(argv[5]) : 0;
  int expected   = iterations * num_nodes;

  snprintf(counter_file, sizeof(counter_file), "lock_test_counter_%u.txt", lockno);
  snprintf(guard_file, sizeof(guard_file), "lock_test_guard_%u.txt", lockno);

  char host[256];
  gethostname(host, sizeof(host));

  psu_init_lock(lockno);
  printf("[%s] initialised lock %u, starting in %d s\n", host, lockno, delay_s);
  fflush(stdout);
  sleep(delay_s);   // lets you test nodes that start at different times

  srand(getpid() ^ (unsigned)time(nullptr));
  int violations = 0;

  for (int i = 1; i <= iterations; i++) {
    psu_mutex_lock(lockno);
    double t_in = now();

    // ---- critical section ----
    int fd = open(guard_file, O_CREAT | O_EXCL | O_WRONLY, 0644);
    if (fd < 0) {
      printf("[%s] *** VIOLATION: guard file already exists (errno=%s) "
             "- someone else is in the critical section!\n",
             host, strerror(errno));
      violations++;
    } else {
      write(fd, host, strlen(host));
      close(fd);
    }

    int before = read_counter();
    usleep(hold_ms * 1000);          // hold the lock for a while
    write_counter(before + 1);

    if (fd >= 0) unlink(guard_file);
    // ---- end critical section ----

    double t_out = now();
    printf("[%s] iter %2d/%d  counter %d -> %d  (held %.0f ms)\n", host, i,
           iterations, before, before + 1, (t_out - t_in) * 1000);
    fflush(stdout);

    psu_mutex_unlock(lockno);

    usleep((rand() % 100) * 1000);   // small random pause outside the lock
  }

  // IMPORTANT: do not exit yet. Other nodes may still need a REPLY from us,
  // so keep this process (and its gRPC server) alive until everyone is done.
  printf("[%s] finished my %d iterations, waiting for the others...\n", host,
         iterations);
  fflush(stdout);
  for (int waited = 0; read_counter() < expected && waited < 300; waited++)
    sleep(1);
  sleep(3);   // grace period so the last deferred replies get delivered

  int final = read_counter();
  printf("[%s] final counter = %d (expected %d), violations seen here = %d\n",
         host, final, expected, violations);
  if (final == expected && violations == 0)
    printf("[%s] PASS\n", host);
  else
    printf("[%s] FAIL\n", host);
  return (final == expected && violations == 0) ? 0 : 1;
}
