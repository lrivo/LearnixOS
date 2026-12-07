#pragma once
#include <sys/types.h>
#include <learnix/sched.h>

int sched_get_stats(pid_t pid, struct sched_stats *stats);
int sched_set_prio(pid_t pid, unsigned int prio);
