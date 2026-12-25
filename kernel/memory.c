// SPDX-License-Identifier: GPL-2.0-only
/*
 * NextSU kernel memory helpers.
 *
 * The module needs two things that are deliberately not exported to modules:
 *   1. a way to resolve kernel symbol addresses (kallsyms_lookup_name), and
 *   2. a way to replace read-only sys_call_table entries.
 *
 * Symbol lookup is bootstrapped with a temporary kprobe on
 * kallsyms_lookup_name.  Patches are written through a temporary arm64
 * fixmap mapping of the target page while all CPUs are stopped.  Keeping
 * this in one small file makes the privileged low-level code easy to audit.
 */
#include "nextsu.h"

#include <linux/atomic.h>
#include <linux/cred.h>
#include <linux/cpumask.h>
#include <linux/kprobes.h>
#include <linux/mm.h>
#include <linux/pgtable.h>
#include <linux/sched.h>
#include <linux/slab.h>
#include <linux/stop_machine.h>
#include <linux/uaccess.h>

#include <asm/barrier.h>
#include <asm/fixmap.h>
#include <asm/pgtable.h>
#include <asm/processor.h>
#include <asm-generic/fixmap.h>

static unsigned long (*nextsu_kallsyms_lookup_name)(const char *name);
static struct mm_struct *nextsu_init_mm;

typedef void (*nextsu_set_fixmap_t)(enum fixed_addresses idx, phys_addr_t phys,
				    pgprot_t prot);
static nextsu_set_fixmap_t nextsu_set_fixmap;

typedef long (*nextsu_copy_nofault_t)(void *dst, const void *src, size_t size);
static nextsu_copy_nofault_t nextsu_copy_nofault;

typedef void (*nextsu_dcache_new_t)(unsigned long start, unsigned long end);
typedef void (*nextsu_dcache_old_t)(void *addr, size_t len);
static nextsu_dcache_new_t nextsu_dcache_new;
static nextsu_dcache_old_t nextsu_dcache_old;

unsigned long __nocfi nextsu_lookup_symbol(const char *name)
{
	if (!nextsu_kallsyms_lookup_name || !name)
		return 0;
	return nextsu_kallsyms_lookup_name(name);
}

int nextsu_memory_init(void)
{
	struct kprobe kp;
	int ret;

	memset(&kp, 0, sizeof(kp));
	kp.symbol_name = "kallsyms_lookup_name";
	ret = register_kprobe(&kp);
	if (ret) {
		pr_err(NEXTSU_LOGTAG "cannot resolve kallsyms_lookup_name: %d\n",
		       ret);
		return ret;
	}
	nextsu_kallsyms_lookup_name =
		(void *)kp.addr; /* kprobe resolves the unexported symbol */
	unregister_kprobe(&kp);

	nextsu_set_fixmap = (nextsu_set_fixmap_t)
		nextsu_lookup_symbol("__set_fixmap");
	nextsu_init_mm = (struct mm_struct *)nextsu_lookup_symbol("init_mm");
	nextsu_copy_nofault = (nextsu_copy_nofault_t)
		nextsu_lookup_symbol("copy_to_kernel_nofault");

	/* The cache maintenance helpers were renamed in newer kernels. */
	nextsu_dcache_new = (nextsu_dcache_new_t)
		nextsu_lookup_symbol("dcache_clean_inval_poc");
	nextsu_dcache_old = (nextsu_dcache_old_t)
		nextsu_lookup_symbol("__flush_dcache_area");

	if (!nextsu_set_fixmap || !nextsu_init_mm) {
		pr_err(NEXTSU_LOGTAG "required kernel symbols are missing "
		       "(__set_fixmap=%px init_mm=%px); is KALLSYMS_ALL set?\n",
		       nextsu_set_fixmap, nextsu_init_mm);
		return -ENOENT;
	}

	pr_info(NEXTSU_LOGTAG "symbol resolver ready (init_mm=%px)\n",
		nextsu_init_mm);
	return 0;
}

/*
 * Walk the kernel's init_mm page tables to translate a kernel virtual
 * address into the underlying physical address.  Returns 0 and stores the
 * physical address on success, or a negative errno on failure.
 */
