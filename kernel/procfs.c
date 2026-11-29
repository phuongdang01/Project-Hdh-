#include "types.h"
#include "riscv.h"
#include "defs.h"
#include "param.h"
#include "spinlock.h"
#include "sleeplock.h"
#include "fs.h"
#include "file.h"
#include "stat.h"
#include "proc.h"

// Biến ticks và khóa đồng bộ thời gian từ kernel/trap.c
extern uint ticks;
extern struct spinlock tickslock;

// Inode ảo tĩnh đại diện cho tệp /proc/uptime trong RAM
static struct inode proc_uptime_inode;
static struct inode proc_meminfo_inode;
static struct inode proc_processes_inode;
static struct inode proc_root_inode;
static struct inode proc_pid_inode[NPROC];
static struct inode proc_status_inode[NPROC];
static int proc_inited = 0;
extern struct proc proc[NPROC];

#define PROC_STATUS_INUM_BASE 10000

// Hàm phụ trợ so sánh 2 chuỗi ký tự an toàn trong kernel
static int
procfs_streq(const char *s1, const char *s2)
{
  while (*s1 && (*s1 == *s2)) {
    s1++;
    s2++;
  }
  return (uchar)*s1 - (uchar)*s2;
}

// Hàm phụ trợ chuyển đổi số nguyên dương sang chuỗi ASCII
static int
procfs_itoa(char *buf, uint n)
{
  char tmp[16];
  int i = 0, j = 0;

  if (n == 0) {
    buf[j++] = '0';
    buf[j] = '\0';
    return j;
  }

  while (n > 0) {
    tmp[i++] = (n % 10) + '0';
    n /= 10;
  }

  while (i > 0)
    buf[j++] = tmp[--i];
  buf[j] = '\0';
  return j;
}

static int
procfs_itoa64(char *buf, uint64 n)
{
  char tmp[24];
  int i = 0, j = 0;

  if (n == 0) {
    buf[j++] = '0';
    buf[j] = '\0';
    return j;
  }

  while (n > 0) {
    tmp[i++] = (n % 10) + '0';
    n /= 10;
  }

  while (i > 0)
    buf[j++] = tmp[--i];
  buf[j] = '\0';
  return j;
}

static char *
procfs_state_name(enum procstate state)
{
  switch (state) {
  case USED:
    return "USED";
  case SLEEPING:
    return "SLEEP";
  case RUNNABLE:
    return "RUNNABLE";
  case RUNNING:
    return "RUNNING";
  case ZOMBIE:
    return "ZOMBIE";
  default:
    return "UNUSED";
  }
}

static void
procfs_append(char *buf, int *len, int max, char *text)
{
  while (*text && *len < max - 1)
    buf[(*len)++] = *text++;
}

static int
procfs_parse_status_path(char *path)
{
  int i = path[0] == '/' ? 6 : 5;
  int pid = 0;

  if ((path[0] == '/' && path[1] != 'p') ||
      (path[0] == '/' && path[2] != 'r') || (path[0] != '/' && path[0] != 'p'))
    return -1;
  if (path[i] < '0' || path[i] > '9')
    return -1;
  while (path[i] >= '0' && path[i] <= '9')
    pid = pid * 10 + path[i++] - '0';
  if (procfs_streq(path + i, "/status") != 0)
    return -1;
  return pid > 0 ? pid : -1;
}

int
procfs_is_path(char *path)
{
  return procfs_streq(path, "/proc") == 0 || procfs_streq(path, "proc") == 0 ||
         (procfs_streq(path, "/proc/") == 0) ||
         (path[0] == '/' && path[1] == 'p' && path[2] == 'r' &&
          path[3] == 'o' && path[4] == 'c' && path[5] == '/') ||
         (path[0] == 'p' && path[1] == 'r' && path[2] == 'o' &&
          path[3] == 'c' && path[4] == '/');
}

int
is_procfs_path(const char *path)
{
  return procfs_is_path((char *)path);
}

