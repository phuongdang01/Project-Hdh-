#include "kernel/types.h"
#include "kernel/stat.h"
#include "kernel/fcntl.h"
#include "kernel/fs.h"
#include "kernel/param.h"
#include "user/user.h"

struct cpu_sample {
  int pid;
  uint64 time;
};

static struct cpu_sample cpu_samples[NPROC];
static int next_cpu_sample;

static void
clear_screen(void)
{
  printf("\033[H\033[2J\033[3J");
}

static int
read_text(const char *path, char *buf, int max)
{
  int fd = open(path, O_RDONLY);
  int n;

  if (fd < 0)
    return -1;
  n = read(fd, buf, max - 1);
  close(fd);
  if (n < 0)
    return -1;
  buf[n] = '\0';
  return n;
}

static int
is_digits(const char *s)
{
  if (*s == '\0')
    return 0;
  while (*s) {
    if (*s < '0' || *s > '9')
      return 0;
    s++;
  }
  return 1;
}

static int
starts_with(const char *s, const char *prefix)
{
  while (*prefix) {
    if (*s != *prefix)
      return 0;
    s++;
    prefix++;
  }
  return 1;
}

static void
parse_field(const char *buf, const char *key, char *out, int max)
{
  const char *p = buf;
  int klen = strlen(key);

  out[0] = '\0';
  while (*p) {
    if ((p == buf || *(p - 1) == '\n') && starts_with(p, key)) {
      p += klen;
      while (*p == ' ' || *p == '\t')
        p++;
      int i = 0;
      while (*p && *p != '\n' && i < max - 1)
        out[i++] = *p++;
      out[i] = '\0';
      return;
    }
    p++;
  }
}

static void
print_col(const char *text, int width)
{
  int len = strlen(text);

  printf("%s", text);
  while (len++ < width)
    printf(" ");
}

static void
trim_line(char *text)
{
  int i = 0;

  while (text[i] && text[i] != '\n' && text[i] != '\r')
    i++;
  text[i] = '\0';
}

static uint64
parse_uint64(const char *text)
{
  uint64 value = 0;

  while (*text == ' ' || *text == '\t')
    text++;
  while (*text >= '0' && *text <= '9')
    value = value * 10 + (*text++ - '0');
  return value;
}

static uint64
process_cpu_tenths(int pid, uint64 current, uint64 elapsed, int cpus)
{
  int slot = -1;
  uint64 delta = 0;

  for (int i = 0; i < NPROC; i++) {
    if (cpu_samples[i].pid == pid) {
      slot = i;
      delta = current >= cpu_samples[i].time
                  ? current - cpu_samples[i].time
                  : 0;
      break;
    }
  }
  if (slot < 0) {
    slot = next_cpu_sample;
    next_cpu_sample = (next_cpu_sample + 1) % NPROC;
  }
  cpu_samples[slot].pid = pid;
  cpu_samples[slot].time = current;

  if (elapsed == 0)
    return 0;
  return delta * 1000 / (elapsed * cpus);
}

static uint64
print_process(const char *pid, uint64 elapsed, int cpus)
{
  char path[64];
  char buf[256];
  char name[32], ppid[16], state[16], size[16], cputime[24];
  int pos = 0, n;
  uint64 cpu_tenths;

  const char *prefix = "/proc/";
  const char *suffix = "/status";
  for (int i = 0; prefix[i]; i++)
    path[pos++] = prefix[i];
  for (int i = 0; pid[i]; i++)
    path[pos++] = pid[i];
  for (int i = 0; suffix[i]; i++)
    path[pos++] = suffix[i];
  path[pos] = '\0';

  n = read_text(path, buf, sizeof(buf));
  if (n < 0)
    return 0;

  parse_field(buf, "PPid:", ppid, sizeof(ppid));
  parse_field(buf, "State:", state, sizeof(state));
  parse_field(buf, "Size:", size, sizeof(size));
  parse_field(buf, "CpuTime:", cputime, sizeof(cputime));
  parse_field(buf, "Name:", name, sizeof(name));
  cpu_tenths =
      process_cpu_tenths(atoi(pid), parse_uint64(cputime), elapsed, cpus);

  print_col(pid, 8);
  print_col(ppid, 8);
  print_col(state, 12);
  print_col(size, 12);
  printf("%d.%d%%  ", (int)(cpu_tenths / 10),
         (int)(cpu_tenths % 10));
  printf("%s\n", name);
  return cpu_tenths;
}

