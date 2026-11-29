/*
 * Copyright (C) 2026 pdnguyen of HCMC University of Technology VNU-HCM
 *
 * demacOprx release
 * Source Code License Grant: The authors hereby grant to Licensee
 * personal permission to use and modify the Licensed Source Code
 * for the sole purpose of studying while attending the course CO2018.
 *
 * System Library
 * Memory Module Library libmem.c
 */

// #ifdef MM_PAGING

#include "string.h"
#include "mm64.h"
#include "syscall.h"
#include "libmem.h"
#include "dma.h"
#include <stdlib.h>
#include <stdio.h>
#include <unistd.h>
#include <pthread.h>

static pthread_mutex_t mmvm_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t kmm_lock = PTHREAD_MUTEX_INITIALIZER;

/*enlist_vm_freerg_list - add new rg to freerg_list
 *@mm: memory region
 *@rg_elmt: new region
 *
 */
int enlist_vm_freerg_list(struct mm_struct *mm, struct vm_rg_struct *rg_elmt)
{
  struct vm_rg_struct *rg_node = mm->mmap->vm_freerg_list;

  if (rg_elmt->rg_start >= rg_elmt->rg_end)
    return -1;

  if (rg_node != NULL)
    rg_elmt->rg_next = rg_node;

  /* Enlist the new region */
  mm->mmap->vm_freerg_list = rg_elmt;

  return 0;
}

/*get_symrg_byid - get mem region by region ID
 *@mm: memory region
 *@rgid: region ID act as symbol index of variable
 *
 */
struct vm_rg_struct *get_symrg_byid(struct mm_struct *mm, int rgid)
{
  if (rgid < 0 || rgid >= PAGING_MAX_SYMTBL_SZ)
    return NULL;

  return &mm->symrgtbl[rgid];
}

#ifdef MM64
static int ensure_region_mapped(struct pcb_t *caller, addr_t start, addr_t end)
{
  if (caller == NULL || caller->mm == NULL || end <= start)
    return -1;

  addr_t first_pgn = start >> PAGING64_ADDR_PT_SHIFT;
  addr_t last_pgn = (end - 1) >> PAGING64_ADDR_PT_SHIFT;

  for (addr_t pgn = first_pgn; pgn <= last_pgn; pgn++)
  {
    addr_t pte = pte_get_entry(caller->mm, pgn, caller);
    if (!PAGING_PAGE_PRESENT(pte) && !(pte & PAGING_PTE_SWAPPED_MASK))
    {
      addr_t page_addr = pgn << PAGING64_ADDR_PT_SHIFT;
      if (vm_map_ram(caller, page_addr, page_addr + PAGING64_PAGESZ, page_addr, 1, NULL) == (addr_t)-1)
        return -1;
    }
  }

  return 0;
}
#endif

/*__alloc - allocate a region memory
 *@caller: caller
 *@vmaid: ID vm area to alloc memory region
 *@rgid: memory region ID (used to identify variable in symbole table)
 *@size: allocated size
 *@alloc_addr: address of allocated memory region
 *
 */
int __alloc(struct pcb_t *caller, int vmaid, int rgid, addr_t size, addr_t *alloc_addr)
{
  /*Allocate at the toproof */
  pthread_mutex_lock(&mmvm_lock);
  if (caller == NULL || caller->mm == NULL || rgid < 0 || rgid >= PAGING_MAX_SYMTBL_SZ || alloc_addr == NULL)
  {
    pthread_mutex_unlock(&mmvm_lock);
    return -1;
  }

  struct vm_rg_struct rgnode;
  struct vm_area_struct *cur_vma = get_vma_by_num(caller->mm, vmaid);
  if (cur_vma == NULL)
  {
    pthread_mutex_unlock(&mmvm_lock);
    return -1;
  }

  if (get_free_vmrg_area(caller, vmaid, size, &rgnode) == 0)
  {
#ifdef MM64
    if (ensure_region_mapped(caller, rgnode.rg_start, rgnode.rg_end) != 0)
    {
      struct vm_rg_struct *restore_rg = malloc(sizeof(struct vm_rg_struct));
      if (restore_rg != NULL)
      {
        restore_rg->vmaid = vmaid;
        restore_rg->rg_start = rgnode.rg_start;
        restore_rg->rg_end = rgnode.rg_end;
        restore_rg->rg_next = NULL;
        enlist_vm_freerg_list(caller->mm, restore_rg);
      }
      pthread_mutex_unlock(&mmvm_lock);
      return -1;
    }
#endif
    caller->mm->symrgtbl[rgid].rg_start = rgnode.rg_start;
    caller->mm->symrgtbl[rgid].rg_end = rgnode.rg_end;
    caller->mm->symrgtbl[rgid].mode_bit = 1;

    *alloc_addr = rgnode.rg_start;

    pthread_mutex_unlock(&mmvm_lock);
    return 0;
  }

  /* TODO get_free_vmrg_area FAILED handle the region management (Fig.6)*/

  /*Attempt to increate limit to get space */
  addr_t old_sbrk = cur_vma->sbrk;

  /* TODO INCREASE THE LIMIT
   * SYSCALL 1 sys_memmap
   */
  struct sc_regs regs;
  regs.a1 = SYSMEM_INC_OP;
  regs.a2 = vmaid;
#ifdef MM64
  regs.a3 = size;
#else
  regs.a3 = PAGING_PAGE_ALIGNSZ(size);
#endif
  if (_syscall(caller->krnl, caller->pid, 17, &regs) != 0) /* SYSCALL 17 sys_memmap */
  {
    pthread_mutex_unlock(&mmvm_lock);
    return -1;
  }

  /*Successful increase limit */
  caller->mm->symrgtbl[rgid].rg_start = old_sbrk;
  caller->mm->symrgtbl[rgid].rg_end = old_sbrk + size;
  caller->mm->symrgtbl[rgid].mode_bit = 1;

  *alloc_addr = old_sbrk;

  pthread_mutex_unlock(&mmvm_lock);
  return 0;

}

