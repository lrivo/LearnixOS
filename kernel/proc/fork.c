#include "learnix/mm/mm.h"
#include <learnix/cpu.h>
#include <learnix/lib/string.h>
#include <learnix/scheduler.h>
#include <learnix/syscall.h>

void
sys_fork(struct intr_trap_frame *tf)
{
  struct process *parent = arch_cpu_get()->proc;
  struct process *child = proc_create();
  if (child == NULL) {
    RET(tf) = -EAGAIN;
    return;
  }
  child->parent = parent;

  // duplicate the parent's virtual address space
  mm_copy(parent->mm, child->mm);

  // copy parent's file descriptor table
  for (int i = 0; i < NFDS; i++) {
    if (!parent->fds[i]) continue;
    child->fds[i] = parent->fds[i];
    child->fds[i]->refcount++;
  }

  /* initialize child->tf, the memcpy below will overwrite the
     trapframe this function sets up */
  arch_proc_init(child, 0, 0);

  // copy parent's trapframe into child's
  memcpy(child->tf, parent->tf, sizeof (struct intr_trap_frame));

  // insert child in the runqueue
  sched_enqueue(child);

  /* set the returns values: 0 for the child and child->pid
   * for the parent. */
  RET(tf) = child->pid;
  RET(child->tf) = 0;
}