static int
procfs_parse_pid_path(char *path)
{
  int i = path[0] == '/' ? 6 : 5;
  int pid = 0;

  if (path[0] == '/' &&
      (path[1] != 'p' || path[2] != 'r' || path[3] != 'o' ||
       path[4] != 'c' || path[5] != '/'))
    return -1;
  if (path[0] != '/' &&
      (path[0] != 'p' || path[1] != 'r' || path[2] != 'o' ||
       path[3] != 'c' || path[4] != '/'))
    return -1;
  if (path[i] < '0' || path[i] > '9')
    return -1;
  while (path[i] >= '0' && path[i] <= '9')
    pid = pid * 10 + path[i++] - '0';
  if (path[i] != '\0')
    return -1;
  return pid > 0 ? pid : -1;
}

// 1. Hàm tra cứu và cấp phát Inode ảo cho ProcFS
struct inode *
procfs_lookup(char *path)
{
  // Khởi tạo Inode ảo một lần duy nhất
  if (proc_inited == 0) {
    initsleeplock(&proc_root_inode.lock, "proc_root");
    proc_root_inode.dev = 0;
    proc_root_inode.inum = 9000;
    proc_root_inode.ref = 0;
    proc_root_inode.type = T_PROC;
    proc_root_inode.valid = 1;
    proc_root_inode.nlink = 1;
    initsleeplock(&proc_uptime_inode.lock, "proc_uptime");
    proc_uptime_inode.dev = 0;
    proc_uptime_inode.inum = 9999; // Định danh inum ảo đặc biệt
    proc_uptime_inode.ref = 0;
    proc_uptime_inode.type = T_PROC;
    proc_uptime_inode.valid = 1; // valid = 1 để ilock() không đọc block từ đĩa
    proc_uptime_inode.nlink = 1;
    initsleeplock(&proc_meminfo_inode.lock, "proc_meminfo");
    proc_meminfo_inode.dev = 0;
    proc_meminfo_inode.inum = 9998;
    proc_meminfo_inode.ref = 0;
    proc_meminfo_inode.type = T_PROC;
    proc_meminfo_inode.valid = 1;
    proc_meminfo_inode.nlink = 1;
    initsleeplock(&proc_processes_inode.lock, "proc_processes");
    proc_processes_inode.dev = 0;
    proc_processes_inode.inum = 9997;
    proc_processes_inode.ref = 0;
    proc_processes_inode.type = T_PROC;
    proc_processes_inode.valid = 1;
    proc_processes_inode.nlink = 1;
    for (int i = 0; i < NPROC; i++) {
      initsleeplock(&proc_pid_inode[i].lock, "proc_pid");
      proc_pid_inode[i].dev = 0;
      proc_pid_inode[i].inum = 9100 + i;
      proc_pid_inode[i].type = T_PROC;
      proc_pid_inode[i].valid = 1;
      proc_pid_inode[i].nlink = 1;
      initsleeplock(&proc_status_inode[i].lock, "proc_status");
      proc_status_inode[i].dev = 0;
      proc_status_inode[i].inum = PROC_STATUS_INUM_BASE + i;
      proc_status_inode[i].type = T_PROC;
      proc_status_inode[i].valid = 1;
      proc_status_inode[i].nlink = 1;
    }
    proc_inited = 1;
  }

  if (procfs_streq(path, "/proc") == 0 ||
      procfs_streq(path, "proc") == 0 ||
      procfs_streq(path, "/proc/") == 0 ||
      procfs_streq(path, "proc/") == 0) {
    proc_root_inode.ref++;
    return &proc_root_inode;
  }

  // Khớp đường dẫn /proc/uptime hoặc proc/uptime
  if (procfs_streq(path, "/proc/uptime") == 0 ||
      procfs_streq(path, "proc/uptime") == 0) {
    proc_uptime_inode.ref++;
    return &proc_uptime_inode;
  }
  if (procfs_streq(path, "/proc/meminfo") == 0 ||
      procfs_streq(path, "proc/meminfo") == 0) {
    proc_meminfo_inode.ref++;
    return &proc_meminfo_inode;
  }
  if (procfs_streq(path, "/proc/processes") == 0 ||
      procfs_streq(path, "proc/processes") == 0) {
    proc_processes_inode.ref++;
    return &proc_processes_inode;
  }
  int pid = procfs_parse_status_path(path);
  if (pid > 0) {
    struct procinfo info;
    if (procinfo_get(pid, &info) == 0) {
      int slot = pid % NPROC;
      proc_status_inode[slot].ref++;
      proc_status_inode[slot].inum = PROC_STATUS_INUM_BASE + pid;
      return &proc_status_inode[slot];
    }
  }
  pid = procfs_parse_pid_path(path);
  if (pid > 0) {
    struct procinfo info;
    if (procinfo_get(pid, &info) == 0) {
      int slot = pid % NPROC;
      proc_pid_inode[slot].ref++;
      proc_pid_inode[slot].inum = 9100 + pid;
      return &proc_pid_inode[slot];
    }
  }
  return 0; // Trả về null nếu không tìm thấy tệp
}