/*__free - remove a region memory
 *@caller: caller
 *@vmaid: ID vm area to alloc memory region
 *@rgid: memory region ID (used to identify variable in symbole table)
 *@size: allocated size
 *
 */
int __free(struct pcb_t *caller, int vmaid, int rgid)
{
  pthread_mutex_lock(&mmvm_lock);

  if (rgid < 0 || rgid >= PAGING_MAX_SYMTBL_SZ)
  {
    pthread_mutex_unlock(&mmvm_lock);
    return -1;
  }

  /* TODO: Manage the collect freed region to freerg_list */
  struct vm_rg_struct *rgnode = get_symrg_byid(caller->mm, rgid);

  if (rgnode->rg_start == 0 && rgnode->rg_end == 0)
  {
    pthread_mutex_unlock(&mmvm_lock);
    return -1;
  }
  struct vm_rg_struct *freerg_node = malloc(sizeof(struct vm_rg_struct));
  freerg_node->rg_start = rgnode->rg_start;
  freerg_node->rg_end = rgnode->rg_end;
  freerg_node->rg_next = NULL;

#ifdef MM64
  addr_t first_pgn = rgnode->rg_start >> PAGING64_ADDR_PT_SHIFT;
  addr_t last_pgn = (rgnode->rg_end > 0) ? ((rgnode->rg_end - 1) >> PAGING64_ADDR_PT_SHIFT) : 0;
  for (addr_t pgn = first_pgn; pgn <= last_pgn; pgn++)
  {
    addr_t page_start = pgn << PAGING64_ADDR_PT_SHIFT;
    addr_t page_end = page_start + PAGING64_PAGESZ;
    int shared = 0;
    for (int other = 0; other < PAGING_MAX_SYMTBL_SZ; other++)
    {
      struct vm_rg_struct *other_rg = &caller->mm->symrgtbl[other];
      if (other != rgid && other_rg->rg_start < other_rg->rg_end &&
          OVERLAP(page_start, page_end, other_rg->rg_start, other_rg->rg_end))
      {
        shared = 1;
        break;
      }
    }
    if (!shared)
    {
      if (caller->krnl != NULL && caller->krnl->running_list != NULL)
      {
        struct sc_regs regs;
        regs.a1 = SYSMEM_FREE_OP;
        regs.a2 = page_start;
        regs.a3 = page_end;
        _syscall(caller->krnl, caller->pid, 17, &regs);
      }
      else
      {
        vunmap_page_range(caller, page_start, page_end);
      }
    }
  }
#endif

  rgnode->rg_start = rgnode->rg_end = 0;
  rgnode->rg_next = NULL;

  /*enlist the obsoleted memory region */
  enlist_vm_freerg_list(caller->mm, freerg_node);

  pthread_mutex_unlock(&mmvm_lock);
  return 0;
}

/*liballoc - PAGING-based allocate a region memory
 *@proc:  Process executing the instruction
 *@size: allocated size
 *@reg_index: memory region ID (used to identify variable in symbole table)
 */
