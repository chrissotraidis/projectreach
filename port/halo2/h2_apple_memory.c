/*
 * port/halo2/h2_apple_memory.c: 4 GiB-aligned dynamic guest window, console
 * physical memory + twin view, heap allocator, data-only ELF loader (ZERO
 * PROT_EXEC!), and synthetic COM callback table for HaloPad's Halo 2 engine.
 *
 * Compiled WITHOUT h2_host_bias.dylib so it calls Apple Mach/POSIX APIs directly.
 * Works identically on Mac Catalyst, iOS Simulator, and physical iPad/iPhone.
 */
#include <errno.h>
#include <mach/mach.h>
#include <mach/vm_map.h>
#include <mach-o/dyld.h>
#include <mach-o/loader.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#define H2_SPAN          0x100000000ULL
#define H2_PAGE          0x4000ULL
#define H2_SHARED_AT     0x1f000000u
#define H2_SHARED_ROOM   0x10000u
#define H2_ALLOC_FIRST   0x30000000u
#define H2_ALLOC_END     0x70000000u
#define H2_STACK_BASE    0x70000000u
#define H2_STACK_SIZE    0x00800000u
#define H2_PHYSICAL      0x80000000u
#define H2_PHYSICAL_SIZE 0x04000000u
#define H2_VIEW          0xf0000000u
#define H2_CALLBACK_BASE 0x1e000000u
#define H2_CALLBACK_MAX  1024u

uint64_t h2_guest_base = 0;
void *h2_host_callbacks[H2_CALLBACK_MAX];
static uint32_t h2_callback_count = 0;
static pthread_mutex_t h2_cb_lock = PTHREAD_MUTEX_INITIALIZER;

void (*h2_log_sink)(const char *line);

void h2_logf(const char *fmt, ...)
{
	char buf[512];
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	fprintf(stderr, "Halo2: %s\n", buf);
	if (h2_log_sink)
		h2_log_sink(buf);
}

uint32_t h2_register_host_callback(void *fn)
{
	if (!fn)
		return 0;
	pthread_mutex_lock(&h2_cb_lock);
	for (uint32_t i = 0; i < h2_callback_count; i++)
	{
		if (h2_host_callbacks[i] == fn)
		{
			pthread_mutex_unlock(&h2_cb_lock);
			return H2_CALLBACK_BASE + i * 4u;
		}
	}
	if (h2_callback_count >= H2_CALLBACK_MAX)
	{
		pthread_mutex_unlock(&h2_cb_lock);
		h2_logf("FATAL: exhausted host callback table");
		abort();
	}
	uint32_t idx = h2_callback_count++;
	h2_host_callbacks[idx] = fn;
	pthread_mutex_unlock(&h2_cb_lock);
	return H2_CALLBACK_BASE + idx * 4u;
}

void h2_bad_transfer(uint32_t guest_pc)
{
	h2_logf("STOP: bad indirect transfer to guest PC 0x%08x", guest_pc);
	abort();
}

void h2_missing_import(uint32_t guest_pc)
{
	h2_logf("STOP: call to unimplemented host import stub at guest PC 0x%08x", guest_pc);
	abort();
}

/* Added by upstream drives.c (c0ad0b58); player.c is omitted on Apple hosts. */
__attribute__((weak)) void port_player_log_back(void) {}

static int is_physical(uint64_t at)
{
	return at >= H2_PHYSICAL && at < (uint64_t)H2_PHYSICAL + H2_PHYSICAL_SIZE;
}

/* Mirror ONLY non-executable host data segments (__DATA, __DATA_CONST) and
   non-code read-only constant sections (__cstring, __const) into h2_guest_base | low32
   so static host objects (e.g. DirectSound device, COM tables, string literals) survive
   32-bit pointer truncation by the guest. NEVER maps __text or PROT_EXEC, NEVER calls execv(). */
