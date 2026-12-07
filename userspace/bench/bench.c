#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sched.h>
#include <sys/wait.h>
#include <pmm.h>

#define DEFAULT_N 20
#define MAX_N 60
#define REFRESH_TICKS 1000

#define COL_FMT "%-6d%-11lu%-10lu%-14lu%-14lu%-18lu%-14lu%-12lu\n"
#define MAX_PID 63
#define MAX_PRIO 1000000
#define LIVE_FMT "%3lu.%lu%%    %-10lu%-14lu%-14lu%-18lu%-14lu%-12lu\n"

static volatile unsigned sink;

static void
burn_cpu(void) {
  for (int i = 0; i < 2000000; i++)
    sink += i * 31;
  for (int i = 0; i < 2000000; i++)
    sink += i * 17;
  for (int i = 0; i < 2000000; i++)
    sink += i * 17;
}

static void
print_row(pid_t pid, const struct sched_stats *s, unsigned long now_tick) {
  unsigned long turnaround = now_tick > s->creation_tick
                                 ? now_tick - s->creation_tick
                                 : 0;
  unsigned long response =
      (s->first_sched_tick > s->creation_tick)
          ? s->first_sched_tick - s->creation_tick
          : 0;

  printf(COL_FMT, pid, turnaround, response, s->ticks_running,
         s->creation_tick, s->first_sched_tick, s->tot_rescheds,
         s->tot_wakeups);
}

static void
print_header(void) {
  printf("%-6s%-11s%-10s%-14s%-14s%-18s%-14s%-12s\n", "PID", "TURNAROUND", "RESPONSE",
         "RUNNING_TICKS", "CREATION_TICK", "FIRST_SCHED_TICK", "TOT_RESCHEDS", "TOT_WAKEUPS");
}

static void
print_live_row(pid_t pid, int prio, const struct sched_stats *s, unsigned long share) {
  unsigned long response =
      (s->first_sched_tick > s->creation_tick)
          ? s->first_sched_tick - s->creation_tick
          : 0;

  printf("%-6d", pid);
  if (prio > 0)
    printf("%-8d", prio);
  else
    printf("%-8s", "-");
  printf(LIVE_FMT, share / 10, share % 10, response, s->ticks_running, s->creation_tick,
         s->first_sched_tick, s->tot_rescheds, s->tot_wakeups);
}

static void
print_live_header(void) {
  printf("%-6s%-8s%-10s%-10s%-14s%-14s%-18s%-14s%-12s\n", "PID", "PRIO", "CPU%", "RESPONSE", "RUNNING_TICKS",
         "CREATION_TICK", "FIRST_SCHED_TICK", "TOT_RESCHEDS", "TOT_WAKEUPS");
}

struct boost {
  int pid;
  int prio;
};

static const char *
parse_uint(const char *s, char end, int max, int *out) {
  int v = 0;

  if (*s == end)
    return NULL;
  for (; *s != end; s++) {
    if (*s < '0' || *s > '9')
      return NULL;
    v = v * 10 + (*s - '0');
    if (v > max)
      return NULL;
  }
  *out = v;
  return s;
}

static int
usage(void) {
  printf("usage: bench [-n <1-%d>] [--interactive [-p <pid>:<prio>]...]\n", MAX_N);
  return 1;
}