int liballoc(struct pcb_t *proc, addr_t size, uint32_t reg_index)
{
  addr_t  addr;
  int val = __alloc(proc, 0, reg_index, size, &addr);
  if (val == -1)
  {
    return -1;
  }
#ifdef IODUMP
  /* TODO dump IO content (if needed) */
#ifdef PAGETBL_DUMP
  print_pgtbl(proc, 0, -1); // print max TBL
#endif
#endif

  /* By default using vmaid = 0 */
  return val;
}

/*libfree - PAGING-based free a region memory
 *@proc: Process executing the instruction
 *@size: allocated size
 *@reg_index: memory region ID (used to identify variable in symbole table)
 */

int libfree(struct pcb_t *proc, uint32_t reg_index)
{
  int val = __free(proc, 0, reg_index);
  if (val == -1)
  {
    return -1;
  }
printf("%s:%d\n",__func__,__LINE__);
#ifdef IODUMP
  /* TODO dump IO content (if needed) */
#ifdef PAGETBL_DUMP
  print_pgtbl(proc, 0, -1); // print max TBL
#endif
#endif
  return 0;//val;
}

/*pg_getpage - get the page in ram
 *@mm: memory region
 *@pagenum: PGN
 *@framenum: return FPN
 *@caller: caller
 *
 */
int pg_getpage(struct mm_struct *mm, int pgn, int *fpn, struct pcb_t *caller)
{

  uint64_t pte = pte_get_entry(caller->mm, pgn, caller);

  if (!PAGING_PAGE_PRESENT(pte))
  { /* Page is not online, make it actively living */
#ifdef MM64
    if (!(pte & PAGING_PTE_SWAPPED_MASK))
      return -1;
    if (handle_page_fault(caller, (addr_t)pgn) != 0)
      return -1;
    pte = pte_get_entry(caller->mm, pgn, caller);
#else
    addr_t vicpgn;
    addr_t vicpte;
    addr_t vicfpn, swpfpn;
    struct sc_regs regs;

    /* TODO Initialize the target frame storing our variable */
//  addr_t tgtfpn 
    addr_t tgtfpn = PAGING_SWP(pte);

    /* TODO: Play with your paging theory here */
    /* Find victim page */
    if (find_victim_page(caller->mm, &vicpgn) == -1)
    {
      return -1;
    }

    /* Get free frame in MEMSWP */
    if (MEMPHY_get_freefp(caller->krnl->active_mswp, &swpfpn) == -1)
    {
      return -1;
    }

    /* TODO: Implement swap frame from MEMRAM to MEMSWP and vice versa*/
    vicpte = pte_get_entry(caller->mm, vicpgn, caller);
    vicfpn = PAGING_FPN(vicpte);

    /* TODO copy victim frame to swap 
     * SWP(vicfpn <--> swpfpn)
     * SYSCALL 1 sys_memmap
     */
    regs.a1 = SYSMEM_SWP_OP;
    regs.a2 = vicfpn;
    regs.a3 = swpfpn;
    _syscall(caller->krnl, caller->pid, 17, &regs);

    __swap_cp_page(caller->krnl->active_mswp, tgtfpn, caller->krnl->mram, vicfpn);
    MEMPHY_put_freefp(caller->krnl->active_mswp, tgtfpn);

    /* Update page table */
    //pte_set_swap(...);
    pte_set_swap(caller, vicpgn, 0, swpfpn);

    /* Update its online status of the target page */
    //pte_set_fpn(...);
    pte_set_fpn(caller->mm, pgn, vicfpn, caller);

    enlist_pgn_node(&caller->mm->fifo_pgn, pgn);
#endif
  }

  *fpn = PAGING_FPN(pte_get_entry(caller->mm,pgn, caller));

  return 0;
}

/*pg_getval - read value at given offset
 *@mm: memory region
 *@addr: virtual address to acess
 *@value: value
 *
 */
int pg_getval(struct mm_struct *mm, addr_t addr, BYTE *data, struct pcb_t *caller)
{
#ifdef MM64
  addr_t phyaddr = translate_address(caller, addr);
  if (phyaddr == (addr_t)-1)
    return -1;
#else
  int pgn = PAGING_PGN(addr);
  int off = PAGING_OFFST(addr);
  int fpn;

  if (pg_getpage(mm, pgn, &fpn, caller) != 0)
    return -1; /* invalid page access */

  addr_t phyaddr = (fpn << PAGING_ADDR_FPN_LOBIT) + off;
#endif

  /* TODO 
   *  MEMPHY_read(caller->krnl->mram, phyaddr, data);
   *  MEMPHY READ 
   *  SYSCALL 17 sys_memmap with SYSMEM_IO_READ
   */
  struct sc_regs regs;
  regs.a1 = SYSMEM_IO_READ;
  regs.a2 = phyaddr;
  regs.a3 = 0;
  if (_syscall(caller->krnl, caller->pid, 17, &regs) != 0)
    return -1;

  *data = (BYTE)regs.a3;

  return 0;
}

