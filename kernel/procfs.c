#include "types.h"
#include "riscv.h"
#include "defs.h"
#include "param.h"
#include "spinlock.h"
#include "sleeplock.h"
#include "fs.h"
#include "file.h"
#include "stat.h"
#include "memlayout.h"
#include "proc.h"

// Quy ước virtual_inum trong ProcFS
#define PROCFS_ROOT_INUM      9000
#define PROCFS_UPTIME_INUM    9001
#define PROCFS_MEMINFO_INUM   9002
#define PROCFS_PROCESSES_INUM 9003
#define PROCFS_PROC_DIR_BASE  9100
#define PROCFS_STATUS_BASE    9200
#define PROCFS_MAPS_BASE      9300
#define PROCFS_NICE_BASE      9400

extern uint ticks;
extern struct spinlock tickslock;
extern struct proc proc[NPROC];

// Kiểm tra xem đường dẫn có thuộc hệ thống tệp ProcFS hay không
int
is_procfs_path(const char *path)
{
  if (path == 0)
    return 0;
  if (path[0] == '/') {
    return (strncmp(path, "/proc", 5) == 0 &&
            (path[5] == '\0' || path[5] == '/'));
  }
  return (strncmp(path, "proc", 4) == 0 && (path[4] == '\0' || path[4] == '/'));
}

int
procfs_is_path(char *path)
{
  return is_procfs_path(path);
}

int
procfs_is_writable(struct inode *ip)
{
  if (ip == 0 || ip->type != T_PROC)
    return 0;
  return (ip->inum >= PROCFS_NICE_BASE && ip->inum < PROCFS_NICE_BASE + NPROC);
}

// So sánh 2 chuỗi ký tự
static int
procfs_streq(const char *s1, const char *s2)
{
  while (*s1 && (*s1 == *s2)) {
    s1++;
    s2++;
  }
  return (uchar)*s1 - (uchar)*s2;
}

// Chuyển đổi số nguyên không âm (64-bit) sang chuỗi ASCII
static int
procfs_itoa(char *buf, uint64 n)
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

  while (i > 0) {
    buf[j++] = tmp[--i];
  }
  buf[j] = '\0';
  return j;
}

static int
procfs_itoa64(char *buf, uint64 n)
{
  return procfs_itoa(buf, n);
}

static int
is_all_digits(const char *s)
{
  if (*s == 0)
    return 0;
  while (*s) {
    if (*s < '0' || *s > '9')
      return 0;
    s++;
  }
  return 1;
}

static int
proc_atoi(const char *s)
{
  int n = 0;
  while (*s >= '0' && *s <= '9') {
    n = n * 10 + (*s - '0');
    s++;
  }
  return n;
}

static char *
procfs_state_name(enum procstate state)
{
  switch (state) {
  case UNUSED:
    return "UNUSED";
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
    return "UNKNOWN";
  }
}

static void
procfs_append(char *buf, int *len, int max, char *text)
{
  while (*text && *len < max - 1)
    buf[(*len)++] = *text++;
}

static int
procfs_proc_alive(int idx, int pid)
{
  acquire(&proc[idx].lock);
  int alive = (proc[idx].state != UNUSED && proc[idx].state != ZOMBIE &&
               proc[idx].pid == pid);
  release(&proc[idx].lock);
  return alive;
}

// Tìm vị trí process trong mảng proc[] theo pid. Trả về idx hoặc -1 nếu không tồn tại.
static int
proc_find_idx_by_pid(int pid)
{
  if (pid <= 0)
    return -1;
  for (int i = 0; i < NPROC; i++) {
    acquire(&proc[i].lock);
    if (proc[i].state != UNUSED && proc[i].pid == pid) {
      release(&proc[i].lock);
      return i;
    }
    release(&proc[i].lock);
  }
  return -1;
}

// Cấp phát & Khởi tạo Inode ảo trên RAM qua iget(ROOTDEV, virtual_inum)
static struct inode *
procfs_get_inode(uint inum)
{
  struct inode *ip = iget(ROOTDEV, inum);
  if (ip == 0)
    return 0;
  ip->type = T_PROC;
  ip->valid = 1;
  ip->nlink = 1;
  ip->size = 0;
  return ip;
}