static int mirror_host_data_segments(void)
{
	uint32_t count = _dyld_image_count();
	const struct mach_header_64 *hdr = NULL;
	intptr_t slide = 0;
	for (uint32_t i = 0; i < count; ++i)
	{
		const struct mach_header_64 *h = (const struct mach_header_64 *)_dyld_get_image_header(i);
		if (h && h->filetype == MH_EXECUTE)
		{
			hdr = h;
			slide = _dyld_get_image_vmaddr_slide(i);
			break;
		}
	}
	if (!hdr)
	{
		h2_logf("could not locate MH_EXECUTE image");
		return -1;
	}
	const struct load_command *cmd = (const struct load_command *)(hdr + 1);
	for (uint32_t i = 0; i < hdr->ncmds; ++i, cmd = (const struct load_command *)((const char *)cmd + cmd->cmdsize))
	{
		if (cmd->cmd != LC_SEGMENT_64)
			continue;
		const struct segment_command_64 *seg = (const struct segment_command_64 *)cmd;
		if (!seg->vmsize || !strcmp(seg->segname, "__PAGEZERO") || !strcmp(seg->segname, "__LINKEDIT"))
			continue;
		uint64_t from = seg->vmaddr + (uint64_t)slide;
		uint32_t low = (uint32_t)from;
		if (low < 0x10000u || (uint64_t)low + seg->vmsize > H2_CALLBACK_BASE)
		{
			h2_logf("skipping segment %.16s outside guest low range (low=0x%08x size=0x%llx)",
				seg->segname, low, (unsigned long long)seg->vmsize);
			continue;
		}
		if (!strcmp(seg->segname, "__DATA") || !strcmp(seg->segname, "__DATA_CONST"))
		{
			/* Mutable/const data segment (__DATA, __DATA_CONST): live RW/RO data alias. */
			vm_address_t dst = (vm_address_t)(h2_guest_base | low);
			vm_prot_t cur = 0, maxp = 0;
			kern_return_t kr = vm_remap(mach_task_self(), &dst, (vm_size_t)seg->vmsize, 0,
				VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE, mach_task_self(),
				(vm_address_t)from, FALSE, &cur, &maxp, VM_INHERIT_NONE);
			if (kr != KERN_SUCCESS)
			{
				h2_logf("vm_remap host data segment %.16s failed (kr=%d)", seg->segname, (int)kr);
				return -1;
			}
			h2_logf("mirrored data segment %.16s -> guest 0x%08x (size=0x%llx, no PROT_EXEC)",
				seg->segname, low, (unsigned long long)seg->vmsize);
		}
		else if (!strcmp(seg->segname, "__TEXT"))
		{
			/* Executable segment (__TEXT): copy ONLY non-instruction constant sections as PROT_READ. */
			const struct section_64 *secs = (const struct section_64 *)(seg + 1);
			uint64_t ro_start = UINT64_MAX, ro_end = 0;
			for (uint32_t s = 0; s < seg->nsects; ++s)
			{
				if (!secs[s].size)
					continue;
				if (secs[s].flags & (S_ATTR_PURE_INSTRUCTIONS | S_ATTR_SOME_INSTRUCTIONS))
					continue;
				uint64_t a = secs[s].addr + (uint64_t)slide;
				uint64_t b = a + secs[s].size;
				if (a < ro_start) ro_start = a;
				if (b > ro_end) ro_end = b;
			}
			if (ro_start < ro_end)
			{
				uint64_t p0 = ro_start & ~(H2_PAGE - 1);
				uint64_t p1 = (ro_end + H2_PAGE - 1) & ~(H2_PAGE - 1);
				uint32_t ro_low = (uint32_t)p0;
				uint64_t ro_len = p1 - p0;
				if (ro_low >= 0x10000u && (uint64_t)ro_low + ro_len <= H2_CALLBACK_BASE)
				{
					void *dst = mmap((void *)(h2_guest_base | ro_low), (size_t)ro_len,
						PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0);
					if (dst == MAP_FAILED)
					{
						h2_logf("mmap read-only host constants failed");
						return -1;
					}
					memcpy(dst, (const void *)p0, (size_t)ro_len);
					mprotect(dst, (size_t)ro_len, PROT_READ);
					h2_logf("copied host const data -> guest 0x%08x (size=0x%llx, PROT_READ only)",
						ro_low, (unsigned long long)ro_len);
				}
			}
		}
	}
	return 0;
}