/*pg_setval - write value to given offset
 *@mm: memory region
 *@addr: virtual address to acess
 *@value: value
 *
 */
int pg_setval(struct mm_struct *mm, addr_t addr, BYTE value, struct pcb_t *caller)
{
#ifdef MM64
  addr_t phyaddr = translate_address(caller, addr);
  if (phyaddr == (addr_t)-1)
    return -1;
#else
  int pgn = PAGING_PGN(addr);
  int off = PAGING_OFFST(addr);
  int fpn;

  /* Get the page to MEMRAM, swap from MEMSWAP if needed */
  if (pg_getpage(mm, pgn, &fpn, caller) != 0)
    return -1; /* invalid page access */

  addr_t phyaddr = (fpn << PAGING_ADDR_FPN_LOBIT) + off;
#endif

  /* TODO 
   *  MEMPHY_write(caller->krnl->mram, phyaddr, value);
   *  MEMPHY WRITE with SYSMEM_IO_WRITE 
   * SYSCALL 17 sys_memmap
   */
  struct sc_regs regs;
  regs.a1 = SYSMEM_IO_WRITE;
  regs.a2 = phyaddr;
  regs.a3 = value;
  if (_syscall(caller->krnl, caller->pid, 17, &regs) != 0)
    return -1;

  return 0;
}

/*__read - read value in region memory
 *@caller: caller
 *@vmaid: ID vm area to alloc memory region
 *@offset: offset to acess in memory region
 *@rgid: memory region ID (used to identify variable in symbole table)
 *@size: allocated size
 *
 */
int __read(struct pcb_t *caller, int vmaid, int rgid, addr_t offset, BYTE *data)
{
  pthread_mutex_lock(&mmvm_lock);
  struct vm_rg_struct *currg = get_symrg_byid(caller->mm, rgid);

  struct vm_area_struct *cur_vma = get_vma_by_num(caller->mm, vmaid);

  /* TODO Invalid memory identify */
  if (currg == NULL || cur_vma == NULL || currg->rg_start >= currg->rg_end || currg->rg_start + offset >= currg->rg_end || currg->mode_bit == 0)
  {
      pthread_mutex_unlock(&mmvm_lock);
      return -1;
  }
  if (pg_getval(caller->mm, currg->rg_start + offset, data, caller) != 0)
  {
      pthread_mutex_unlock(&mmvm_lock);
      return -1;
  }

  pthread_mutex_unlock(&mmvm_lock);
  return 0;
}

/*libread - PAGING-based read a region memory */
int libread(
    struct pcb_t *proc, // Process executing the instruction
    uint32_t source,    // Index of source register
    addr_t offset,    // Source address = [source] + [offset]
    uint32_t* destination)
{
  BYTE data;
printf("%s:%d\n",__func__,__LINE__);
  int val = __read(proc, 0, source, offset, &data);
  if (val == -1)
  {
      return -1;
  }

  *destination = data;
#ifdef IODUMP
  /* TODO dump IO content (if needed) */
#ifdef PAGETBL_DUMP
  print_pgtbl(proc, 0, -1); // print max TBL
#endif
#endif

  return val;
}

/*__write - write a region memory
 *@caller: caller
 *@vmaid: ID vm area to alloc memory region
 *@offset: offset to acess in memory region
 *@rgid: memory region ID (used to identify variable in symbole table)
 *@size: allocated size
 *
 */
int __write(struct pcb_t *caller, int vmaid, int rgid, addr_t offset, BYTE value)
{
  pthread_mutex_lock(&mmvm_lock);
  struct vm_rg_struct *currg = get_symrg_byid(caller->mm, rgid);

  struct vm_area_struct *cur_vma = get_vma_by_num(caller->mm, vmaid);

  if (currg == NULL || cur_vma == NULL || currg->rg_start >= currg->rg_end || currg->rg_start + offset >= currg->rg_end || currg->mode_bit == 0)
  {
    pthread_mutex_unlock(&mmvm_lock);
    return -1;
  }

  if (pg_setval(caller->mm, currg->rg_start + offset, value, caller) != 0)
  {
      pthread_mutex_unlock(&mmvm_lock);
      return -1;
  }

  pthread_mutex_unlock(&mmvm_lock);
  return 0;
}