// Phân giải chính xác cây thư mục ảo 2 cấp
struct inode *
procfs_lookup(char *path)
{
  char name1[DIRSIZ];
  char name2[DIRSIZ];
  char *p = path;

  // Bước 1: Lấy thành phần đầu tiên, bắt buộc phải là "proc"
  p = skipelem(p, name1);
  if (p == 0 || procfs_streq(name1, "proc") != 0)
    return 0;

  // Nếu đường dẫn dừng sau "proc" (e.g. "/proc", "proc", "/proc/")
  if (*p == '\0') {
    return procfs_get_inode(PROCFS_ROOT_INUM);
  }

  // Bước 2: Lấy thành phần thứ 2 (cấp 1)
  p = skipelem(p, name1);
  if (p == 0)
    return procfs_get_inode(PROCFS_ROOT_INUM);

  // Nếu kết thúc sau thành phần thứ 2 (e.g. "/proc/uptime", "/proc/1", "/proc/.")
  if (*p == '\0') {
    if (procfs_streq(name1, ".") == 0)
      return procfs_get_inode(PROCFS_ROOT_INUM);
    if (procfs_streq(name1, "..") == 0)
      return iget(ROOTDEV, ROOTINO);
    if (procfs_streq(name1, "uptime") == 0)
      return procfs_get_inode(PROCFS_UPTIME_INUM);
    if (procfs_streq(name1, "meminfo") == 0)
      return procfs_get_inode(PROCFS_MEMINFO_INUM);
    if (procfs_streq(name1, "processes") == 0)
      return procfs_get_inode(PROCFS_PROCESSES_INUM);
    if (is_all_digits(name1)) {
      int pid = proc_atoi(name1);
      int idx = proc_find_idx_by_pid(pid);
      if (idx >= 0)
        return procfs_get_inode(PROCFS_PROC_DIR_BASE + idx);
    }
    return 0;
  }

  // Bước 3: Lấy thành phần thứ 3 (cấp 2)
  p = skipelem(p, name2);
  if (p == 0)
    return 0;

  // Nếu vẫn còn thành phần tiếp theo (vượt quá độ sâu 2 cấp của ProcFS)
  if (*p != '\0')
    return 0;

  // Nhánh A: Thành phần cấp 1 là PID
  if (is_all_digits(name1)) {
    int pid = proc_atoi(name1);
    int idx = proc_find_idx_by_pid(pid);
    if (idx < 0)
      return 0;

    if (procfs_streq(name2, ".") == 0)
      return procfs_get_inode(PROCFS_PROC_DIR_BASE + idx);
    if (procfs_streq(name2, "..") == 0)
      return procfs_get_inode(PROCFS_ROOT_INUM);
    if (procfs_streq(name2, "status") == 0)
      return procfs_get_inode(PROCFS_STATUS_BASE + idx);
    if (procfs_streq(name2, "maps") == 0) {
      if (!procfs_proc_alive(idx, pid))
        return 0;
      return procfs_get_inode(PROCFS_MAPS_BASE + idx);
    }
    if (procfs_streq(name2, "nice") == 0) {
      if (!procfs_proc_alive(idx, pid))
        return 0;
      return procfs_get_inode(PROCFS_NICE_BASE + idx);
    }
    return 0;
  }

  // Nhánh B: Thành phần cấp 1 là "." (e.g. /proc/./uptime)
  if (procfs_streq(name1, ".") == 0) {
    if (procfs_streq(name2, ".") == 0)
      return procfs_get_inode(PROCFS_ROOT_INUM);
    if (procfs_streq(name2, "..") == 0)
      return iget(ROOTDEV, ROOTINO);
    if (procfs_streq(name2, "uptime") == 0)
      return procfs_get_inode(PROCFS_UPTIME_INUM);
    if (procfs_streq(name2, "meminfo") == 0)
      return procfs_get_inode(PROCFS_MEMINFO_INUM);
    if (procfs_streq(name2, "processes") == 0)
      return procfs_get_inode(PROCFS_PROCESSES_INUM);
    if (is_all_digits(name2)) {
      int pid = proc_atoi(name2);
      int idx = proc_find_idx_by_pid(pid);
      if (idx >= 0)
        return procfs_get_inode(PROCFS_PROC_DIR_BASE + idx);
    }
    return 0;
  }

  return 0;
}

