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
#include <learnix/lib/limine_module.h>

#define MAX_ARGC 16
#define MAX_ARG_LEN 128
#define ALIGN16(v) ((v) &= ~0xFUL)

/*
 * Arguments:
 * ustack_top -> userspace virtual address of the top of the new stack (first non mapped)
 * uargv -> userspace address (in active pagetable) of the argv array
 *
 * Returns:
 * the final userspace stack pointer (argc word), or 0 on failure.
 *
 * The new stack is only writable through its HHDM alias (the active page
 * table is still the old image's), but every address stored into the argv
 * array must be in the new userspace stack. 
 * sp_hhdm for the writes, sp_user for the values userspace will see.
 *
 * On failure returns the negative errno (sp_out is untouched).
 * On success returns 0 and stores the final stack pointer in *sp_out.
 */
static int
copy_args (vaddr_t ustack_top, char **uargv, struct mm_desc *mm, vaddr_t *sp_out) {
    int argc = 0;
    vaddr_t sp_user = ustack_top;

    /* sp_hddm is the HHDM address corresponding to ustack_top. The -1 is
     * because ustack_top is not actually mapped in mm->pgtable. */
    vaddr_t sp_hhdm = P2V(vmm_va_to_pa(mm->pgtable, ustack_top - 1)) + 1;

    /* read the argv array's pointers until a NULL one is found
       while saving the pointers into p[].
       In case uargv is NULL we need argc to remain 0 otherwise
       the _start routine in the libc will segfault. */
    char *p[MAX_ARGC + 1];
    if (uargv != NULL) {
        int i;
        for (i = 0; ;i++) {
            if (i >= MAX_ARGC)
                return -E2BIG;
            if (arch_copy_from_user(&p[i], uargv + i, sizeof(p[i])) < 0)
                return -EFAULT;
            if (p[i] == NULL)
                break;
        }
        argc = i;
    }

    // copy one string at a time on the new stack (in reverse order)
    char buf[MAX_ARG_LEN + 1];
    for (int i = argc - 1; i >= 0; i--) {
        /* copy the argv[i] string from userspace into a kernel buffer.
         * since we don't know his lenght at this time we're forced to
         * use a temporary buffer. */
        int len = arch_strncpy_from_user(buf, p[i], MAX_ARG_LEN);
        if (len < 0)
            return -EFAULT;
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
    ALIGN16(sp_user);
    ALIGN16(sp_hhdm);

    // push the argv array itself, NULL-terminated
    p[argc] = NULL;
    sp_user -= (argc + 1) * sizeof(char*);
    sp_hhdm -= (argc + 1) * sizeof(char*);
    memcpy((void*)sp_hhdm, p, (argc + 1) * sizeof(char*));

    // push the argc value
    sp_user -= sizeof(char*);
    sp_hhdm -= sizeof(char*);
    *((int*)sp_hhdm) = argc;

    // hand the final stack pointer to the caller
    *sp_out = sp_user;
    return 0;
}

/*
 * The core of execve: loads the program at path into a fresh address
 * space and installs it as p->mm, leaving the trap frame update to
 * the caller (arch_proc_init for a new process, arch_proc_exec for
 * a live one).
 *
 * uargv points to a NULL-terminated array of userspace string
 * pointers (may be NULL). It is read through the *current* page
 * table, so it must belong to p's address space.
 *
 * Returns 0 on success, storing the entry stack pointer in *sp_out
 * and the ELF entry point in *entry_out; returns the negative errno
 * on failure (with the old image untouched).
 */
int
do_exec (struct process *p, const char *path, char **uargv,
         vaddr_t *sp_out, vaddr_t *entry_out)
{
  struct mm_desc *mm = NULL;
  struct elf64_hdr *elf;
  int err = -ENOENT;

  // TODO: this will need to pass from an inode, instead of limine module
  struct limine_file *f = limine_module_get(path);
  if (!f)
    goto bad;
  elf = (struct elf64_hdr*)f->address;

  // validate the ELF program
  err = -ENOEXEC;
  if (elf_validate(elf) < 0)
    goto bad;

  // allocate a new address space (page table + empty VMA list)
  mm = mm_alloc();
  if (!mm) {
    err = -ENOMEM;
    goto bad;
  }

  // try to load the ELF image into the new address space
  err = -ENOMEM;
  if (elf_load(elf, mm) < 0)
    goto bad;

  /* user space stack setup
   * copy_args() takes the current top of the user stack (as a virtual address)
   * and then fills the stack page of the new image (mm) with argv and argc.
   */
  err = copy_args((vaddr_t)USR_STACK + PGSIZE, uargv, mm, sp_out);
  if (err)
    goto bad;

  // destroy the old address space and swap in the new one
  // NOTE: must be done before calling arch_proc_exec
  mm_free(p->mm);
  p->mm = mm;

  // hand the entry state to the caller
  *entry_out = elf->e_entry;
  return 0;

bad:
  if (mm)
    mm_free (mm);
  return err;
}

