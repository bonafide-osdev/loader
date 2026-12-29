//              ---- object.c ----
// this source code (making up part of loader)
// is copyright 2006-2007 Scott Parlane, ALL RIGHTS RESERVED
// is copyright 2006-2007 Henry Harrington, ALL RIGHTS RESERVED
// this code is covered by the BGL (BFOS Global License)

#include "stdio.h"
#include "string.h"

#include "loader.h"

#define CHECK(cond, why) do { if(!(cond)) { printf("%s: %s\n", o->name, why); return false; }} while(0)

// Some of the file, which is at an address when it's loaded
static const char *in_file(const struct object *o, pointer address, size_t size){
	for(size_t i = 0; i < o->segments; i++){
		const Elf_Phdr *phdr = o->segment[i].phdr;
		if(address >= phdr->p_vaddr && address - phdr->p_vaddr <= phdr->p_filesz
		   && size <= phdr->p_filesz - (address - phdr->p_vaddr)){
			return o->image + phdr->p_offset + (address - phdr->p_vaddr);
		}
	}
	return NULL;
}

static bool add_segment(struct object *o, const Elf_Phdr *phdr){
	size_t offset = phdr->p_vaddr % PAGE_SIZE;
	CHECK(phdr->p_offset <= o->size && phdr->p_filesz <= o->size - phdr->p_offset, "a segment isn't all there");
	CHECK(phdr->p_filesz <= phdr->p_memsz && phdr->p_memsz <= PAGE_ROUND(offset + phdr->p_memsz), "a segment has a bad size");
	CHECK(phdr->p_offset >= offset && phdr->p_offset % PAGE_SIZE == offset, "a segment isn't aligned");
	if(phdr->p_memsz == 0){
		return true;
	}
	CHECK(o->segments < MAX_SEGMENTS, "too many segments");
	struct segment *s = &o->segment[o->segments++];
	s->start = phdr->p_vaddr - offset;
	s->size = PAGE_ROUND(offset + phdr->p_memsz);
	CHECK(s->start + s->size > s->start, "a segment has a bad address");
	s->phdr = phdr;
	return true;
}

static bool read_dynamic(struct object *o, const Elf_Phdr *phdr){
	pointer hash = 0, strings = 0, symbols = 0, relocs[2] = { 0, 0 };
	size_t sizes[2] = { 0, 0 };
	o->dynamic = (const Elf_Dyn *)in_file(o, phdr->p_vaddr, phdr->p_filesz);
	CHECK(o->dynamic != NULL, "its dynamic segment isn't there");
	for(; o->dynamics < phdr->p_filesz / sizeof(Elf_Dyn) && o->dynamic[o->dynamics].d_tag != DT_NULL; o->dynamics++){
		pointer value = o->dynamic[o->dynamics].d_val;
		switch(o->dynamic[o->dynamics].d_tag){
			case DT_HASH: hash = value; break;
			case DT_STRTAB: strings = value; break;
			case DT_STRSZ: o->strings_size = value; break;
			case DT_SYMTAB: symbols = value; break;
			case DT_RELOC: relocs[0] = value; break;
			case DT_RELOCSZ: sizes[0] = value; break;
			case DT_JMPREL: relocs[1] = value; break;
			case DT_PLTRELSZ: sizes[1] = value; break;
			case DT_INIT_ARRAY: o->functions[0].list = value; break;
			case DT_INIT_ARRAYSZ: o->functions[0].count = value / sizeof(pointer); break;
			case DT_FINI_ARRAY: o->functions[1].list = value; break;
			case DT_FINI_ARRAYSZ: o->functions[1].count = value / sizeof(pointer); break;
			case DT_INIT: // (gcc hasn't used this for a long time)
				CHECK(false, "it has an old type of constructor");
			case DT_OTHER_RELOC:
			case DT_RELR:
				CHECK(false, "it has a type of relocation that we can't do");
		}
	}
	o->strings = in_file(o, strings, o->strings_size);
	CHECK(o->strings != NULL && o->strings_size > 0 && o->strings[o->strings_size - 1] == '\0', "it has no strings");
	// (the number of buckets and symbols, the buckets, and the next symbol for each one)
	o->hash = (const u32 *)in_file(o, hash, 2 * sizeof(u32));
	// (none of these can be more than the file has room for, so the sizes below fit)
	CHECK(o->hash != NULL && o->hash[0] != 0 && o->hash[0] <= o->size / sizeof(u32) && o->hash[1] <= o->size / sizeof(Elf_Sym)
		&& in_file(o, hash, (2 + (size_t)o->hash[0] + o->hash[1]) * sizeof(u32)) != NULL, "it has no hash table");
	o->symbol_count = o->hash[1];
	o->symbols = (const Elf_Sym *)in_file(o, symbols, o->symbol_count * sizeof(Elf_Sym));
	CHECK(o->symbols != NULL, "it has no symbols");
	for(int i = 0; i < 2; i++){
		o->relocs[i].count = sizes[i] / sizeof(Elf_Reloc);
		o->relocs[i].list = (const Elf_Reloc *)in_file(o, relocs[i], sizes[i]);
		CHECK(sizes[i] == 0 || o->relocs[i].list != NULL, "its relocations aren't there");
	}
	return true;
}