// Sinh từng dirent cho thư mục gốc /proc
static int
procfs_get_dirent_root(int idx, struct dirent *de)
{
  if (idx < 0)
    return 0;

  memset(de, 0, sizeof(*de));
  if (idx == 0) {
    de->inum = PROCFS_ROOT_INUM;
    safestrcpy(de->name, ".", sizeof(de->name));
    return 1;
  }
  if (idx == 1) {
    de->inum = ROOTINO;
    safestrcpy(de->name, "..", sizeof(de->name));
    return 1;
  }
  if (idx == 2) {
    de->inum = PROCFS_UPTIME_INUM;
    safestrcpy(de->name, "uptime", sizeof(de->name));
    return 1;
  }
  if (idx == 3) {
    de->inum = PROCFS_MEMINFO_INUM;
    safestrcpy(de->name, "meminfo", sizeof(de->name));
    return 1;
  }
  if (idx == 4) {
    de->inum = PROCFS_PROCESSES_INUM;
    safestrcpy(de->name, "processes", sizeof(de->name));
    return 1;
  }

  // Quét mảng proc[] sinh các thư mục số mang tên PID đang hoạt động
  int target = idx - 5;
  int current = 0;
  for (int i = 0; i < NPROC; i++) {
    acquire(&proc[i].lock);
    if (proc[i].state != UNUSED) {
      if (current == target) {
        de->inum = PROCFS_PROC_DIR_BASE + i;
        procfs_itoa(de->name, proc[i].pid);
        release(&proc[i].lock);
        return 1;
      }
      current++;
    }
    release(&proc[i].lock);
  }
  return 0;
}

// Duyệt thư mục ảo /proc
static int
procfs_readdir_root(int user_dst, uint64 dst, uint off, uint n)
{
  struct dirent de;
  uint total = 0;

  while (n > 0) {
    int entry_idx = (off + total) / sizeof(struct dirent);
    int de_off = (off + total) % sizeof(struct dirent);

    if (!procfs_get_dirent_root(entry_idx, &de))
      break;

    uint avail = sizeof(struct dirent) - de_off;
    uint m = (n < avail) ? n : avail;

    if (either_copyout(user_dst, dst + total, (char *)&de + de_off, m) == -1)
      return -1;

    total += m;
    n -= m;
  }

  return total;
}

// Sinh từng dirent cho thư mục tiến trình /proc/<pid>
static int
procfs_get_dirent_pid(int proc_idx, int idx, struct dirent *de)
{
  if (idx < 0)
    return 0;

  memset(de, 0, sizeof(*de));
  if (idx == 0) {
    de->inum = PROCFS_PROC_DIR_BASE + proc_idx;
    safestrcpy(de->name, ".", sizeof(de->name));
    return 1;
  }
  if (idx == 1) {
    de->inum = PROCFS_ROOT_INUM;
    safestrcpy(de->name, "..", sizeof(de->name));
    return 1;
  }
  if (idx == 2) {
    de->inum = PROCFS_STATUS_BASE + proc_idx;
    safestrcpy(de->name, "status", sizeof(de->name));
    return 1;
  }
  if (idx == 3) {
    de->inum = PROCFS_MAPS_BASE + proc_idx;
    safestrcpy(de->name, "maps", sizeof(de->name));
    return 1;
  }
  if (idx == 4) {
    de->inum = PROCFS_NICE_BASE + proc_idx;
    safestrcpy(de->name, "nice", sizeof(de->name));
    return 1;
  }
  return 0;
}

// Duyệt thư mục ảo /proc/<pid>
static int
procfs_readdir_pid(int proc_idx, int user_dst, uint64 dst, uint off, uint n)
{
  if (proc_idx < 0 || proc_idx >= NPROC)
    return -1;

  acquire(&proc[proc_idx].lock);
  if (proc[proc_idx].state == UNUSED) {
    release(&proc[proc_idx].lock);
    return 0;
  }
  release(&proc[proc_idx].lock);

  struct dirent de;
  uint total = 0;

  while (n > 0) {
    int entry_idx = (off + total) / sizeof(struct dirent);
    int de_off = (off + total) % sizeof(struct dirent);

    if (!procfs_get_dirent_pid(proc_idx, entry_idx, &de))
      break;

    uint avail = sizeof(struct dirent) - de_off;
    uint m = (n < avail) ? n : avail;

    if (either_copyout(user_dst, dst + total, (char *)&de + de_off, m) == -1)
      return -1;

    total += m;
    n -= m;
  }

  return total;
}

