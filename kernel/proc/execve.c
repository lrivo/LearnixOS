#include "learnix/arch/interrupts.h"
#include "learnix/arch/types.h"
#include "learnix/mm/mm_types.h"
#include "learnix/mm/vmm.h"
#include "uapi/learnix/errno.h"
#include <learnix/mm/mm.h>
#include <learnix/mm/kmalloc.h>
#include <learnix/arch/memlayout.h>
#include <learnix/cpu.h>
#include <learnix/lib/elf.h>
#include <learnix/lib/kprintf.h>
#include <learnix/lib/string.h>
#include <learnix/process.h>
#include <learnix/syscall.h>
#include <learnix/lib/limine_module.h>

#define MAX_ARGC 16
#define MAX_ARG_LEN 128

/* Prints mm's VMA list like Linux's /proc/<pid>/maps.
 * The offset/dev/inode columns are omitted until VMAs carry a file. */
static void
mm_print_maps (struct mm_desc *mm, const char *path)
{
  for (struct vm_area *v = mm->vma_head; v; v = v->next)
    {
      char perms[5] = "---p";
      if (v->flags & VMA_READ)
        perms[0] = 'r';
      if (v->flags & VMA_WRITE)
        perms[1] = 'w';
      if (v->flags & VMA_EXEC)
        perms[2] = 'x';

      const char *backing = "[anon]";
      if (v->flags & VMA_STACK)
        backing = "[stack]";
      else if (v->flags & VMA_FILEBACKED)
        backing = path;

      kprintfdbg ("%016lx-%016lx %s %s\n",
                  (unsigned long)v->start, (unsigned long)v->end,
                  perms, backing);
    }
}

/*
 * Arguments:
 * ustack_top -> userspace virtual address of the top of the new stack
 * uargv -> userspace address (in active pagetable) of the argv array
 *
 * Returns:
 * the final userspace stack pointer (argc word), or 0 on failure.
 * Declared in process.h: also used by kmain to boot init.
 */
vaddr_t
copy_args (vaddr_t ustack_top, char **uargv, struct mm_desc *mm) {
    /* ustack_top is one-past-the-end of the mapped stack page, so
     * translate an address INSIDE it (top byte) to get the HHDM alias.
     * va_to_pa keeps the page offset, so sp_hhdm aliases ustack_top - 1
     * and stays in lockstep with sp_user. */
    vaddr_t sp_hhdm = P2V(vmm_va_to_pa(mm->pgtable, ustack_top - 1)) + 1;
    vaddr_t sp_user = ustack_top;
    int argc = 0;

    /* read the argv array's pointers until a NULL one is found
       in order to determine argc. In case uargv is NULL argc remains 0. */
    char *p[MAX_ARGC + 1];
    if (uargv != NULL) {
        for (int i = 0; ;i++) {
            if (i >= MAX_ARGC) return 0;
            if (arch_copy_from_user(&p[i], uargv + i, sizeof(p[i])) < 0)
                return 0;
            if (p[i] == NULL) {
                argc = i;
                break;
            }
        }
    }

    // copy one string at a time on the new stack (in reverse order)
    char buf[MAX_ARG_LEN + 1];
    for (int i = argc - 1; i >= 0; i--) {
        /* copy the argv[i] string from userspace into a kernel buffer.
         * since we don't know his lenght at this time we're forced to
         * use a temporary buffer. */
        int len = arch_strncpy_from_user(buf, p[i], MAX_ARG_LEN);
        if (len < 0) return 0;
        buf[len] = 0;

        // decrement both stack pointer addresses (+1 is for the terminator)
        sp_user -= len + 1;
        sp_hhdm -= len + 1;
        
        /* p[] currently contains the argv pointers relative to the old
         * userspace image. We're overwriting it with the stack address
         * on the new one. */
        p[i] = (char*)sp_user;
        
        /* this copies the argv[i] string on the new userspace stack.
         * must be done via the HHDM address since the old userspace is still
         * the one installed in the page table. */
        memcpy((void*)sp_hhdm, buf, len + 1);
    }
  
    /* align the stack pointer to 16 bytes, per System V ABI, before
     * pushing the argv array and the argc value. */
    sp_user &= ~0xFUL;
    sp_hhdm &= ~0xFUL;

    // push the argv array itself, NULL-terminated
    p[argc] = NULL;
    sp_user -= (argc + 1) * sizeof(char*);
    sp_hhdm -= (argc + 1) * sizeof(char*);
    memcpy((void*)sp_hhdm, p, (argc + 1) * sizeof(char*));
    
    // push the argc value
    sp_user -= sizeof(char*);
    sp_hhdm -= sizeof(char*);
    *((int*)sp_hhdm) = argc;
    
    // return the final stack pointer
    return sp_user;
}

void
sys_execve (struct intr_trap_frame *tf)
{
  ssize_t ret;                                      // return code
  struct mm_desc *mm = NULL, *old = NULL;           // new address space, old address space
  struct process *curr = arch_cpu_get()->proc;      // process that called execve()
  struct elf64_hdr *elf;                            // ELF header
  char path[PATH_MAX];                              // kernel copy of ARG0

  ret = arch_strncpy_from_user(path, (const char*)ARG0(tf), sizeof(path));
  if (ret < 0)
    goto bad;   // this returns -EFAULT
  path[ret] = 0x00;

  // TODO: this will need to pass from an inode, instead of limine module
  struct limine_file *f = limine_module_get(path);
  if (!f) {
    ret = -1;
    goto bad;
  }
  elf = (struct elf64_hdr*)f->address;

  // validate the ELF program
  ret = elf_validate(elf);
  if (ret < 0)
    goto bad;

  // allocate a new address space (page table + empty VMA list)
  mm = mm_alloc();

  // try to load the ELF image into the new address space
  ret = elf_load(elf, mm);
  if (ret < 0)
    goto bad;

  /* user space stack setup
   * copy_args() takes the current top of the user stack (as a virtual address)
   * and then fills the stack page of the new image (mm) with argv and argc.
   */
  vaddr_t ustack_top = (vaddr_t)USR_STACK + PGSIZE;
  vaddr_t ustack_sp = copy_args(ustack_top, (char**)ARG1(tf), mm);
  if (ustack_sp == 0) {
      ret = -EFAULT;
      goto bad;
  }

  // destroy the old address space and swap in the new one
  // NOTE: must be done before calling arch_proc_exec
  mm_free(curr->mm);
  curr->mm = mm;

  /* this function modifies curr->tf in place, when sys_dispatcher
   * returns and eventually calls kernel_exit it will land on this
   * modified trap frame for the new process's image.
   * It also updates the page table root (and TSS on x86_64). */
  arch_proc_exec(curr, elf->e_entry, ustack_sp);

  // unwind the syscall stack frame
  //mm_print_maps(curr->mm, path);
  return;

  /* if the requested ELF file was bad we destroy the
   * new address space and return an error to the caller. */
bad:
  if (mm)
    mm_free (mm);
  RET (tf) = ret;
}
