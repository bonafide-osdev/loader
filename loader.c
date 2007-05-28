//              ---- loader.c ----
// this source code (making up part of loader)
// is copyright 2006 ScottNZ LTD, ALL RIGHTS RESERVED
// is copyright 2006 Henry Harrington, ALL RIGHTS RESERVED
// this code is covered by the BGL (BFOS Global License)

#include "sys/os.h"
#include "stdio.h"
#include "extra/elf.h"
#include "string.h"
#include "stdlib.h"
#include "extra/diag.h"
#include "auth/auth.h"
#include "devmgr/devmgr.h"

#define PAGE_SIZE 4096
#define PAGE_ROUND(X) (((X) + PAGE_SIZE - 1) & ~(size_t)(PAGE_SIZE - 1))

#define NO_CAP ((cap_id){ CAP_ALL })

#define CHECK(cond) do { if(!(cond)) { return -1; }} while(0) /* Like assert() but less fatal */
#define CHECK0(cond) do { if(!(cond)) { return NO_CAP; }} while(0)

// Give the process a copy of a segment, with its BSS (memory's 0 at first).
// Its first page can have the end of the one before in it, which is before it
// in the file too
static int load_segment(cap_id c, const char *image, size_t size, const Elf_Phdr *phdr)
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
		printf("balloc failed\n");
		return -1;
	}
	memcpy(data, image + phdr->p_offset - offset, offset + phdr->p_filesz);
	bool ok = process_map(c, phdr->p_vaddr - offset, (pointer)data, total);
	bunalloc((pointer)data, total);
	if(!ok) {
		printf("process_map failed\n");
		return -1;
	}
	return 0;
}

// Make a process for a program, which isn't started. Returns a cap for it, or NO_CAP
static cap_id load_elf_exec(const char *image, size_t size)
{
	const Elf_Ehdr *ehdr = (const Elf_Ehdr *)image;
	char host[] = "localhost";
	cap_id c;
	
	CHECK0((ehdr->e_ident[EI_CLASS] == ELFCLASS_OURS)	&& /* Bits */
	      (ehdr->e_ident[EI_DATA] == ELFDATA2LSB)	&& /* Endianess */
	      (ehdr->e_ident[EI_VERSION] == EV_CURRENT)	&& /* Version */
	      (ehdr->e_machine == EM_OURS)		&& /* Architecture */
	      (ehdr->e_type == ET_EXEC)			&& /* Type */
	      (ehdr->e_version == EV_CURRENT));		   /* Version (again...) */
	CHECK0(ehdr->e_phentsize >= sizeof(Elf_Phdr));
	CHECK0(ehdr->e_phoff <= size && (size_t)ehdr->e_phnum * ehdr->e_phentsize <= size - ehdr->e_phoff);
	
	c = create_process(true, host, sizeof(host));
	if(!c.id) {
		printf("Failed to create process\n");
		return NO_CAP;
	}
	for(unsigned int i = 0; i < ehdr->e_phnum; i++) {
		const Elf_Phdr *phdr = (const Elf_Phdr *)(image + ehdr->e_phoff + ehdr->e_phentsize * i);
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
			printf("No support for dynamic sections\n");
			return NO_CAP;
		default:
			printf("Warning: unknown phdr type %i in phdr %u\n", (int)phdr->p_type, i);
			break;
		}
	}
	return c;
}

struct module {
	char name[24];
	char type; // who to tell about it: 'a' is auth, 'd' is devmgr, and 0 is nobody
	const char *data;
	size_t size;
	cap_id cap; // for its process, if it could be loaded
	pointer entry; // where it starts
};

// A module's name can have its type after it ("vfs.bin a")
static void split_name(struct module *mod)
{
	char *space = strchr(mod->name, ' ');
	mod->type = '\0';
	if(space) {
		*space = '\0';
		mod->type = space[1];
	}
}

// Send a packet, with a cap to talk to the program with
static bool send_about(cap_id to, const struct module *mod, void *packet, size_t size)
{
	cap_id caps[2];
	return create_cap(mod->cap, caps) && ipc_reply(to, packet, size, caps, 1);
}