static int
run_oneshot(int n) {
  printf("=== Scheduler Benchmark: forking %d children ===\n", n);
  print_header();

  pmm_stats_start();

  for (int i = 0; i < n; i++) {
    pid_t pid = fork();
    if (pid == 0) {
      burn_cpu();
      burn_cpu();
      burn_cpu();
      burn_cpu();
      struct sched_stats s;
      long now = sched_get_stats(0, &s);
      if (now >= 0) {
        print_row(getpid(), &s, (unsigned long)now);
      } else
        printf("sched_get_stats failed\n");
      exit(0);
    }

    /* boost PID 5 so its larger CPU share is visible
       (lottery scheduler only: RR returns -ENOTSUP) */
    if (pid == 5) {
      long r = sched_set_prio(pid, 500);
      printf("sched_set_prio(5, 500) -> %ld\n", r);
    }
    if (pid == 10) {
        long r = sched_set_prio(pid, 1);
        printf("sched_set_prio(10, 1) -> %ld\n", r);
    }
  }

  for (int i = 0; i < n; i++) {
    wait(NULL);
  }

  struct pmm_stats st;
  if (pmm_stats_get(&st) == 0) {
    printf("\n%-8s%-10s%-10s%-10s%-10s%-10s\n", "OP", "COUNT", "MIN", "MEAN", "MEDIAN", "MAX");
    printf("%-8s%-10lu%-10lu%-10lu%-10lu%-10lu\n", "alloc", st.alloc.count,
           st.alloc.min, st.alloc.mean, st.alloc.median, st.alloc.max);
    printf("%-8s%-10lu%-10lu%-10lu%-10lu%-10lu\n", "unref", st.unref.count,
           st.unref.min, st.unref.mean, st.unref.median, st.unref.max);
  } else {
    printf("pmm_stats_get failed\n");
  }

  return 0;
}

static int
run_interactive(int n, const struct boost *boosts, int nboosts) {
  pid_t parent = getpid();
  pid_t pids[MAX_N];
  int prios[MAX_N] = { 0 };
  unsigned long prev_running[MAX_N] = { 0 };
  struct sched_stats self, s;
  long prev_now = sched_get_stats(0, &self);

  for (int i = 0; i < n; i++) {
    pid_t pid = fork();
    if (pid == 0) {
      while (1) {
        burn_cpu();
        if (getppid() != parent)
          exit(0);
      }
    }
    pids[i] = pid;
  }

  for (int b = 0; b < nboosts; b++) {
    long r = sched_set_prio(boosts[b].pid, boosts[b].prio);
    if (r < 0) {
      printf("sched_set_prio(%d, %d) failed: %ld\n", boosts[b].pid, boosts[b].prio, r);
      return 1;
    }
    for (int i = 0; i < n; i++) {
      if (pids[i] == boosts[b].pid)
        prios[i] = boosts[b].prio;
    }
  }

  for (;;) {
    long now;
    while ((now = sched_get_stats(0, &self)) < prev_now + REFRESH_TICKS)
      yield();
    unsigned long window = (unsigned long)(now - prev_now);

    write(stdout, "\02", 1);
    printf("=== bench --interactive: %d procs, tick %ld, CPU%% over last %lu ticks (Ctrl+C to quit) ===\n",
           n, now, window);
    print_live_header();
    for (int i = 0; i < n; i++) {
      if (pids[i] > 0 && sched_get_stats(pids[i], &s) >= 0) {
        unsigned long share = (s.ticks_running - prev_running[i]) * 1000 / window;
        prev_running[i] = s.ticks_running;
        print_live_row(pids[i], prios[i], &s, share);
      }
    }
    prev_now = now;
  }

  return 0;
}

int
main(int argc, char **argv) {
  int n = DEFAULT_N;
  int interactive = 0;
  struct boost boosts[MAX_N];
  int nboosts = 0;

  for (int i = 1; i < argc; i++) {
    if (strcmp(argv[i], "--interactive") == 0) {
      interactive = 1;
    } else if (strcmp(argv[i], "-n") == 0) {
      if (i + 1 >= argc || !parse_uint(argv[++i], '\0', MAX_N, &n))
        return usage();
    } else if (strcmp(argv[i], "-p") == 0) {
      const char *colon;
      if (i + 1 >= argc || nboosts == MAX_N)
        return usage();
      colon = parse_uint(argv[++i], ';', MAX_PID, &boosts[nboosts].pid);
      if (!colon || !parse_uint(colon + 1, '\0', MAX_PRIO, &boosts[nboosts].prio))
        return usage();
      nboosts++;
    } else {
      return usage();
    }
  }

  if (n < 1 || n > MAX_N || (nboosts > 0 && !interactive))
    return usage();

  return interactive ? run_interactive(n, boosts, nboosts) : run_oneshot(n);
}