bool object_init(struct object *o, const char *name, const char *image, size_t size, unsigned int type){
	const Elf_Ehdr *ehdr = (const Elf_Ehdr *)image;
	*o = (struct object){ .name = name, .image = image, .size = size };
	CHECK(size >= sizeof(Elf_Ehdr)
		&& ehdr->e_ident[EI_CLASS] == ELFCLASS_OURS	/* Bits */
		&& ehdr->e_ident[EI_DATA] == ELFDATA2LSB	/* Endianess */
		&& ehdr->e_ident[EI_VERSION] == EV_CURRENT	/* Version */
		&& ehdr->e_machine == EM_OURS			/* Architecture */
		&& ehdr->e_type == type				/* Type */
		&& ehdr->e_version == EV_CURRENT		/* Version (again...) */
		&& ehdr->e_phentsize >= sizeof(Elf_Phdr)
		&& ehdr->e_phoff <= size && (size_t)ehdr->e_phnum * ehdr->e_phentsize <= size - ehdr->e_phoff,
		"it isn't for this machine");
	const Elf_Phdr *dynamic = NULL;
	for(unsigned int i = 0; i < ehdr->e_phnum; i++){
		const Elf_Phdr *phdr = (const Elf_Phdr *)(image + ehdr->e_phoff + ehdr->e_phentsize * i);
		switch(phdr->p_type){
			case PT_NULL:
			case PT_GNU_STACK:
			case PT_NOTE:
			case PT_PHDR:
			case PT_GNU_EH_FRAME:
			case PT_GNU_RELRO:
			case PT_GNU_PROPERTY:
				break;
			case PT_LOAD:
				if(!add_segment(o, phdr)) return false;
				break;
			case PT_DYNAMIC:
				dynamic = phdr;
				break;
			case PT_INTERP:
				CHECK(false, "it isn't for BFOS");
			case PT_TLS:
				CHECK(false, "it has variables for each thread, which we can't do");
			default:
				printf("Warning: unknown phdr type %i in phdr %u\n", (int)phdr->p_type, i);
				break;
		}
	}
	return dynamic == NULL || read_dynamic(o, dynamic);
}

const char *object_string(const struct object *o, size_t offset){
	return (offset < o->strings_size) ? o->strings + offset : "?";
}

char *object_memory(const struct object *o, pointer address, size_t size, bool *shared){
	for(size_t i = 0; i < o->segments; i++){
		const struct segment *s = &o->segment[i];
		pointer offset = address - s->phdr->p_vaddr;
		// (not just in its pages: the first can have the end of the segment before in it)
		if(address >= s->phdr->p_vaddr && offset <= s->phdr->p_memsz && size <= s->phdr->p_memsz - offset){
			if(shared != NULL) *shared = s->shared;
			return s->data + (address - s->start);
		}
	}
	return NULL;
}

bool object_load(struct object *o){
	for(size_t i = 0; i < o->segments; i++){
		struct segment *s = &o->segment[i];
		if(s->data != NULL){
			continue;
		}
		s->data = balloc(s->size); // (it's all 0s, which is what a BSS needs)
		CHECK(s->data != NULL, "there's no memory for it");
		// Its first page can have the end of the one before in it, which is before it
		// in the file too
		size_t offset = s->phdr->p_vaddr - s->start;
		memcpy(s->data, o->image + s->phdr->p_offset - offset, offset + s->phdr->p_filesz);
	}
	return true;
}

void object_unload(struct object *o){
	for(size_t i = 0; i < o->segments; i++){
		struct segment *s = &o->segment[i];
		if(s->data != NULL && !s->shared){
			bunalloc((pointer)s->data, s->size);
			s->data = NULL;
		}
	}
	if(o->loaded){
		bunalloc((pointer)o->image, o->size);
		o->loaded = false;
	}
}