static int nextsu_virt_to_phys(unsigned long addr, phys_addr_t *out)
{
	struct mm_struct *mm = nextsu_init_mm;
	pgd_t *pgd;
	p4d_t *p4d;
	pud_t *pud;
	pmd_t *pmd;
	pte_t *pte;

	pgd = pgd_offset(mm, addr);
	if (pgd_none(*pgd) || pgd_bad(*pgd))
		return -ENOENT;

	p4d = p4d_offset(pgd, addr);
	if (p4d_none(*p4d) || p4d_bad(*p4d))
		return -ENOENT;
#ifdef p4d_leaf
	if (p4d_leaf(*p4d)) {
		*out = __p4d_to_phys(*p4d) + (addr & ~P4D_MASK);
		return 0;
	}
#endif

	pud = pud_offset(p4d, addr);
	if (pud_none(*pud) || pud_bad(*pud))
		return -ENOENT;
#ifdef pud_leaf
	if (pud_leaf(*pud)) {
		*out = __pud_to_phys(*pud) + (addr & ~PUD_MASK);
		return 0;
	}
#endif

	pmd = pmd_offset(pud, addr);
#ifdef pmd_leaf
	if (pmd_leaf(*pmd)) {
		*out = __pmd_to_phys(*pmd) + (addr & ~PMD_MASK);
		return 0;
	}
#endif
	if (pmd_none(*pmd) || pmd_bad(*pmd))
		return -ENOENT;

	pte = pte_offset_kernel(pmd, addr);
	if (!pte || !pte_present(*pte))
		return -ENOENT;

	*out = __pte_to_phys(*pte) + (addr & ~PAGE_MASK);
	return 0;
}

static void __nocfi nextsu_flush_dcache(unsigned long addr, size_t len)
{
	if (nextsu_dcache_new)
		nextsu_dcache_new(addr, addr + len);
	else if (nextsu_dcache_old)
		nextsu_dcache_old((void *)addr, len);
}

static int __nocfi nextsu_patch_now(void *dst, const void *src, size_t len)
{
	unsigned long addr = (unsigned long)dst;
	const char *p = src;
	int ret = 0;

	/* A pointer-sized entry can never straddle a page, but handle any
	 * caller defensively. */
	while (len) {
		size_t page_off = addr & ~PAGE_MASK;
		size_t chunk = min(len, (size_t)PAGE_SIZE - page_off);
		phys_addr_t phys = 0;
		void *map;

		ret = nextsu_virt_to_phys(addr, &phys);
		if (ret)
			return ret;

		/* Drop any stale TLB entry left by an earlier fixmap user. */
		nextsu_set_fixmap(FIX_TEXT_POKE0, 0, FIXMAP_PAGE_CLEAR);
		nextsu_set_fixmap(FIX_TEXT_POKE0, phys, FIXMAP_PAGE_NORMAL);

		map = (void *)(fix_to_virt(FIX_TEXT_POKE0) + page_off);
		if (nextsu_copy_nofault) {
			ret = (int)nextsu_copy_nofault(map, p, chunk);
			if (ret)
				ret = -EFAULT;
		} else {
			memcpy(map, p, chunk);
		}

		nextsu_set_fixmap(FIX_TEXT_POKE0, 0, FIXMAP_PAGE_CLEAR);
		if (ret)
			return ret;

		nextsu_flush_dcache(addr, chunk);
		addr += chunk;
		p += chunk;
		len -= chunk;
	}
	return 0;
}

struct nextsu_patch_ctx {
	void *dst;
	const void *src;
	size_t len;
	atomic_t arrived;
	int ret;
};

static int nextsu_patch_cb(void *data)
{
	struct nextsu_patch_ctx *ctx = data;

	if (atomic_inc_return(&ctx->arrived) == num_online_cpus()) {
		ctx->ret = nextsu_patch_now(ctx->dst, ctx->src, ctx->len);
		/* Release the spinning CPUs even when the write failed. */
		atomic_inc(&ctx->arrived);
	} else {
		while (atomic_read(&ctx->arrived) <= num_online_cpus())
			cpu_relax();
		isb();
	}
	return 0;
}

int nextsu_patch_pointer(void *addr, const void *new_value, size_t len)
{
	struct nextsu_patch_ctx ctx;
	int ret;

	if (!addr || !new_value || len == 0 || len > 16)
		return -EINVAL;

	memset(&ctx, 0, sizeof(ctx));
	ctx.dst = addr;
	ctx.src = new_value;
	ctx.len = len;
	atomic_set(&ctx.arrived, 0);
	ctx.ret = -EIO;

	ret = stop_machine(nextsu_patch_cb, &ctx, cpu_online_mask);
	if (ret)
		return ret;
	return ctx.ret;
}
