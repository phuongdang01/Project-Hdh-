#include "kernel/types.h"
#include "kernel/stat.h"
#include "user/user.h"

#define WORKLOAD_TICKS 300
#define WORK_CHUNK     100000

int
main(void)
{
  int start = uptime();
  int pid = fork();

  if (pid < 0) {
    printf("procstress: fork failed\n");
    exit(1);
  }
  if (pid == 0) {
    volatile uint64 work = 0;

    while (uptime() - start < WORKLOAD_TICKS) {
      for (int i = 0; i < WORK_CHUNK; i++)
        work++;
    }
    (void)work;
    exit(0);
  }

  pause(WORKLOAD_TICKS);
  wait(0);
  exit(0);
}