/*libwrite - PAGING-based write a region memory */
int libwrite(
    struct pcb_t *proc,   // Process executing the instruction
    BYTE data,            // Data to be wrttien into memory
    uint32_t destination, // Index of destination register
    addr_t offset)
{
  int val = __write(proc, 0, destination, offset, data);
  if (val == -1)
  {
    return -1;
  }
#ifdef IODUMP
  /* TODO dump IO content (if needed) */
#ifdef PAGETBL_DUMP
  print_pgtbl(proc, 0, -1); // print max TBL
#endif
#endif

  return val;
}


/*libkmem_malloc- alloc region memory in kmem
 *@caller: caller
 *@rgid: memory region ID (used to identify variable in symbole table)
 *@size: memory size
 */

int libkmem_malloc(struct pcb_t * caller, uint32_t size, uint32_t reg_index)
{
  /* 
   * TODO: provide OS level management
   *       and forward the request to helper
   */
  addr_t  addr;
  int val = __kmalloc(caller, 0, reg_index, size, &addr);
  if (val == -1) return -1;

  caller->regs[reg_index] = addr;

#ifdef IODUMP
#ifdef PAGETBL_DUMP
  print_pgtbl(caller, 0, -1);
#endif
#endif


  /* 
   * TODO: provide OS kmem allocation validation
   */

  return val;
}


/*kmalloc - alloc region memory in kmem
 *@caller: caller
 *@vmaid: ID vm area to alloc memory region
 *@rgid: memory region ID (used to identify variable in symbole table)
 *@size: memory size
 *@alloc_addr: allocated address
 */
addr_t __kmalloc(struct pcb_t *caller, int vmaid, int rgid, addr_t size, addr_t *alloc_addr)
{
  /* TODO: provide OS kernel memory allocation
   *       update krnl_pgd for OS kernel level management */
  pthread_mutex_lock(&kmm_lock);
  pthread_mutex_lock(&mmvm_lock);

  if (caller == NULL || caller->mm == NULL || rgid < 0 || rgid >= PAGING_MAX_SYMTBL_SZ || alloc_addr == NULL)
  {
    pthread_mutex_unlock(&mmvm_lock);
    pthread_mutex_unlock(&kmm_lock);
    return -1;
  }

  struct krnl_t *krnl = caller->krnl;
  struct vm_rg_struct rgnode;
  struct vm_area_struct* cur_vma = get_vma_by_num(caller->mm, vmaid);
  if (cur_vma == NULL)
  {
    pthread_mutex_unlock(&mmvm_lock);
    pthread_mutex_unlock(&kmm_lock);
    return -1;
  }

  if (get_free_vmrg_area(caller, vmaid, size, &rgnode) == 0)
  {
#ifdef MM64
    if (ensure_region_mapped(caller, rgnode.rg_start, rgnode.rg_end) != 0)
    {
      struct vm_rg_struct *restore_rg = malloc(sizeof(struct vm_rg_struct));
      if (restore_rg != NULL)
      {
        restore_rg->vmaid = vmaid;
        restore_rg->rg_start = rgnode.rg_start;
        restore_rg->rg_end = rgnode.rg_end;
        restore_rg->rg_next = NULL;
        enlist_vm_freerg_list(caller->mm, restore_rg);
      }
      pthread_mutex_unlock(&mmvm_lock);
      pthread_mutex_unlock(&kmm_lock);
      return -1;
    }
#endif
    caller->mm->symrgtbl[rgid].rg_start = rgnode.rg_start;
    caller->mm->symrgtbl[rgid].rg_end = rgnode.rg_end;
    caller->mm->symrgtbl[rgid].mode_bit = 0;
 
    *alloc_addr = rgnode.rg_start;

    if (krnl != NULL && krnl->krnl_pgd == NULL)
      krnl->krnl_pgd = caller->mm->pgd;

    pthread_mutex_unlock(&mmvm_lock);
    pthread_mutex_unlock(&kmm_lock);
    return 0;
  }

  addr_t old_sbrk = cur_vma->sbrk;

  struct sc_regs regs;
  regs.a1 = SYSMEM_INC_OP;
  regs.a2 = vmaid;
#ifdef MM64
  regs.a3 = size;
#else
  regs.a3 = PAGING_PAGE_ALIGNSZ(size);
#endif  
  if (_syscall(krnl, caller->pid, 17, &regs) != 0)
  {
    pthread_mutex_unlock(&mmvm_lock);
    pthread_mutex_unlock(&kmm_lock);
    return -1;
  }

  caller->mm->symrgtbl[rgid].rg_start = old_sbrk;
  caller->mm->symrgtbl[rgid].rg_end = old_sbrk + size;
  caller->mm->symrgtbl[rgid].mode_bit = 0;

  *alloc_addr = old_sbrk;

  if (krnl != NULL && krnl->krnl_pgd == NULL)
    krnl->krnl_pgd = caller->mm->pgd;

  pthread_mutex_unlock(&mmvm_lock);
  pthread_mutex_unlock(&kmm_lock);

  return 0;

}