// Đọc /proc/uptime
static int
procfs_read_uptime(int user_dst, uint64 dst, uint off, uint n)
{
  char buf[96];
  char number[24];
  int len = 0;

  acquire(&tickslock);
  uint cur_ticks = ticks;
  release(&tickslock);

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

  if (off >= len)
    return 0;

  uint m = len - off;
  if (m > n)
    m = n;

  if (either_copyout(user_dst, dst, buf + off, m) == -1)
    return -1;

  return m;
}

// Đọc /proc/meminfo
static int
procfs_read_meminfo(int user_dst, uint64 dst, uint off, uint n)
{
  char buf[128];
  uint64 total_b = PHYSTOP - KERNBASE;
  uint64 free_b = freemem();
  int len = 0;

  // Ghi MemTotal
  char *str1 = "MemTotal: ";
  while (*str1)
    buf[len++] = *str1++;
  len += procfs_itoa(buf + len, total_b);
  buf[len++] = ' ';
  buf[len++] = 'B';
  buf[len++] = '\n';

  // Ghi MemFree
  char *str2 = "MemFree: ";
  while (*str2)
    buf[len++] = *str2++;
  len += procfs_itoa(buf + len, free_b);
  buf[len++] = ' ';
  buf[len++] = 'B';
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

// Đọc /proc/processes (cho công cụ top / monitoring)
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

// Đọc /proc/<pid>/status
static int
procfs_read_status(int idx, int user_dst, uint64 dst, uint off, uint n)
{
  if (idx < 0 || idx >= NPROC)
    return -1;

  acquire(&proc[idx].lock);
  if (proc[idx].state == UNUSED) {
    release(&proc[idx].lock);
    return 0;
  }
  int pid = proc[idx].pid;
  release(&proc[idx].lock);

  char buf[256];
  int len = proc_get_status_str(pid, buf, sizeof(buf));
  if (len < 0)
    return 0;

  if (off >= len)
    return 0;

  uint m = len - off;
  if (m > n)
    m = n;

  if (either_copyout(user_dst, dst, buf + off, m) == -1)
    return -1;

  return m;
}

// Đọc /proc/<pid>/maps
static int
procfs_read_pid_maps(int idx, int user_dst, uint64 dst, uint off, uint n)
{
  if (idx < 0 || idx >= NPROC)
    return -1;

  char *buf = kalloc();
  if (buf == 0)
    return -1;

  acquire(&proc[idx].lock);
  if (proc[idx].state == UNUSED || proc[idx].state == ZOMBIE ||
      proc[idx].pagetable == 0) {
    release(&proc[idx].lock);
    kfree(buf);
    return 0;
  }

  int len = vm_proc_maps_snapshot(proc[idx].pagetable, buf, PGSIZE);
  release(&proc[idx].lock);

  if (off >= len) {
    kfree(buf);
    return 0;
  }

  uint m = len - off;
  if (m > n)
    m = n;

  if (either_copyout(user_dst, dst, buf + off, m) == -1) {
    kfree(buf);
    return -1;
  }

  kfree(buf);
  return m;
}

static int
procfs_read_maps(int idx, int user_dst, uint64 dst, uint off, uint n)
{
  return procfs_read_pid_maps(idx, user_dst, dst, off, n);
}

static int
procfs_is_ws(char c)
{
  return (c == ' ' || c == '\t' || c == '\n' || c == '\r');
}

// Đọc /proc/<pid>/nice
static int
procfs_read_pid_nice(int idx, int user_dst, uint64 dst, uint off, uint n)
{
  if (idx < 0 || idx >= NPROC)
    return -1;

  acquire(&proc[idx].lock);
  if (proc[idx].state == UNUSED || proc[idx].state == ZOMBIE) {
    release(&proc[idx].lock);
    return 0;
  }
  int nice = proc[idx].nice;
  release(&proc[idx].lock);

  char buf[16];
  int len = 0;
  if (nice < 0) {
    buf[len++] = '-';
    len += procfs_itoa(buf + len, (uint64)(-(long)nice));
  } else {
    len += procfs_itoa(buf + len, (uint64)nice);
  }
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

// Ghi /proc/<pid>/nice (chấp nhận giá trị từ -20 đến 19)
static int
procfs_write_pid_nice(int idx, int user_src, uint64 src, uint off, uint n)
{
  char kbuf[32];
  char *p;
  int neg = 0;
  int val = 0;

  if (idx < 0 || idx >= NPROC)
    return -1;
  if (n == 0)
    return off > 0 ? 0 : -1;
  if (n >= sizeof(kbuf))
    return -1;
  if (either_copyin(kbuf, user_src, src, n) == -1)
    return -1;
  kbuf[n] = '\0';

  p = kbuf;
  while (*p && procfs_is_ws(*p))
    p++;

  // Cho phép phần newline kết thúc do lệnh `echo` tách thành 2 lần write()
  if (*p == '\0') {
    if (off == 0)
      return -1;
    acquire(&proc[idx].lock);
    int alive = (proc[idx].state != UNUSED && proc[idx].state != ZOMBIE);
    release(&proc[idx].lock);
    return alive ? (int)n : -1;
  }

  if (*p == '-') {
    neg = 1;
    p++;
  } else if (*p == '+') {
    p++;
  }

  if (*p < '0' || *p > '9')
    return -1;

  while (*p >= '0' && *p <= '9') {
    val = val * 10 + (*p - '0');
    if (val > 100)
      return -1;
    p++;
  }

  while (*p && procfs_is_ws(*p))
    p++;
  if (*p != '\0')
    return -1;

  int new_nice = neg ? -val : val;
  if (new_nice < -20 || new_nice > 19)
    return -1;

  acquire(&proc[idx].lock);
  if (proc[idx].state == UNUSED || proc[idx].state == ZOMBIE) {
    release(&proc[idx].lock);
    return -1;
  }
  proc[idx].nice = new_nice;
  proc[idx].age = 0;
  release(&proc[idx].lock);

  return (int)n;
}

// Hàm điều phối đọc chính của hệ thống tệp ảo ProcFS
int
procfs_read(struct inode *ip, int user_dst, uint64 dst, uint off, uint n)
{
  if (ip->inum == PROCFS_ROOT_INUM) {
    return procfs_readdir_root(user_dst, dst, off, n);
  }
  if (ip->inum == PROCFS_UPTIME_INUM) {
    return procfs_read_uptime(user_dst, dst, off, n);
  }
  if (ip->inum == PROCFS_MEMINFO_INUM) {
    return procfs_read_meminfo(user_dst, dst, off, n);
  }
  if (ip->inum == PROCFS_PROCESSES_INUM) {
    return procfs_read_processes(user_dst, dst, off, n);
  }
  if (ip->inum >= PROCFS_PROC_DIR_BASE &&
      ip->inum < PROCFS_PROC_DIR_BASE + NPROC) {
    int idx = ip->inum - PROCFS_PROC_DIR_BASE;
    return procfs_readdir_pid(idx, user_dst, dst, off, n);
  }
  if (ip->inum >= PROCFS_STATUS_BASE && ip->inum < PROCFS_STATUS_BASE + NPROC) {
    int idx = ip->inum - PROCFS_STATUS_BASE;
    return procfs_read_status(idx, user_dst, dst, off, n);
  }
  if (ip->inum >= PROCFS_MAPS_BASE && ip->inum < PROCFS_MAPS_BASE + NPROC) {
    int idx = ip->inum - PROCFS_MAPS_BASE;
    return procfs_read_maps(idx, user_dst, dst, off, n);
  }
  if (ip->inum >= PROCFS_NICE_BASE && ip->inum < PROCFS_NICE_BASE + NPROC) {
    int idx = ip->inum - PROCFS_NICE_BASE;
    return procfs_read_pid_nice(idx, user_dst, dst, off, n);
  }
  return -1;
}

// Hàm điều phối ghi của hệ thống tệp ảo ProcFS
int
procfs_write(struct inode *ip, int user_src, uint64 src, uint off, uint n)
{
  if (ip->inum >= PROCFS_NICE_BASE && ip->inum < PROCFS_NICE_BASE + NPROC) {
    int idx = ip->inum - PROCFS_NICE_BASE;
    return procfs_write_pid_nice(idx, user_src, src, off, n);
  }
  return -1;
}