// 2. Logic sinh dữ liệu on-demand cho /proc/uptime
int
procfs_read_uptime(int user_dst, uint64 dst, uint off, uint n)
{
  char buf[96];
  char number[24];
  int len = 0;

  // Chiếm khóa tickslock an toàn trước khi đọc ticks
  acquire(&tickslock);
  uint cur_ticks = ticks;
  release(&tickslock);

  // Định dạng chuỗi: "<ticks>\n"
  len += procfs_itoa(buf + len, cur_ticks);
  buf[len++] = '\n';
  memmove(buf + len, "CpuTime: ", 9);
  len += 9;
  procfs_itoa64(number, r_time());
  int digits = strlen(number);
  memmove(buf + len, number, digits);
  len += digits;
  memmove(buf + len, "\nCpuCount: ", 11);
  len += 11;
  len += procfs_itoa(buf + len, proc_active_cpu_count());
  buf[len++] = '\n';
  buf[len] = '\0';

  // Nếu vị trí đọc (offset) vượt quá độ dài dữ liệu hiện có -> trả về 0 (EOF)
  if (off >= len)
    return 0;

  // Tính số lượng byte thực tế cần chép
  uint m = len - off;
  if (m > n)
    m = n;

  // Sao chép an toàn từ buffer kernel sang buffer của user process
  if (either_copyout(user_dst, dst, buf + off, m) == -1)
    return -1;

  return m;
}

int
procfs_read_meminfo(int user_dst, uint64 dst, uint off, uint n)
{
  char buf[64];
  uint64 free_b = freemem();
  int len = 0;

  char *prefix = "MemFree: ";
  while (*prefix) {
    buf[len++] = *prefix++;
  }

  len += procfs_itoa(buf + len, free_b);
  buf[len++] = '\n';
  buf[len] = '\0';

  if (off >= len)
    return 0;

  uint m = len - off;
  if (m > n)
    m = n;

  if (either_copyout(user_dst, dst, buf + off, m) == -1)
    return -1;

  return m;
}

int
procfs_read_processes(int user_dst, uint64 dst, uint off, uint n)
{
  struct proc *p;
  char line[96];
  char number[24];
  int len, pos = 0, copied = 0;
  uint start, count;

  procfs_append(line, &pos, sizeof(line), "PID STATE SIZE NAME\n");
  len = pos;
  pos = 0;
  if (off < len && copied < n) {
    start = off;
    count = len - start;
    if (count > n - copied)
      count = n - copied;
    if (either_copyout(user_dst, dst + copied, line + start, count) == -1)
      return -1;
    copied += count;
  }
  pos = len;

  for (p = proc; p < &proc[NPROC] && copied < n; p++) {
    acquire(&p->lock);
    if (p->state != UNUSED) {
      len = 0;
      procfs_itoa(number, p->pid);
      procfs_append(line, &len, sizeof(line), number);
      procfs_append(line, &len, sizeof(line), " ");
      procfs_append(line, &len, sizeof(line), procfs_state_name(p->state));
      procfs_append(line, &len, sizeof(line), " ");
      procfs_itoa64(number, p->sz);
      procfs_append(line, &len, sizeof(line), number);
      procfs_append(line, &len, sizeof(line), " ");
      procfs_append(line, &len, sizeof(line), p->name);
      procfs_append(line, &len, sizeof(line), "\n");
      if (off < pos + len) {
        start = off > pos ? off - pos : 0;
        count = len - start;
        if (count > n - copied)
          count = n - copied;
        if (either_copyout(user_dst, dst + copied, line + start, count) == -1) {
          release(&p->lock);
          return -1;
        }
        copied += count;
      }
      pos += len;
    }
    release(&p->lock);
  }
  return copied;
}