int
main(int argc, char *argv[])
{
  int refreshes = 0;
  int interval = 10;
  int round = 0;
  uint64 previous_time = 0;
  int cpu_count = 1;

  if (argc > 1)
    refreshes = atoi(argv[1]);
  if (argc > 2)
    interval = atoi(argv[2]);
  if (interval < 10)
    interval = 10;
  if (interval > 20)
    interval = 20;

  printf("\033[?25l");

  printf("\033[?1049h\033[?25l");

  for (;;) {
    char uptime[128], meminfo[128];
    char memfree[32];
    char cpu_time[24], cpu_count_text[16];
    uint64 elapsed = 0, total_cpu_tenths = 0;
    int fd;
    struct dirent de;
    char name[DIRSIZ + 1];

    clear_screen();
    printf("XV6 TOP  uptime: ");
    if (read_text("/proc/uptime", uptime, sizeof(uptime)) >= 0) {
      parse_field(uptime, "CpuTime:", cpu_time, sizeof(cpu_time));
      parse_field(uptime, "CpuCount:", cpu_count_text,
                  sizeof(cpu_count_text));
      cpu_count = atoi(cpu_count_text);
      if (cpu_count < 1)
        cpu_count = 1;
      uint64 current_time = parse_uint64(cpu_time);
      if (previous_time > 0 && current_time >= previous_time)
        elapsed = current_time - previous_time;
      previous_time = current_time;
      trim_line(uptime);
      printf("%s ticks", uptime);
    } else {
      printf("unknown");
    }

    printf("  refresh: %d.%d s  CPUs: %d\n", interval / 10,
           interval % 10, cpu_count);

    if (read_text("/proc/meminfo", meminfo, sizeof(meminfo)) >= 0) {
      parse_field(meminfo, "MemFree:", memfree, sizeof(memfree));
      trim_line(memfree);
      {
        int i = strlen(memfree);
        while (i > 0 && memfree[i - 1] == ' ')
          i--;
        if (i >= 2 && memfree[i - 1] == 'B') {
          i--;
          while (i > 0 && memfree[i - 1] == ' ')
            i--;
          memfree[i] = '\0';
        }
      }
      printf("MemFree: %s bytes\n", memfree);
    } else {
      printf("MemFree: unknown\n");
    }

    printf("\n");
    print_col("PID", 8);
    print_col("PPID", 8);
    print_col("STATE", 12);
    print_col("SIZE", 12);
    print_col("CPU%", 8);
    printf("NAME\n");

    fd = open("/proc", O_RDONLY);
    if (fd < 0) {
      printf("top: cannot open /proc\n");
    } else {
      while (read(fd, &de, sizeof(de)) == sizeof(de)) {
        if (de.inum == 0)
          continue;
        memmove(name, de.name, DIRSIZ);
        name[DIRSIZ] = '\0';
        if (is_digits(name))
          total_cpu_tenths += print_process(name, elapsed, cpu_count);
      }
      close(fd);
    }

    if (total_cpu_tenths > 1000)
      total_cpu_tenths = 1000;
    printf("CPU total: %d.%d%% (normalized to all CPUs)\n",
           (int)(total_cpu_tenths / 10),
           (int)(total_cpu_tenths % 10));
    printf("\nPress q to exit\033[K");
    round++;
    if (refreshes > 0 && round >= refreshes)
      break;
    if (pause(interval) < 0)
      break;
  }

  printf("\033[0m\033[?25h\033[?1049l");
  exit(0);
}