// Tell auth about a program
static bool add_service(cap_id auth_cap, const struct module *mod)
{
	size_t nlength = strlen(mod->name);
	size_t data_length = sizeof(auth_add_service) + nlength + 1;
	auth_packet *ap = calloc(1, sizeof(auth_packet) + data_length);
	if(!ap) {
		return false;
	}
	ap->type = AUTH_ADD_SERV;
	ap->data_length = data_length;
	auth_add_service *aas = (auth_add_service *)ap->data;
	aas->nlength = nlength;
	strcpy(aas->name, mod->name);
	bool ok = send_about(auth_cap, mod, ap, sizeof(auth_packet) + data_length);
	free(ap);
	return ok;
}

// Tell devmgr about a driver
static bool add_driver(cap_id devmgr_cap, const struct module *mod)
{
	devmgr_add_driver dad = { .header = { DEVMGR_ADD_DRIVER, sizeof(dad) - sizeof(dad.header) } };
	_Static_assert(sizeof(dad.name) >= sizeof(mod->name), "a name might not fit");
	strcpy(dad.name, mod->name);
	return send_about(devmgr_cap, mod, &dad, sizeof(dad));
}

// A cap to talk to a program with (NO_CAP if it isn't there)
static cap_id find_program(const struct module *mods, size_t mod_count, const char *name)
{
	for(size_t i = 0; i < mod_count; i++) {
		cap_id caps[2];
		if(mods[i].cap.id && strcmp(name, mods[i].name) == 0 && create_cap(mods[i].cap, caps)) {
			return caps[0];
		}
	}
	return NO_CAP;
}

// Tell someone about the programs of a type
static void tell(const struct module *mods, size_t mod_count, const char *who, char type,
	bool (*add)(cap_id, const struct module *))
{
	cap_id cap = find_program(mods, mod_count, who);
	if(!cap.id) {
		printf("%s NOT FOUND\n", who);
		return;
	}
	for(size_t i = 0; i < mod_count; i++) {
		if(mods[i].cap.id && mods[i].type == type && !add(cap, &mods[i])) {
			printf("Couldn't tell %s about %s\n", who, mods[i].name);
		}
	}
}

int main(void)
{
	struct module *mods = NULL;
	size_t mod_count = 0;
	char name[24];
	size_t mod_size;
	
	while(get_module_name(mod_count, name, sizeof(name), &mod_size)) { // we are finding and mapping the modules
		struct module *more = realloc(mods, sizeof(struct module) * (mod_count + 1));
		if(!more) {
			printf("No memory for %s\n", name);
			break;
		}
		mods = more;
		struct module *mod = &mods[mod_count];
		strcpy(mod->name, name);
		split_name(mod);
		printf("Module: %s (%c)\n", mod->name, mod->type ? mod->type : '-');
		mod->size = mod_size;
		mod->cap = NO_CAP;
		char *data = balloc(mod_size);
		if(data && !map_module(mod_count, data, mod_size)) {
			bunalloc((pointer)data, mod_size);
			data = NULL;
		}
		if(!data) {
			printf("Couldn't map it\n");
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
		const Elf_Ehdr *ehdr = (const Elf_Ehdr *)mod->data;
		if(mod->size >= sizeof(Elf_Ehdr) && memcmp(ehdr->e_ident, "\177ELF", 4) == 0 && ehdr->e_type == ET_EXEC) {
			/* Probably an executable, run run run! */
			printf("loading %s\n", mod->name);
			mod->cap = load_elf_exec(mod->data, mod->size);
			mod->entry = ehdr->e_entry;
			if(!mod->cap.id) {
				printf("Couldn't load it\n");
			}
		} else {
			printf("%s: Not an elf\n", mod->name);
		}
		bunalloc((pointer)mod->data, mod->size);
		mod->data = NULL;
	}
	// now we find auth and devmgr, and tell them what's there
	tell(mods, mod_count, "auth.bin", 'a', add_service);
	tell(mods, mod_count, "devmgr.bin", 'd', add_driver);
	// ping talks to pong, if they're both there
	cap_id ping = find_program(mods, mod_count, "ping.bin");
	cap_id pong = find_program(mods, mod_count, "pong.bin");
	char hello = 0; // (there has to be something in a message)
	if(ping.id && pong.id && !ipc_reply(ping, &hello, sizeof(hello), &pong, 1)) {
		printf("Couldn't give pong to ping\n");
	}
	printf("SETUP FINISHED\n");
	// (not until now, so that a program can't end before it's been talked about)
	for(size_t i = 0; i < mod_count; i++) {
		if(mods[i].cap.id && !process_thread_create(mods[i].cap, mods[i].entry, 0x0)) {
			printf("Couldn't start %s\n", mods[i].name);
		}
	}
	return 0;
}
