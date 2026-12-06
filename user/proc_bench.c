#include "kernel/types.h"
#include "kernel/fcntl.h"
#include "user/user.h"

#define SAMPLE_COUNT 10
#define OPS_PER_SAMPLE 20
#define BAR_WIDTH 40

static uint64 direct_samples[SAMPLE_COUNT];
static uint64 proc_samples[SAMPLE_COUNT];
static volatile uint64 result_sink;

static uint64
read_time_counter(void)
{
  uint64 value;

  asm volatile("rdtime %0" : "=r"(value));
  return value;
}

static int
read_proc_uptime(uint64 *value)
{
  char buf[64];
  int fd = open("/proc/uptime", O_RDONLY);
  int n;
  uint64 result = 0;
  int digits = 0;

  if (fd < 0)
    return -1;
  n = read(fd, buf, sizeof(buf) - 1);
  if (close(fd) < 0 || n <= 0)
    return -1;
  buf[n] = '\0';

  for (int i = 0; buf[i] >= '0' && buf[i] <= '9'; i++) {
    result = result * 10 + buf[i] - '0';
    digits++;
  }
  if (digits == 0 || buf[digits] != '\n')
    return -1;

  *value = result;
  return 0;
}

static int
measure_direct(uint64 *elapsed)
{
  uint64 checksum = 0;
  uint64 start = read_time_counter();

  for (int i = 0; i < OPS_PER_SAMPLE; i++) {
    int value = uptime();

    if (value < 0)
      return -1;
    checksum += value;
  }

  *elapsed = read_time_counter() - start;
  result_sink = checksum;
  return 0;
}

static int
measure_proc(uint64 *elapsed)
{
  uint64 checksum = 0;
  uint64 start = read_time_counter();

  for (int i = 0; i < OPS_PER_SAMPLE; i++) {
    uint64 value;

    if (read_proc_uptime(&value) < 0)
      return -1;
    checksum += value;
  }

  *elapsed = read_time_counter() - start;
  result_sink = checksum;
  return 0;
}

static uint64
mean(const uint64 samples[SAMPLE_COUNT])
{
  uint64 sum = 0;

  for (int i = 0; i < SAMPLE_COUNT; i++)
    sum += samples[i];
  return sum / SAMPLE_COUNT;
}

static uint64
minimum(const uint64 samples[SAMPLE_COUNT])
{
  uint64 result = samples[0];

  for (int i = 1; i < SAMPLE_COUNT; i++)
    if (samples[i] < result)
      result = samples[i];
  return result;
}

static uint64
maximum(const uint64 samples[SAMPLE_COUNT])
{
  uint64 result = samples[0];

  for (int i = 1; i < SAMPLE_COUNT; i++)
    if (samples[i] > result)
      result = samples[i];
  return result;
}

static void
print_fixed(uint64 value)
{
  printf("%ld.%d%d", value / 100, (int)((value / 10) % 10),
         (int)(value % 10));
}

static void
print_bar(const char *label, uint64 value, uint64 scale)
{
  uint length = scale ? value * BAR_WIDTH / scale : 0;

  if (value && length == 0)
    length = 1;
  printf("%s | ", label);
  for (uint i = 0; i < length; i++)
    printf("#");
  printf(" ");
  print_fixed(value);
  printf("\n");
}

int
main(void)
{
  for (int i = 0; i < SAMPLE_COUNT; i++) {
    uint64 elapsed;

    if ((i & 1) == 0) {
      if (measure_direct(&elapsed) < 0)
        goto failed;
      direct_samples[i] = elapsed * 100 / OPS_PER_SAMPLE;
      if (measure_proc(&elapsed) < 0)
        goto failed;
      proc_samples[i] = elapsed * 100 / OPS_PER_SAMPLE;
    } else {
      if (measure_proc(&elapsed) < 0)
        goto failed;
      proc_samples[i] = elapsed * 100 / OPS_PER_SAMPLE;
      if (measure_direct(&elapsed) < 0)
        goto failed;
      direct_samples[i] = elapsed * 100 / OPS_PER_SAMPLE;
    }
  }

  printf("Latency benchmark: uptime syscall vs /proc/uptime\n");
  printf("Samples: %d; operations per sample: %d\n", SAMPLE_COUNT,
         OPS_PER_SAMPLE);
  printf("Timer: rdtime time-counter ticks; values are ticks per operation\n");
  printf("\nCSV (latency in time-counter ticks/op):\n");
  printf("sample,direct_syscall,proc_open_read_close\n");
  for (int i = 0; i < SAMPLE_COUNT; i++) {
    printf("%d,", i + 1);
    print_fixed(direct_samples[i]);
    printf(",");
    print_fixed(proc_samples[i]);
    printf("\n");
  }

  uint64 direct_mean = mean(direct_samples);
  uint64 proc_mean = mean(proc_samples);
  printf("\nSummary (Mean and Min-Max spread; ticks/op):\n");
  printf("direct syscall uptime(): mean=");
  print_fixed(direct_mean);
  printf(" spread=");
  print_fixed(minimum(direct_samples));
  printf("-");
  print_fixed(maximum(direct_samples));
  printf("\n/proc/uptime open+read+close: mean=");
  print_fixed(proc_mean);
  printf(" spread=");
  print_fixed(minimum(proc_samples));
  printf("-");
  print_fixed(maximum(proc_samples));
  printf("\n\nMean latency comparison (ticks/op):\n");
  uint64 scale = direct_mean > proc_mean ? direct_mean : proc_mean;
  print_bar("uptime syscall", direct_mean, scale);
  print_bar("/proc/uptime", proc_mean, scale);

  exit(0);

failed:
  printf("proc_bench: failed to read uptime data\n");
  exit(1);
}