/*libmem_dma_memcpy - DMA memcpy
 *@caller: caller
 *@src: source region
 *@dst: destination region
 *@offset: memory offset
 *@size: copied data size
 */
int libmem_dma_memcpy(struct pcb_t *caller, uint32_t src, uint32_t dst, uint32_t offset, uint32_t size)
{
  uint64_t src_addr = (uint64_t)src + offset;
  uint64_t dst_addr = (uint64_t)dst + offset;

  if (caller && caller->mm) {
    struct vm_rg_struct *src_rg = get_symrg_byid(caller->mm, src);
    struct vm_rg_struct *dst_rg = get_symrg_byid(caller->mm, dst);
    if (src_rg && src_rg->rg_start < src_rg->rg_end) {
      src_addr = (uint64_t)src_rg->rg_start + offset;
    }
    if (dst_rg && dst_rg->rg_start < dst_rg->rg_end) {
      dst_addr = (uint64_t)dst_rg->rg_start + offset;
    }
#ifdef MM64
    addr_t phys_src = translate_address(caller, (addr_t)src_addr);
    addr_t phys_dst = translate_address(caller, (addr_t)dst_addr);
    if (phys_src == (addr_t)-1 || phys_dst == (addr_t)-1)
      return -1;
    src_addr = (uint64_t)phys_src;
    dst_addr = (uint64_t)phys_dst;
#endif
  }

  return do_dma(caller, src_addr, dst_addr, (uint64_t)size);
}


int libkmem_copy_from_user(struct pcb_t *caller, uint32_t source, uint32_t destination, uint32_t offset, uint32_t size)
{
  /* TODO: provide OS level management kmem
   */
  /*
   * TODO: Map kernel address range
   */
  //__read_user_mem(...)
  //__write_kernel_mem(...);
  
  if (caller == NULL)   return -1;

  pthread_mutex_lock(&kmm_lock);
  for (uint32_t i = 0; i < size; i++)
  {
      BYTE data = 0;
      if (__read_user_mem(caller, 0, source, offset + i, &data) != 0)
      {
          pthread_mutex_unlock(&kmm_lock);
          return -1;
      }

      if (__write_kernel_mem(caller, 0, destination, offset + i, data) != 0)
      {
          pthread_mutex_unlock(&kmm_lock);
          return -1;
      }
  }
        
  pthread_mutex_unlock(&kmm_lock);
  return 0;
}

int libkmem_copy_to_user(struct pcb_t *caller, uint32_t source, uint32_t destination, uint32_t offset, uint32_t size)
{
  /* TODO: provide OS level management kmem
   */
  /*
   * TODO: Map kernel address range
   */
  //__read_kernel_mem(...)
  //__write_user_mem(...);
  if (caller == NULL)   return -1;

  pthread_mutex_lock(&kmm_lock);
  for (uint32_t i = 0; i < size; i++)
  {
      BYTE data = 0;
      if (__read_kernel_mem(caller, 0, source, offset + i, &data) != 0)
      {
          pthread_mutex_unlock(&kmm_lock);
          return -1;
      }

      if (__write_user_mem(caller, 0, destination, offset + i, data) != 0)
      {
          pthread_mutex_unlock(&kmm_lock);
          return -1;
      }
  }

  pthread_mutex_unlock(&kmm_lock);
  return 0;
}


/*__read_kernel_mem - read value in kernel region memory
 *@caller: caller
 *@vmaid: ID vm area to alloc memory region
 *@rgid: memory region ID (used to identify variable in symbole table)
 *@offset: offset to acess in memory region
 *@value: data value
 */
int __read_kernel_mem(struct pcb_t *caller, int vmaid, int rgid, addr_t offset, BYTE *data)
{
  /* TODO: provide OS memory operator for kernel memory region */
  //krnl->krnl_pgd ... or krnl->pgd ... based on kmem implementation strategy
  pthread_mutex_lock(&mmvm_lock);
  struct vm_rg_struct* currg = get_symrg_byid(caller->mm, rgid);
  struct vm_area_struct* cur_vma = get_vma_by_num(caller->mm, vmaid);

  if (currg == NULL || cur_vma == NULL || currg->rg_start >= currg->rg_end ||
      currg->mode_bit != 0 || (currg->rg_start + offset >= currg->rg_end))
  {
      pthread_mutex_unlock(&mmvm_lock);
      return -1;
  }

  if (pg_getval(caller->mm, currg->rg_start + offset, data, caller) != 0)
  {
      pthread_mutex_unlock(&mmvm_lock);
      return -1;
  }

  pthread_mutex_unlock(&mmvm_lock);
  return 0;
}

