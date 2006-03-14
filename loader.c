//              ---- loader.c ----
// this source code (making up part the NPM kernel)
// is copyright 2006 ScottNZ LTD, ALL RIGHTS RESERVED
// is copyright 2006 Henry Harrington, ALL RIGHTS RESERVED
// this code is covered by the BGL (BFOS Global License)

#include "os.h"
#include "stdio.h"
#include "elf.h"
#include "string.h"
#include "malloc.h"
#include "diag.h"

#define PAGE_SIZE 4096
#define PAGE_ROUND(X) (((X) + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1))

#define CHECK(cond) do { if(!(cond)) { return -1; }} while(0) /* Like assert() but less fatal */

// Give the process a copy of a segment, with its BSS (memory's 0 at first).
// Its first page can have the end of the one before in it, which is before it
// in the file too
static int load_segment(cap_id c, const char *image, size_t size, const Elf32_Phdr *phdr)
{
	size_t offset = phdr->p_vaddr % PAGE_SIZE;
	size_t total = PAGE_ROUND(offset + phdr->p_memsz);
	CHECK(phdr->p_offset <= size && phdr->p_filesz <= size - phdr->p_offset);
	CHECK(phdr->p_filesz <= phdr->p_memsz && phdr->p_memsz <= total);
	CHECK(phdr->p_offset >= offset && phdr->p_offset % PAGE_SIZE == offset);
	if(total == 0) {
		return 0;
	}
	char *data = balloc(total);
	if(!data) {
		printf_bochs("balloc failed\n");
		return -1;
	}
	memcpy(data, image + phdr->p_offset - offset, offset + phdr->p_filesz);
	bool ok = process_map(c, phdr->p_vaddr - offset, (pointer)data, total);
	bunalloc((pointer)data, total);
	if(!ok) {
		printf_bochs("process_map failed\n");
		return -1;
	}
	return 0;
}

static int run_elf_exec(const char *image, size_t size)
{
	const Elf32_Ehdr *ehdr = (const Elf32_Ehdr *)image;
	char host[] = "localhost";
	cap_id c;
	
	CHECK((ehdr->e_ident[EI_CLASS] == ELFCLASS32)	&& /* Bits */
	      (ehdr->e_ident[EI_DATA] == ELFDATA2LSB)	&& /* Endianess */
	      (ehdr->e_ident[EI_VERSION] == EV_CURRENT)	&& /* Version */
	      (ehdr->e_machine == EM_386)		&& /* Architecture TODO: other archs? */
	      (ehdr->e_type == ET_EXEC)			&& /* Type */
	      (ehdr->e_version == EV_CURRENT));		   /* Version (again...) */
	CHECK(ehdr->e_phentsize >= sizeof(Elf32_Phdr));
	CHECK(ehdr->e_phoff <= size && (size_t)ehdr->e_phnum * ehdr->e_phentsize <= size - ehdr->e_phoff);
	
	c = create_process(true, host, sizeof(host));
	if(!c) {
		printf_bochs("Failed to create process\n");
		return -1;
	}
	// (nothing uses these yet)
	cap_id caps[2] = { 0, 0 };
	bool cc = create_cap(c, caps);
	printf_bochs("cc = %s\t caps[0,1] = 0x%x,0x%x\n", cc ? "true" : "false", (unsigned)caps[0], (unsigned)caps[1]);
	
	for(unsigned int i = 0; i < ehdr->e_phnum; i++) {
		const Elf32_Phdr *phdr = (const Elf32_Phdr *)(image + ehdr->e_phoff + ehdr->e_phentsize * i);
		switch(phdr->p_type) {
		case PT_NULL:
		case PT_GNU_STACK:
		case PT_NOTE:
		case PT_PHDR:
			break;
		case PT_LOAD:
			CHECK(load_segment(c, image, size, phdr) == 0);
			break;
		case PT_INTERP:
		case PT_DYNAMIC:
			printf_bochs("No support for dynamic sections\n");
			return -1;
		default:
			printf_bochs("Warning: unknown phdr type %i in phdr %u\n", (int)phdr->p_type, i);
			break;
		}
	}
	
	if(!process_thread_create(c, ehdr->e_entry, 0x0)) {
		printf_bochs("process_thread_create failed\n");
		return -1;
	}
	return 0;
}

void entry(void)
{
	char name[24];
	size_t mod_size;
	
	/* Looking for runnable processes (ET_EXEC) */
	for(int i = 0; get_module_name(i, name, sizeof(name), &mod_size); i++) {
		printf_bochs("Module: %s\n", name);
		char *data = balloc(mod_size);
		if(!data || !map_module(i, data, mod_size)) {
			printf_bochs("Couldn't map it\n");
			continue;
		}
		printf_bochs("MAPPED\n");
		const Elf32_Ehdr *ehdr = (const Elf32_Ehdr *)data;
		if(mod_size >= sizeof(Elf32_Ehdr) && memcmp(ehdr->e_ident, "\177ELF", 4) == 0 && ehdr->e_type == ET_EXEC) {
			/* Probably an executable, run run run! */
			printf_bochs("loading\n");
			if(run_elf_exec(data, mod_size) != 0) {
				printf_bochs("Couldn't load it\n");
			}
		} else {
			printf_bochs("Not an elf\n");
		}
		bunalloc((pointer)data, mod_size);
	}
	while(1) ; // (it can't end or sleep yet)
}