/* Reserve one 4 GiB-aligned virtual address window (identical to port/xbox/xg_memory.c). */
int h2_memory_initialize(void)
{
	if (h2_guest_base)
		return 0;
	vm_address_t reservation = 0;
	kern_return_t kr = vm_map(mach_task_self(), &reservation, H2_SPAN, H2_SPAN - 1,
		VM_FLAGS_ANYWHERE, MEMORY_OBJECT_NULL, 0, FALSE,
		VM_PROT_NONE, VM_PROT_READ | VM_PROT_WRITE, VM_INHERIT_NONE);
	if (kr != KERN_SUCCESS)
	{
		h2_logf("vm_map 4 GiB aligned reservation failed (kr=%d)", (int)kr);
		return -1;
	}
	h2_guest_base = (uint64_t)reservation;
	if (mmap((void *)(h2_guest_base | H2_SHARED_AT), H2_SHARED_ROOM, PROT_READ | PROT_WRITE,
		MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0) == MAP_FAILED)
	{
		h2_logf("mmap shared window failed");
		goto fail;
	}
	if (mmap((void *)(h2_guest_base | H2_PHYSICAL), H2_PHYSICAL_SIZE, PROT_READ | PROT_WRITE,
		MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0) == MAP_FAILED)
	{
		h2_logf("mmap physical console RAM failed");
		goto fail;
	}
	/* Twin view at 0xf0000000 -> 0x80000000 (RW data only, never PROT_EXEC). */
	vm_address_t target = (vm_address_t)(h2_guest_base | H2_VIEW);
	vm_prot_t cur = 0, maxp = 0;
	kr = vm_remap(mach_task_self(), &target, H2_PHYSICAL_SIZE, 0,
		VM_FLAGS_FIXED | VM_FLAGS_OVERWRITE, mach_task_self(),
		(vm_address_t)(h2_guest_base | H2_PHYSICAL), FALSE, &cur, &maxp, VM_INHERIT_NONE);
	if (kr != KERN_SUCCESS)
	{
		h2_logf("vm_remap twin view failed (kr=%d)", (int)kr);
		goto fail;
	}
	/* Main game thread stack inside guest window. */
	if (mmap((void *)(h2_guest_base | (H2_STACK_BASE - H2_PAGE)), H2_STACK_SIZE + H2_PAGE,
		PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0) == MAP_FAILED)
	{
		h2_logf("mmap main guest stack failed");
		goto fail;
	}
	if (mirror_host_data_segments() != 0)
		goto fail;
	h2_logf("reserved 4 GiB guest window at %p (no PROT_EXEC, no JIT)", (void *)h2_guest_base);
	return 0;
fail:
	vm_deallocate(mach_task_self(), reservation, H2_SPAN);
	h2_guest_base = 0;
	return -1;
}

/* ---- Data-only ELF segment loader (NEVER maps PROT_EXEC!) ---- */

typedef struct {
	unsigned char ident[16];
	uint16_t type, machine;
	uint32_t version;
	uint64_t entry, phoff, shoff;
	uint32_t flags;
	uint16_t ehsize, phentsize, phnum, shentsize, shnum, shstrndx;
} h2_elf_hdr;

typedef struct {
	uint32_t type, flags;
	uint64_t offset, vaddr, paddr, filesz, memsz, align;
} h2_elf_phdr;

typedef struct {
	uint32_t name, type;
	uint64_t flags, addr, offset, size;
	uint32_t link, info;
	uint64_t addralign, entsize;
} h2_elf_shdr;

typedef struct {
	uint32_t name;
	unsigned char info, other;
	uint16_t shndx;
	uint64_t value, size;
} h2_elf_sym;

