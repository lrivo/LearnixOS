#include "learnix/scheduler.h"
#include <learnix/arch/memlayout.h>
#include <learnix/lib/string.h>
#include <learnix/mm/kmalloc.h>
#include <learnix/mm/mm.h>
#include <learnix/mm/pmm.h>
#include <learnix/mm/vmm.h>
#include <learnix/process.h>

// pid 0 is the fallback process (that is run when no other process exist)
static struct process *procs[PROCS_LEN] = { 0 };

/* returns the first free PID. */
static inline pid_t get_next_pid()
{
  for (pid_t i = 1; i < PROCS_LEN; i++)
    if (procs[i] == NULL) return i;

  return -1;
}

void
proc_init (void)
{
  /* This idle process will just keep spinning in kernel mode,
     and it will be run if no other runnable process exists */
  struct process *idle = kzalloc (sizeof (struct process));
  procs[0] = idle;

  /* The idle process has no user address space, so we don't
   * allocate his mm_desc with mm_alloc(). It will only use
   * the mm->pgtable field. */
  idle->mm = kzalloc (sizeof (struct mm_desc));
  idle->mm->pgtable = vmm_get_kern_pgtable ();
  idle->kstack = P2V(pmm_alloc (PMM_NONE));
  idle->pid = 0;
  idle->state = RUNNING;
}

struct process *
proc_by_pid (pid_t pid)
{
  return pid < PROCS_LEN ? procs[pid] : NULL;
}

struct process *
proc_create (void)
{
  // make sure we haven't run out of PIDs before doing anything
  pid_t pid = get_next_pid();
  if ((int)pid == -1)
    return NULL;

  struct process *p = kzalloc (sizeof (struct process));

  // give the process a pid
  p->pid = pid;
  p->state = READY;

  // give the process a fresh kernel stack
  p->kstack = P2V (pmm_alloc (PMM_ZERO));

  /* All process must inherit the kernel's page
   * table, otherwise we would have to switch it
   * at every interrupt/exception/syscall.
   * We memcpy the kernel's page table root in
   * another physical page.
   * BUG: if the kernel where to add a new PML4
   * mapping (x86_64) processes created before it
   * won't see it. */
  p->mm = mm_alloc ();

  // record the creation tick
  p->sched_stats.creation_tick = ticks;

  procs[p->pid] = p;

  return p;
}

// NOTE: the caller has already removed p from the runqueue
void
proc_destroy(struct process *p)
{
  // free his address space (VMAs, page table, descriptor)
  mm_free (p->mm);

  /* Free his kernel stack. This can't be done by sys_exit() because
     it is executing on p->kstack herself. */
  pmm_unref_pg(V2P(p->kstack));

  // release his pid
  procs[p->pid] = NULL;

  // finally, free his PCB
  kfree(p);
}
