#include <stdio.h>
#include <unistd.h>
#include <string.h>
#include <sys/syscall.h>
#include <sys/wait.h>

#define MAX_ARGS 16
#define BUF_SIZE 512

static int
is_sep(char c)
{
  return c == ' ' || c == '\t' || c == '\n';
}

int
parse_args(char *buf, char **argv)
{
  int argc = 0;

  while (*buf && argc < MAX_ARGS - 1)
  {
    // skip any separators before the first argument
    while (*buf && is_sep(*buf))
      buf++;
    if (!*buf)
      break;
    
    // found the first char of an argument, argc is post-incremented
    argv[argc++] = buf;

    // advance untill buf finishes or we find a separator
    while (*buf && !is_sep(*buf))
      buf++;

    // replace the separator with a string terminator
    if (*buf)
      *buf++ = '\0';
  }
  
  // last argv entry must be NULL for the kernel to know it's finished
  argv[argc] = NULL;
  return argc;
}

int
check_builtin(char **argv)
{
  if (strcmp(argv[0], "clear") == 0) {
    write(stdout, "\02", 1);
    return 1;
  }
  return 0;
}

int
execute(char **argv)
{
  char cmd[64] = "/boot/";

  if (strlen(argv[0]) >= sizeof(cmd) - 6) {
    printf("command too long: %s\n", argv[0]);
    return -1;
  }
  strcpy(cmd + 6, argv[0]);

  // execute it as a child process
  int pid = fork();
  if (pid != 0)
  {
    // set child as the foreground process
    set_fg_proc(pid);
    // wait for child to finish
    waitpid(pid, NULL, 0);
  }
  else
  {
    set_fg_proc(getpid());
    if (execve(cmd, (const char **)argv, NULL) < 0) {
      printf("not found: %s\n", argv[0]);
      exit(1);
    }
  }
  return 0;
}

int main(int argc, char **argv)
{
  char buf[BUF_SIZE];
  char *args[MAX_ARGS];
  ssize_t n;
  int pid = getpid();

  set_fg_proc(pid);

  while (1)
  {
    // write prompt to stdout
    printf("$ ");

    // read user input
    n = read(0, buf, BUF_SIZE - 1);

    // try executing the input
    if (n > 0)
    {
      buf[n] = '\0';

      // first, split and record buf arguments into args
      if (parse_args(buf, args) == 0)
        continue;
      
      /* check if args[0] is a built-in command, if so execute it,
       * otherwhise it's an executable program (fork + execve). */
      if (!check_builtin(args))
        execute(args);

      /* here the child either finishes execution, gets
       * interrupted (CTR+C) or execve failed. */
      set_fg_proc(pid);
    }
  }

  return 0;
}