int h2_load_guest_data(const char *elf_path, uint32_t *ctors_start, uint32_t *ctors_end, uint32_t *entry_main)
{
	FILE *f = fopen(elf_path, "rb");
	if (!f)
	{
		h2_logf("cannot open guest data image %s: %s", elf_path, strerror(errno));
		return -1;
	}
	fseek(f, 0, SEEK_END);
	long size = ftell(f);
	rewind(f);
	if (size <= (long)sizeof(h2_elf_hdr))
	{
		fclose(f);
		return -1;
	}
	unsigned char *img = malloc((size_t)size);
	if (!img || fread(img, 1, (size_t)size, f) != (size_t)size)
	{
		free(img);
		fclose(f);
		return -1;
	}
	fclose(f);

	const uint64_t u_size = (uint64_t)size;
	const h2_elf_hdr *h = (const h2_elf_hdr *)img;
	if (memcmp(h->ident, "\x7f""ELF", 4) != 0 || h->ident[4] != 2 ||
		h->phentsize != sizeof(h2_elf_phdr) || h->shentsize != sizeof(h2_elf_shdr) ||
		h->phoff > u_size || (uint64_t)h->phnum * sizeof(h2_elf_phdr) > u_size - h->phoff ||
		h->shoff > u_size || (uint64_t)h->shnum * sizeof(h2_elf_shdr) > u_size - h->shoff)
	{
		h2_logf("invalid or truncated guest ELF header in %s", elf_path);
		free(img);
		return -1;
	}
	const h2_elf_phdr *phdrs = (const h2_elf_phdr *)(img + h->phoff);
	int loaded_segments = 0;
	for (int i = 0; i < h->phnum; i++)
	{
		const h2_elf_phdr *s = &phdrs[i];
		if (s->type != 1 /* PT_LOAD */ || !s->memsz)
			continue;
		if (s->filesz > s->memsz || s->offset > u_size || s->filesz > u_size - s->offset ||
			s->vaddr > H2_STACK_BASE || s->memsz > H2_STACK_BASE - s->vaddr)
		{
			h2_logf("ELF segment %d out of bounds (vaddr=0x%llx memsz=0x%llx filesz=0x%llx)",
				i, (unsigned long long)s->vaddr, (unsigned long long)s->memsz, (unsigned long long)s->filesz);
			free(img);
			return -1;
		}
		/* Load ALL segments as non-executable data (rodata/data/bss/constants).
		   Executable instructions live in Apple-signed __TEXT,__text via translate.py! */
		uint64_t first = s->vaddr & ~(H2_PAGE - 1);
		uint64_t end = (s->vaddr + s->memsz + H2_PAGE - 1) & ~(H2_PAGE - 1);
		if (mmap((void *)(h2_guest_base | first), end - first, PROT_READ | PROT_WRITE,
			MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0) == MAP_FAILED)
		{
			h2_logf("mmap guest segment failed at 0x%llx", (unsigned long long)first);
			free(img);
			return -1;
		}
		memcpy((void *)(h2_guest_base | s->vaddr), img + s->offset, s->filesz);
		if (s->memsz > s->filesz)
			memset((void *)(h2_guest_base | (s->vaddr + s->filesz)), 0, s->memsz - s->filesz);
		/* Keep read-only non-writable segments PROT_READ (never PROT_EXEC). */
		if (!(s->flags & 2 /* PF_W */))
			mprotect((void *)(h2_guest_base | first), end - first, PROT_READ);
		loaded_segments++;
	}

	const h2_elf_shdr *shdrs = (const h2_elf_shdr *)(img + h->shoff);
	const h2_elf_sym *syms = NULL;
	size_t sym_count = 0;
	const char *strtab = NULL;
	size_t strtab_size = 0;
	for (int i = 0; i < h->shnum; i++)
	{
		if (shdrs[i].type == 2 /* SHT_SYMTAB */)
		{
			if (shdrs[i].offset > u_size || shdrs[i].size > u_size - shdrs[i].offset ||
				shdrs[i].link >= h->shnum)
			{
				h2_logf("invalid guest ELF symtab section");
				free(img);
				return -1;
			}
			const h2_elf_shdr *strsh = &shdrs[shdrs[i].link];
			if (strsh->offset > u_size || strsh->size > u_size - strsh->offset || strsh->size == 0)
			{
				h2_logf("invalid guest ELF strtab section");
				free(img);
				return -1;
			}
			syms = (const h2_elf_sym *)(img + shdrs[i].offset);
			sym_count = shdrs[i].size / sizeof(h2_elf_sym);
			strtab = (const char *)img + strsh->offset;
			strtab_size = (size_t)strsh->size;
			break;
		}
	}
	*ctors_start = 0;
	*ctors_end = 0;
	*entry_main = 0;
	for (size_t i = 0; i < sym_count; i++)
	{
		if (syms[i].name >= strtab_size)
			continue;
		const char *name = strtab + syms[i].name;
		if (!memchr(name, '\0', strtab_size - syms[i].name))
			continue;
		if (!strcmp(name, "__start_game_starts"))
			*ctors_start = (uint32_t)syms[i].value;
		else if (!strcmp(name, "__stop_game_starts"))
			*ctors_end = (uint32_t)syms[i].value;
		else if (!strcmp(name, "port_low_main"))
			*entry_main = (uint32_t)syms[i].value;
	}
	free(img);
	h2_logf("loaded %d data-only segments (0 PROT_EXEC); entry=0x%08x ctors=0x%08x..0x%08x",
		loaded_segments, *entry_main, *ctors_start, *ctors_end);
	return *entry_main ? 0 : -1;
}