/*__write_kernel_mem - write a kernel region memory
 *@caller: caller
 *@vmaid: ID vm area to alloc memory region
 *@rgid: memory region ID (used to identify variable in symbole table)
 *@offset: offset to acess in memory region
 *@value: data value
 */
int __write_kernel_mem(struct pcb_t *caller, int vmaid, int rgid, addr_t offset, BYTE value)
{
  /* TODO: provide OS memory operator for kernel memory region */
  //krnl->krnl_pgd ... or krnl->pgd ... based on kmem implementation strategy
  pthread_mutex_lock(&mmvm_lock);
  struct vm_rg_struct *currg = get_symrg_byid(caller->mm, rgid);
  struct vm_area_struct *cur_vma = get_vma_by_num(caller->mm, vmaid);

  if (currg == NULL || cur_vma == NULL || currg->rg_start >= currg->rg_end ||
      currg->mode_bit != 0 || (currg->rg_start + offset >= currg->rg_end))
  {
    pthread_mutex_unlock(&mmvm_lock);
    return -1;
  }

  if (pg_setval(caller->mm, currg->rg_start + offset, value, caller) != 0)
  {
    pthread_mutex_unlock(&mmvm_lock);
    return -1;
  }

  pthread_mutex_unlock(&mmvm_lock);
  return 0;
}

/*__read_user_mem - read value in user region memory
 *@caller: caller
 *@vmaid: ID vm area to alloc memory region
 *@rgid: memory region ID (used to identify variable in symbole table)
 *@offset: offset to acess in memory region
 *@value: data value
 */
int __read_user_mem(struct pcb_t *caller, int vmaid, int rgid, addr_t offset, BYTE *data)
{
  /* TODO: provide OS level management user memory access */
  //krnl->pgd ... or krnl->krnl_pgd  ... based on kmem implementation strategy
  pthread_mutex_lock(&mmvm_lock);
  struct vm_rg_struct *currg = get_symrg_byid(caller->mm, rgid);
  struct vm_area_struct *cur_vma = get_vma_by_num(caller->mm, vmaid);

  if (currg == NULL || cur_vma == NULL || currg->rg_start >= currg->rg_end ||
      currg->mode_bit != 1 || (currg->rg_start + offset >= currg->rg_end))
  {
    pthread_mutex_unlock(&mmvm_lock);
    return -1;
  }

  if (pg_getval(caller->mm, currg->rg_start + offset, data, caller) != 0)
  {
    pthread_mutex_unlock(&mmvm_lock);
    return -1;
  }

  pthread_mutex_unlock(&mmvm_lock);
  return 0;
}


/*__write_user_mem - write a user region memory
 *@caller: caller
 *@vmaid: ID vm area to alloc memory region
 *@rgid: memory region ID (used to identify variable in symbole table)
 *@offset: offset to acess in memory region
 *@value: data value
 */
int __write_user_mem(struct pcb_t *caller, int vmaid, int rgid, addr_t offset, BYTE value)
{
  /* TODO: provide OS level management user memory access */
  //krnl->pgd ... or krnl->krnl_pgd  ... based on kmem implementation strategy
  pthread_mutex_lock(&mmvm_lock);
  struct vm_rg_struct *currg = get_symrg_byid(caller->mm, rgid);
  struct vm_area_struct *cur_vma = get_vma_by_num(caller->mm, vmaid);

  if (currg == NULL || cur_vma == NULL || currg->rg_start >= currg->rg_end ||
      currg->mode_bit != 1 || (currg->rg_start + offset >= currg->rg_end))
  {
    pthread_mutex_unlock(&mmvm_lock);
    return -1;
  }

  if (pg_setval(caller->mm, currg->rg_start + offset, value, caller) != 0)
  {
    pthread_mutex_unlock(&mmvm_lock);
    return -1;
  }

  pthread_mutex_unlock(&mmvm_lock);
  return 0;
}


/*free_pcb_memphy - collect all memphy of pcb
 *@caller: caller
 *@vmaid: ID vm area to alloc memory region
 *@incpgnum: number of page
 */
