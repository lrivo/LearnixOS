#include "idt.h"
#include "learnix/arch/interrupts.h"
#include "learnix/arch/types.h"
#include "learnix/scheduler.h"
#include <learnix/cpu.h>
#include <learnix/interrupts.h>
#include <learnix/lib/debug.h>
#include <learnix/lib/kpanic.h>
#include <learnix/lib/kprintf.h>
#include <learnix/lib/string.h>
#include <learnix/syscall.h>

/* Assembly stubs defined in isr_stubs.asm that are registered directly in the
 * IDT and then calls intr_dispatcher after saving registers and pushing the
 * vector number and error code. */
extern uintptr_t isr_stubs_table[];

/* This is the actual Interrupt Descriptor Table that the CPU see. */
static idtr_t idtr;
static idt_entry_t idt[IDT_ENTRIES];

/* This contains function pointers to the actual handlers for intr_dispatcher
 * to call them. */
static intr_handler_t handlers[IDT_ENTRIES] = { NULL };

// Loads the IDT using the lidt x86 instruction.
static inline void
idt_load ()
{
  idtr.size = (sizeof (idt_entry_t) * IDT_ENTRIES) - 1;
  idtr.offset = (uintptr_t)&idt;
  asm volatile ("lidt (%0)" : : "r"(&idtr));
}

/* https://wiki.osdev.org/Interrupt_Descriptor_Table#Structure_on_x86-64 */
static inline void
idt_set_gate (size_t idx, uintptr_t handler, uint16_t selector, uint8_t ist,
              uint8_t type_attributes)
{
  idt[idx].offset_low = handler & 0xFFFF;         // 16 LSB of handler
  idt[idx].offset_mid = (handler >> 16) & 0xFFFF; // bits 16 to 31 of handler
  idt[idx].offset_high
      = (handler >> 32) & 0xFFFFFFFF; // bits 32 to 63 of handler
  idt[idx].selector = selector;
  idt[idx].ist = ist;
  idt[idx].type_attributes = type_attributes;
  idt[idx].reserved = 0;
}

/* every time the LAPIC timer interrupt fires we ask the
 * scheduler what to do. */
static void
handler_timer (struct intr_trap_frame *tf)
{
  sched_tick ();
  arch_interrupts_eoi (0);
}

static void
handler_page_fault (struct intr_trap_frame *tf)
{
  vaddr_t fault;
  uint64_t flags = 0;
  
  // x86_64 puts the faulty virtual address in CR2
  asm volatile ("mov %%cr2,%0" : "=r"(fault));
  
  // translates x86_64 error code into the mm_page_fault()'s one
  if (tf->error & (1ULL << 0))
    flags |= (1ULL << 0);
    
  if (tf->error & (1ULL << 1))  
    flags |= (1ULL << 1);
 
  if (tf->error & (1ULL << 2))
    flags |= (1ULL << 2);

  if (tf->error & (1ULL << 4))
    flags |= (1ULL << 3);
   
  // call mm_page_fault(), the arch-independent implementation 
  extern int mm_page_fault(vaddr_t fault, uint64_t flags);    
  switch (mm_page_fault(fault, flags)) {
    case 0:
        // ring 0 fault
        kpanic ("[ PAGE FAULT ]\nRIP: %lx\nRSP: %lx\nError Code: %lx\nCR2: %p\n", tf->rip, tf->rsp, tf->error, fault);
    case 1:
        // kill the current process
        sys_exit(tf);
        break;
    default:
        break;
  } 
}

void
arch_interrupts_register (size_t vector, void *handler, intr_flags_t flags)
{
  // 0. Input checks
  if (vector > IDT_ENTRIES)
    return;

  // 1. Register the handler in the dispatcher's table
  handlers[vector] = handler;

  // 2. Update the IDT, in case the flags changed
  idt_set_gate (vector, isr_stubs_table[vector], KERN_CODE_SEGMENT, 0,
                INTERRUPT_GATE);
}

void
intr_dispatcher (struct intr_trap_frame *tf)
{
  int vector_num = (int)tf->vector_num;
  if (!handlers[vector_num]) {
    if (tf->cs & 3) {
      struct process *curr = arch_cpu_get()->proc;
      kprintf("[KERN] Received exception %d from userspace\n", vector_num); 
      do_exit(curr);
    }
    else
      kpanic("IDT handler %d is not registered", vector_num);
  } else {
    // handler exists, just call it
    handlers[vector_num](tf);
  }
}

void
idt_init ()
{
  // register the assembly stubs with an empty handler.
  for (int i = 0; i <= 33; i++)
  {
    arch_interrupts_register (i, NULL, INTR_FLAG_DEFAULT);
  }

  // load the actual handlers
  arch_interrupts_register (14, handler_page_fault, INTR_FLAG_DEFAULT);
  arch_interrupts_register (0x20, handler_timer, INTR_FLAG_DEFAULT);

  idt_load ();
}