static int
procfs_read_status(int user_dst, uint64 dst, uint off, uint n, int pid)
{
  char buf[256];
  int len = proc_get_status_str(pid, buf, sizeof(buf));
  uint m;

  if (len < 0 || off >= len)
    return len < 0 ? -1 : 0;
  m = len - off;
  if (m > n)
    m = n;
  if (either_copyout(user_dst, dst, buf + off, m) == -1)
    return -1;
  return m;
}

static int
procfs_copy_dirents(int user_dst, uint64 dst, uint off, uint n,
                    struct dirent *entries, int count)
{
  uint pos = 0;
  int copied = 0;

  for (int i = 0; i < count && copied < n; i++) {
    uint len = sizeof(struct dirent);
    if (off < pos + len) {
      uint start = off > pos ? off - pos : 0;
      uint m = len - start;
      if (m > n - copied)
        m = n - copied;
      if (either_copyout(user_dst, dst + copied,
                         (char *)&entries[i] + start, m) == -1)
        return -1;
      copied += m;
    }
    pos += len;
  }
  return copied;
}

static int
procfs_readdir_root(int user_dst, uint64 dst, uint off, uint n)
{
  struct dirent entries[NPROC + 4];
  int count = 0;

  memset(entries, 0, sizeof(entries));
  memmove(entries[count].name, ".", 2);
  entries[count].inum = 9000;
  count++;
  memmove(entries[count].name, "..", 3);
  entries[count].inum = 9000;
  count++;
  memmove(entries[count].name, "uptime", 7);
  entries[count].inum = 9999;
  count++;
  memmove(entries[count].name, "meminfo", 8);
  entries[count].inum = 9998;
  count++;

  for (struct proc *p = proc; p < &proc[NPROC] && count < NPROC + 4; p++) {
    char number[16];
    int len;

    acquire(&p->lock);
    if (p->state != UNUSED) {
      len = procfs_itoa(number, p->pid);
      memmove(entries[count].name, number, len);
      entries[count].name[len] = '\0';
      entries[count].inum = 9100 + p->pid;
      count++;
    }
    release(&p->lock);
  }
  return procfs_copy_dirents(user_dst, dst, off, n, entries, count);
}

static int
procfs_readdir_pid(int pid, int user_dst, uint64 dst, uint off, uint n)
{
  struct dirent entries[3];

  memset(entries, 0, sizeof(entries));
  memmove(entries[0].name, ".", 2);
  entries[0].inum = 9100 + pid;
  memmove(entries[1].name, "..", 3);
  entries[1].inum = 9000;
  memmove(entries[2].name, "status", 7);
  entries[2].inum = 10000 + pid;
  return procfs_copy_dirents(user_dst, dst, off, n, entries, 3);
}

// 3. Hàm điều phối đọc chính của hệ thống tệp ảo ProcFS
int
procfs_read(struct inode *ip, int user_dst, uint64 dst, uint off, uint n)
{
  if (ip == &proc_root_inode || ip->inum == 9000) {
    return procfs_readdir_root(user_dst, dst, off, n);
  }
  if (ip->inum >= 9100 && ip->inum < 9100 + NPROC) {
    return procfs_readdir_pid(ip->inum - 9100, user_dst, dst, off, n);
  }
  if (ip == &proc_uptime_inode || ip->inum == 9999) {
    return procfs_read_uptime(user_dst, dst, off, n);
  }
  if (ip == &proc_meminfo_inode || ip->inum == 9998) {
    return procfs_read_meminfo(user_dst, dst, off, n);
  }
  if (ip == &proc_processes_inode || ip->inum == 9997) {
    return procfs_read_processes(user_dst, dst, off, n);
  }
  if (ip->inum >= PROC_STATUS_INUM_BASE) {
    return procfs_read_status(user_dst, dst, off, n,
                              ip->inum - PROC_STATUS_INUM_BASE);
  }
  return -1;
}