int free_pcb_memph(struct pcb_t *caller)
{
  if (caller == NULL || caller->mm == NULL || caller->krnl == NULL)
    return -1;

  pthread_mutex_lock(&mmvm_lock);
#ifdef MM64
  if (caller->mm->pgd != NULL)
  {
    addr_t *pgd_tbl = (addr_t *)caller->mm->pgd;
    for (int i5 = 0; i5 < PAGING64_DIR_ENTRIES; i5++)
    {
      if (pgd_tbl[i5] == 0) continue;
      addr_t *p4d_tbl = (addr_t *)pgd_tbl[i5];
      for (int i4 = 0; i4 < PAGING64_DIR_ENTRIES; i4++)
      {
        if (p4d_tbl[i4] == 0) continue;
        addr_t *pud_tbl = (addr_t *)p4d_tbl[i4];
        for (int i3 = 0; i3 < PAGING64_DIR_ENTRIES; i3++)
        {
          if (pud_tbl[i3] == 0) continue;
          addr_t *pmd_tbl = (addr_t *)pud_tbl[i3];
          for (int i2 = 0; i2 < PAGING64_DIR_ENTRIES; i2++)
          {
            if (pmd_tbl[i2] == 0) continue;
            addr_t *pt_tbl = (addr_t *)pmd_tbl[i2];
            for (int i1 = 0; i1 < PAGING64_DIR_ENTRIES; i1++)
            {
              addr_t pte = pt_tbl[i1];
              if (pte == 0) continue;
              if (PAGING_PAGE_PRESENT(pte))
              {
                if (caller->krnl->mram != NULL)
                  MEMPHY_put_freefp(caller->krnl->mram, PAGING_PTE_FPN(pte));
              }
              else if (pte & PAGING_PTE_SWAPPED_MASK)
              {
                int swptyp = PAGING_PTE_SWPTYP(pte);
                addr_t swpoff = PAGING_PTE_SWP(pte);
                if (caller->krnl->mswp != NULL &&
                    swptyp >= 0 && swptyp < PAGING_MAX_MMSWP &&
                    caller->krnl->mswp[swptyp] != NULL &&
                    caller->krnl->mswp[swptyp]->storage != NULL)
                {
                  MEMPHY_put_freefp(caller->krnl->mswp[swptyp], swpoff);
                }
              }
              pt_tbl[i1] = 0;
            }
          }
        }
      }
    }
  }
#else
  int pagenum, fpn;
  uint32_t pte;

  for (pagenum = 0; pagenum < PAGING_MAX_PGN; pagenum++)
  {
    pte = caller->mm->pgd[pagenum];

    if (PAGING_PAGE_PRESENT(pte))
    {
      fpn = PAGING_FPN(pte);
      MEMPHY_put_freefp(caller->krnl->mram, fpn);
    }
    else
    {
      fpn = PAGING_SWP(pte);
      MEMPHY_put_freefp(caller->krnl->active_mswp, fpn);
    }
  }
#endif

  pthread_mutex_unlock(&mmvm_lock);
  return 0;
}

/*get_free_vmrg_area - get a free vm region
 *@caller: caller
 *@vmaid: ID vm area to alloc memory region
 *@size: allocated size
 *
 */
int get_free_vmrg_area(struct pcb_t *caller, int vmaid, int size, struct vm_rg_struct *newrg)
{
  struct vm_area_struct *cur_vma = get_vma_by_num(caller->mm, vmaid);

  struct vm_rg_struct *rgit = cur_vma->vm_freerg_list;

  if (rgit == NULL)
    return -1;

  /* Probe unintialized newrg */
  newrg->rg_start = newrg->rg_end = -1;

  /* Traverse on list of free vm region to find a fit space */
  while (rgit != NULL)
  {
    if (rgit->rg_start + size <= rgit->rg_end)
    { /* Current region has enough space */
      newrg->rg_start = rgit->rg_start;
      newrg->rg_end = rgit->rg_start + size;

      /* Update left space in chosen region */
      if (rgit->rg_start + size < rgit->rg_end)
      {
        rgit->rg_start = rgit->rg_start + size;
      }
      else
      { /*Use up all space, remove current node */
        /*Clone next rg node */
        struct vm_rg_struct *nextrg = rgit->rg_next;

        /*Cloning */
        if (nextrg != NULL)
        {
          rgit->rg_start = nextrg->rg_start;
          rgit->rg_end = nextrg->rg_end;

          rgit->rg_next = nextrg->rg_next;

          free(nextrg);
        }
        else
        {                                /*End of free list */
          rgit->rg_start = rgit->rg_end; // dummy, size 0 region
          rgit->rg_next = NULL;
        }
      }
      break;
    }
    else
    {
      rgit = rgit->rg_next; // Traverse next rg
    }
  }

  if (newrg->rg_start == -1) // new region not found
    return -1;

  return 0;
}

// #endif