/* ---- Guest window page allocator & binned heap (from port/macos/host/window.c, dynamic base) ---- */

#define RUNS_MOST 4096
struct run { uint32_t at, size; };
static struct run runs[RUNS_MOST];
static int run_count;
static pthread_mutex_t page_lock = PTHREAD_MUTEX_INITIALIZER;

static int overlapping_run(uint64_t at, uint64_t size)
{
	for (int i = 0; i < run_count; ++i)
		if (at < (uint64_t)runs[i].at + runs[i].size && runs[i].at < at + size)
			return i + 1;
	return 0;
}

uint64_t window_round_up(uint64_t size)
{
	return (size + H2_PAGE - 1) & ~(H2_PAGE - 1);
}

static int prepare_pages(uint64_t at, uint64_t length)
{
	void *start = (void *)(h2_guest_base | at);
	if (is_physical(at))
	{
		memset(start, 0, length);
		return 1;
	}
	return mmap(start, length, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0) != MAP_FAILED;
}

void *window_pages(size_t size, uint32_t fixed)
{
	uint64_t at = fixed & ~(H2_PAGE - 1);
	uint64_t length = window_round_up((uint64_t)fixed + size) - at;
	void *result = NULL;
	pthread_mutex_lock(&page_lock);
	if (!fixed)
		for (at = H2_ALLOC_FIRST; at + length <= H2_ALLOC_END; )
		{
			int hit = overlapping_run(at, length);
			if (!hit)
				break;
			at = (uint64_t)runs[hit - 1].at + runs[hit - 1].size;
		}
	if (length && run_count < RUNS_MOST && (fixed ? !overlapping_run(at, length) : at + length <= H2_ALLOC_END) &&
		prepare_pages(at, length))
	{
		runs[run_count++] = (struct run){ (uint32_t)at, (uint32_t)length };
		result = (void *)(h2_guest_base | (fixed ? fixed : at));
	}
	pthread_mutex_unlock(&page_lock);
	return result;
}

int window_release(void *address)
{
	uint32_t at = (uint32_t)(uintptr_t)address & ~(uint32_t)(H2_PAGE - 1);
	int found = 0;
	pthread_mutex_lock(&page_lock);
	for (int i = 0; i < run_count; ++i)
		if (runs[i].at == at)
		{
			if (!is_physical(at))
				mmap((void *)(h2_guest_base | at), runs[i].size, PROT_NONE, MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0);
			runs[i] = runs[--run_count];
			found = 1;
			break;
		}
	pthread_mutex_unlock(&page_lock);
	return found;
}

