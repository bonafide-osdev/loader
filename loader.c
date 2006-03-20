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
#include "auth.h"

#define PAGE_SIZE 4096
#define PAGE_ROUND(X) (((X) + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1))

#define CHECK(cond) do { if(!(cond)) { return -1; }} while(0) /* Like assert() but less fatal */
#define CHECK0(cond) do { if(!(cond)) { return 0; }} while(0)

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

// Returns a cap for the process, or 0
static cap_id run_elf_exec(const char *image, size_t size)
{
	const Elf32_Ehdr *ehdr = (const Elf32_Ehdr *)image;
	char host[] = "localhost";
	cap_id c;
	
	CHECK0((ehdr->e_ident[EI_CLASS] == ELFCLASS32)	&& /* Bits */
	      (ehdr->e_ident[EI_DATA] == ELFDATA2LSB)	&& /* Endianess */
	      (ehdr->e_ident[EI_VERSION] == EV_CURRENT)	&& /* Version */
	      (ehdr->e_machine == EM_386)		&& /* Architecture TODO: other archs? */
	      (ehdr->e_type == ET_EXEC)			&& /* Type */
	      (ehdr->e_version == EV_CURRENT));		   /* Version (again...) */
	CHECK0(ehdr->e_phentsize >= sizeof(Elf32_Phdr));
	CHECK0(ehdr->e_phoff <= size && (size_t)ehdr->e_phnum * ehdr->e_phentsize <= size - ehdr->e_phoff);
	
	c = create_process(true, host, sizeof(host));
	if(!c) {
		printf_bochs("Failed to create process\n");
		return 0;
	}
	for(unsigned int i = 0; i < ehdr->e_phnum; i++) {
		const Elf32_Phdr *phdr = (const Elf32_Phdr *)(image + ehdr->e_phoff + ehdr->e_phentsize * i);
		switch(phdr->p_type) {
		case PT_NULL:
		case PT_GNU_STACK:
		case PT_NOTE:
		case PT_PHDR:
			break;
		case PT_LOAD:
			CHECK0(load_segment(c, image, size, phdr) == 0);
			break;
		case PT_INTERP:
		case PT_DYNAMIC:
			printf_bochs("No support for dynamic sections\n");
			return 0;
		default:
			printf_bochs("Warning: unknown phdr type %i in phdr %u\n", (int)phdr->p_type, i);
			break;
		}
	}
	
	if(!process_thread_create(c, ehdr->e_entry, 0x0)) {
		printf_bochs("process_thread_create failed\n");
		return 0;
	}
	return c;
}

struct module {
	char name[24];
	const char *data;
	size_t size;
	cap_id cap; // for its process, if it could be started
};

// Tell auth about a program, and give it a cap to talk to it with
static bool add_service(cap_id auth_cap, const struct module *mod)
{
	cap_id caps[2];
	size_t nlength = strlen(mod->name);
	size_t data_length = AUTH_ROUND(sizeof(auth_add_service) + nlength + 1);
	auth_packet *ap = malloc(sizeof(auth_packet) + data_length);
	if(!ap) {
		return false;
	}
	bool ok = false;
	memset(ap, 0, sizeof(auth_packet) + data_length);
	ap->type = AUTH_ADD_SERV;
	ap->data_length = data_length;
	auth_add_service *aas = (auth_add_service *)ap->data;
	aas->nlength = nlength;
	strcpy(aas->name, mod->name);
	if(create_cap(mod->cap, caps)) {
		aas->cap = give_cap(auth_cap, caps[0]);
		ok = aas->cap && ipc_reply(auth_cap, ap, sizeof(auth_packet) + data_length);
	}
	free(ap);
	return ok;
}

void entry(void)
{
	struct module *mods = NULL;
	size_t mod_count = 0;
	char name[24];
	size_t mod_size;
	
	while(get_module_name(mod_count, name, sizeof(name), &mod_size)) { // we are finding and mapping the modules
		printf_bochs("Module: %s\n", name);
		struct module *more = realloc(mods, sizeof(struct module) * (mod_count + 1));
		if(!more) {
			printf_bochs("No memory for it\n");
			break;
		}
		mods = more;
		struct module *mod = &mods[mod_count];
		strcpy(mod->name, name);
		mod->size = mod_size;
		mod->cap = 0;
		char *data = balloc(mod_size);
		if(data && !map_module(mod_count, data, mod_size)) {
			bunalloc((pointer)data, mod_size);
			data = NULL;
		}
		if(!data) {
			printf_bochs("Couldn't map it\n");
		}
		mod->data = data;
		mod_count++;
	}
	/* Looking for runnable processes (ET_EXEC) */
	for(size_t i = 0; i < mod_count; i++) { // now load em
		struct module *mod = &mods[i];
		if(!mod->data) {
			continue;
		}
		const Elf32_Ehdr *ehdr = (const Elf32_Ehdr *)mod->data;
		if(mod->size >= sizeof(Elf32_Ehdr) && memcmp(ehdr->e_ident, "\177ELF", 4) == 0 && ehdr->e_type == ET_EXEC) {
			/* Probably an executable, run run run! */
			printf_bochs("loading %s\n", mod->name);
			mod->cap = run_elf_exec(mod->data, mod->size);
			if(!mod->cap) {
				printf_bochs("Couldn't load it\n");
			}
		} else {
			printf_bochs("%s: Not an elf\n", mod->name);
		}
		bunalloc((pointer)mod->data, mod->size);
		mod->data = NULL;
	}
	// now we find auth, and start talking to them
	cap_id auth_cap = 0;
	for(size_t i = 0; i < mod_count; i++) {
		cap_id caps[2];
		if(mods[i].cap && strcmp("auth.bin", mods[i].name) == 0 && create_cap(mods[i].cap, caps)) {
			auth_cap = caps[0];
		}
	}
	if(auth_cap) {
		// yay we have auth
		for(size_t i = 0; i < mod_count; i++) {
			if(mods[i].cap && strcmp("auth.bin", mods[i].name) != 0 && !add_service(auth_cap, &mods[i])) {
				printf_bochs("Couldn't tell auth about %s\n", mods[i].name);
			}
		}
	} else {
		printf_bochs("AUTH NOT FOUND\n");
	}
	printf_bochs("SETUP FINISHED\n");
	while(1) ; // (it can't end or sleep yet)
}
