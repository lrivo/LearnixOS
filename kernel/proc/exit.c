#include <learnix/cpu.h>
#include <learnix/fs.h>
#include <learnix/syscall.h>
#include <learnix/scheduler.h>
#include <learnix/process.h>
#include <learnix/lib/kpanic.h>

void
do_exit (struct process *p) {
  kassert_msg(p, "do_exit: p is NULL");
  kassert_msg(p->parent, "do_exit: p has no parent");

  // If p is WAITING we must unlink him from whatever
  // wait_queue he's in
  if (p->state == WAITING && p->wq) {
    for (struct wait_queue **w = p->wq; *w; w = &(*w)->next)
      if ((*w)->proc == p) { *w = (*w)->next; break; }
    p->wq = NULL;
  }

  // Close any opened file descriptors. 
  for (int i = 0; i < NFDS; i++) {
    if (!p->fds[i]) continue;
    file_close(p->fds[i]);
  }
  
  // TODO: the PCB should be refactored to record childrens
  // with a linked list instead of us looping here
  //
  // Reparent p's childrens to init (PID 1)
  for (pid_t i = 2; i < PROCS_LEN; i++) {
    struct process *child = proc_by_pid(i);
    if (child && child->parent == p) {
      child->parent = proc_by_pid(1);
      wake_up(&child->parent->child_wq);
    }
  }

  // Remove ourselves from the runqueue if we're either
  // READY or RUNNING
  if (p->state != WAITING)
    sched_dequeue(p);

  // We become a ZOMBIE process and we try to wakeup
  // our parent process if he's waiting
  p->state = ZOMBIE;
  wake_up(&p->parent->child_wq);

  // Finally, request a reschedule
  arch_cpu_get()->proc_need_resched = true;
}