/* Segregated free-list heap inside [H2_ALLOC_FIRST, H2_ALLOC_END). */
#define HEADER_SIZE 16
#define HEAP_ALIGNMENT 16ULL
#define HEAP_GROWS 0x400000
#define SMALLEST_REST 64
#define HEAP_USED 0x75736564u
#define HEAP_FREE 0x66726565u
#define HEAP_FIRST_POWER 10
#define HEAP_EXACT ((1u << HEAP_FIRST_POWER) / HEAP_ALIGNMENT)
#define HEAP_SUBDIVISION_BITS 2
#define HEAP_LISTS_PER_POWER (1u << HEAP_SUBDIVISION_BITS)
#define HEAP_BINS (HEAP_EXACT + (32 - HEAP_FIRST_POWER) * HEAP_LISTS_PER_POWER)

struct head { uint64_t size; uint32_t before, state; };
struct loose { struct head head; struct loose *next, *back; };
static pthread_mutex_t heap_lock = PTHREAD_MUTEX_INITIALIZER;
static struct loose *bins[HEAP_BINS];
static uint64_t bin_bits[(HEAP_BINS + 63) / 64];

static unsigned bin_of(uint64_t size)
{
	if (size < HEAP_EXACT * HEAP_ALIGNMENT)
		return (unsigned)(size / HEAP_ALIGNMENT);
	unsigned power = 63 - (unsigned)__builtin_clzll(size);
	unsigned sub = (unsigned)((size >> (power - HEAP_SUBDIVISION_BITS)) & (HEAP_LISTS_PER_POWER - 1));
	return HEAP_EXACT + (power - HEAP_FIRST_POWER) * HEAP_LISTS_PER_POWER + sub;
}

static struct head *after(struct head *b) { return (struct head *)((char *)b + b->size); }

static void bin_put(struct head *b)
{
	unsigned i = bin_of(b->size);
	struct loose *l = (struct loose *)b;
	b->state = HEAP_FREE;
	l->back = NULL;
	l->next = bins[i];
	if (l->next) l->next->back = l;
	bins[i] = l;
	bin_bits[i / 64] |= 1ULL << (i % 64);
}

static void bin_take(struct head *b)
{
	unsigned i = bin_of(b->size);
	struct loose *l = (struct loose *)b;
	if (l->next) l->next->back = l->back;
	if (l->back) l->back->next = l->next;
	else
	{
		bins[i] = l->next;
		if (!bins[i]) bin_bits[i / 64] &= ~(1ULL << (i % 64));
	}
}

static struct head *bin_find(uint64_t need)
{
	unsigned own = bin_of(need), i = own + 1;
	struct loose *l = bins[own];
	for (int tried = 0; l && tried < 16; l = l->next, ++tried)
		if (l->head.size >= need) goto found;
	for (; i < HEAP_BINS; i = (i / 64 + 1) * 64)
	{
		uint64_t bits = bin_bits[i / 64] >> (i % 64);
		if (bits)
		{
			l = bins[i + (unsigned)__builtin_ctzll(bits)];
			goto found;
		}
	}
	for (; l; l = l->next)
		if (l->head.size >= need) goto found;
	return NULL;
found:
	bin_take(&l->head);
	return &l->head;
}

void *window_alloc(size_t size, int zero)
{
	if (size > H2_ALLOC_END - H2_ALLOC_FIRST)
		return NULL;
	uint64_t payload = size ? size : 1;
	uint64_t need = HEADER_SIZE + ((payload + HEAP_ALIGNMENT - 1) & ~(HEAP_ALIGNMENT - 1));
	pthread_mutex_lock(&heap_lock);
	struct head *b = bin_find(need);
	if (!b)
	{
		uint64_t grow = need + HEADER_SIZE < HEAP_GROWS ? HEAP_GROWS : window_round_up(need + HEADER_SIZE);
		b = window_pages(grow, 0);
		if (b)
		{
			b->size = grow - HEADER_SIZE;
			b->before = 0;
			*after(b) = (struct head){ 0, (uint32_t)b->size, HEAP_USED };
		}
	}
	if (b)
	{
		if (b->size - need >= SMALLEST_REST)
		{
			struct head *rest = (struct head *)((char *)b + need);
			rest->size = b->size - need;
			rest->before = (uint32_t)need;
			b->size = need;
			after(rest)->before = (uint32_t)rest->size;
			bin_put(rest);
		}
		b->state = HEAP_USED;
	}
	pthread_mutex_unlock(&heap_lock);
	if (!b)
		return NULL;
	void *out = (char *)b + HEADER_SIZE;
	if (zero)
		memset(out, 0, b->size - HEADER_SIZE);
	return out;
}

void window_free(void *address)
{
	if (!address)
		return;
	struct head *b = (struct head *)((h2_guest_base | (uint32_t)(uintptr_t)address) - HEADER_SIZE);
	pthread_mutex_lock(&heap_lock);
	if (b->state == HEAP_USED && b->size)
	{
		struct head *next = after(b);
		b->state = HEAP_FREE;
		if (next->state == HEAP_FREE)
		{
			bin_take(next);
			b->size += next->size;
		}
		if (b->before)
		{
			struct head *last = (struct head *)((char *)b - b->before);
			if (last->state == HEAP_FREE)
			{
				bin_take(last);
				last->size += b->size;
				b = last;
			}
		}
		after(b)->before = (uint32_t)b->size;
		bin_put(b);
	}
	pthread_mutex_unlock(&heap_lock);
}

void *port_mac_realloc(void *block, size_t size)
{
	if (!block)
		return window_alloc(size, 0);
	struct head *hdr = (struct head *)((h2_guest_base | (uint32_t)(uintptr_t)block) - HEADER_SIZE);
	if (hdr->state != HEAP_USED || hdr->size <= HEADER_SIZE)
		return NULL;
	void *grown = window_alloc(size, 0);
	if (grown)
	{
		size_t old = (size_t)(hdr->size - HEADER_SIZE);
		memcpy(grown, (char *)hdr + HEADER_SIZE, old < size ? old : size);
		window_free(block);
	}
	return grown;
}

/* Console memory calls (replaces port/macos/host/memory.c with dynamic h2_guest_base). */
typedef uint32_t DWORD;
#define CONSOLE_PAGE_MASK (4096u - 1)
#define ZEROED_BIT 30

void *host_VirtualAlloc(void *address, DWORD size, DWORD type, DWORD protection)
{
	(void)type; (void)protection;
	return address ? NULL : window_pages(size, 0);
}
int host_VirtualFree(void *address, DWORD size, DWORD type)
{
	(void)size; (void)type;
	return window_release(address);
}
void *host_XPhysicalAlloc(DWORD size, DWORD asked_address, DWORD alignment, DWORD protection)
{
	(void)alignment; (void)protection;
	return window_pages(size, H2_PHYSICAL | asked_address);
}
void host_MmFreeContiguousMemory(void *address) { window_release(address); }

typedef void (*h2_phys_protect_fn)(void *address, size_t length, unsigned long protection);
static h2_phys_protect_fn phys_protect_cb;
void port_host_physical_protect_call(h2_phys_protect_fn call)
{
	__atomic_store_n(&phys_protect_cb, call, __ATOMIC_RELEASE);
}
void host_XPhysicalProtect(void *address, DWORD size, DWORD protection)
{
	h2_phys_protect_fn call = __atomic_load_n(&phys_protect_cb, __ATOMIC_ACQUIRE);
	uint32_t at = (uint32_t)(uintptr_t)address;
	uint32_t start = at & ~CONSOLE_PAGE_MASK;
	uint32_t end = (at + size + CONSOLE_PAGE_MASK) & ~CONSOLE_PAGE_MASK;
	if (call && size)
		call((void *)(h2_guest_base | start), end - start, protection);
}
void host_GlobalMemoryStatus(DWORD *status)
{
	DWORD *to = (DWORD *)(h2_guest_base | (uint32_t)(uintptr_t)status);
	for (int i = 0; i < 8; ++i) to[i] = 0;
	to[0] = 32;
	to[2] = 0x4000000;
	to[3] = 0x2000000;
}
void *host_XMemAllocDefault(DWORD size, DWORD attributes)
{
	return window_alloc(size, (attributes >> ZEROED_BIT) & 1);
}
void host_XMemFreeDefault(void *block, DWORD attributes)
{
	(void)attributes;
	window_free(block);
}
