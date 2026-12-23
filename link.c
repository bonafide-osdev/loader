//              ---- link.c ----
// this source code (making up part of loader)
// is copyright 2006-2007 ScottNZ LTD, ALL RIGHTS RESERVED
// is copyright 2006-2007 Henry Harrington, ALL RIGHTS RESERVED
// this code is covered by the BGL (BFOS Global License)

#include "stdio.h"
#include "string.h"

#include "loader.h"

#ifdef __x86_64__
#define R_NONE R_X86_64_NONE
#define R_ADDRESS R_X86_64_64
#define R_COPY R_X86_64_COPY
#define R_GLOB_DAT R_X86_64_GLOB_DAT
#define R_JMP_SLOT R_X86_64_JUMP_SLOT
#define R_RELATIVE R_X86_64_RELATIVE
#define ADDEND(reloc, place) ((pointer)(reloc)->r_addend)
#else
#define R_NONE R_386_NONE
#define R_ADDRESS R_386_32
#define R_COPY R_386_COPY
#define R_GLOB_DAT R_386_GLOB_DAT
#define R_JMP_SLOT R_386_JMP_SLOT
#define R_RELATIVE R_386_RELATIVE
#define ADDEND(reloc, place) (*(place))
#endif

static u32 hash_name(const char *name){
	u32 hash = 0;
	for(; *name != '\0'; name++){
		hash = (hash << 4) + (u8)*name;
		hash ^= (hash >> 24) & 0xF0;
		hash &= 0x0FFFFFFF;
	}
	return hash;
}

static pointer address_of(const struct object *o, const Elf_Sym *symbol){
	return (symbol->st_shndx == SHN_ABS) ? symbol->st_value : o->base + symbol->st_value;
}

// Find what has a symbol: it's the first object with it, so a program can have its own
// version of what's in a library. A program that uses a function's address has one of its
// own for it, which everything has to use, unless it's only to call it (call).
static const Elf_Sym *find_symbol(const struct object *objects, size_t first, size_t count, const char *name, bool call,
	const struct object **from){
	u32 hash = hash_name(name);
	for(size_t i = first; i < count; i++){
		const struct object *o = &objects[i];
		if(o->dynamic == NULL){
			continue;
		}
		const u32 *buckets = o->hash + 2, *next = buckets + o->hash[0];
		size_t steps = 0;
		for(u32 n = buckets[hash % o->hash[0]]; n != 0 && n < o->symbol_count && steps < o->symbol_count; n = next[n], steps++){
			const Elf_Sym *symbol = &o->symbols[n];
			bool here = symbol->st_shndx != SHN_UNDEF || (i == 0 && !call && symbol->st_value != 0);
			if(here && ELF_ST_BIND(symbol->st_info) != STB_LOCAL && strcmp(object_string(o, symbol->st_name), name) == 0){
				*from = o;
				return symbol;
			}
		}
	}
	return NULL;
}

static bool relocate(const struct object *objects, size_t count, const struct object *o, const Elf_Reloc *reloc, bool copies){
	u32 type = ELF_R_TYPE(reloc->r_info), n = ELF_R_SYM(reloc->r_info);
	if(type == R_NONE || (type == R_COPY) != copies){
		return true; // (not this time)
	}
	const Elf_Sym *symbol = (n < o->symbol_count) ? &o->symbols[n] : NULL;
	bool shared = false;
	pointer *place = (pointer *)object_memory(o, reloc->r_offset, sizeof(pointer), &shared);
	if(symbol == NULL || place == NULL || shared){
		printf("%s: a bad relocation at 0x%lx\n", o->name, (unsigned long)reloc->r_offset);
		return false;
	}
	if(type == R_RELATIVE){
		*place = o->base + ADDEND(reloc, place);
		return true;
	}
	const char *name = object_string(o, symbol->st_name);
	const struct object *from = o;
	const Elf_Sym *found = symbol;
	if(ELF_ST_BIND(symbol->st_info) != STB_LOCAL){
		found = find_symbol(objects, copies ? 1 : 0, count, name, type == R_JMP_SLOT, &from);
	}
	if(found == NULL && ELF_ST_BIND(symbol->st_info) != STB_WEAK){
		printf("%s: there's no '%s' in what it uses\n", o->name, name);
		return false;
	}
	pointer value = (found == NULL) ? 0 : address_of(from, found);
	switch(type){
		case R_ADDRESS:
			*place = value + ADDEND(reloc, place);
			return true;
		case R_GLOB_DAT:
		case R_JMP_SLOT:
			*place = value;
			return true;
#ifndef __x86_64__
		case R_386_PC32:
			*place = value + *place - (o->base + reloc->r_offset);
			return true;
#endif
		case R_COPY: { // the program has a library's variable: everything uses that one
			const char *start = (found == NULL) ? NULL : object_memory(from, found->st_value, symbol->st_size, NULL);
			char *to = object_memory(o, reloc->r_offset, symbol->st_size, NULL);
			if(start != NULL && to != NULL && found->st_size == symbol->st_size){
				memcpy(to, start, symbol->st_size);
				return true;
			}
			printf("%s: '%s' isn't the same size in %s\n", o->name, name, from->name);
			return false;
		}
	}
	printf("%s: can't do relocations of type %u ('%s')\n", o->name, (unsigned)type, name);
	return false;
}

bool link_objects(struct object *objects, size_t count){
	bool ok = true;
	// (what's copied from a library has to have its addresses first)
	for(int copies = 0; copies <= 1; copies++){
		for(size_t i = 0; i < count; i++){
			const struct object *o = &objects[i];
			for(int list = 0; list < 2; list++){
				for(size_t r = 0; r < o->relocs[list].count; r++){
					ok = relocate(objects, count, o, &o->relocs[list].list[r], copies) && ok;
				}
			}
		}
	}
	return ok;
}

static bool needs(const struct object *o, const struct object *library){
	for(size_t d = 0; d < o->dynamics; d++){
		if(o->dynamic[d].d_tag == DT_NEEDED && strcmp(object_string(o, o->dynamic[d].d_val), library->name) == 0){
			return true;
		}
	}
	return false;
}

bool add_functions(const struct object *objects, size_t count){
	const struct object *from = NULL;
	const Elf_Sym *symbol = find_symbol(objects, 0, count, "__libraries", false, &from);
	struct __library *list = NULL;
	if(symbol != NULL && symbol->st_size == sizeof(struct __library) * __MAX_LIBRARIES){
		list = (struct __library *)object_memory(from, symbol->st_value, symbol->st_size, NULL);
	}
	bool done[MAX_OBJECTS] = { true }; // (the program calls its own)
	size_t used = 0;
	for(size_t left = count - 1; left > 0; left--){
		// The next is one that doesn't need any of the others. If they all do, they
		// need each other, and it's any of them
		size_t next = 0;
		bool ready = false;
		for(size_t i = 1; i < count && !ready; i++){
			if(done[i]){
				continue;
			}
			next = i;
			ready = true;
			for(size_t j = 1; j < count && ready; j++){
				ready = done[j] || j == i || !needs(&objects[i], &objects[j]);
			}
		}
		done[next] = true;
		const struct object *o = &objects[next];
		if(o->functions[0].count == 0 && o->functions[1].count == 0){
			continue;
		}
		if(list == NULL || used == __MAX_LIBRARIES){
			printf("%s: there's nowhere to put %s's constructors\n", objects[0].name, o->name);
			return false;
		}
		list[used++] = (struct __library){
			.constructors = (const __library_function *)(o->base + o->functions[0].list),
			.constructor_count = o->functions[0].count,
			.destructors = (const __library_function *)(o->base + o->functions[1].list),
			.destructor_count = o->functions[1].count,
		};
	}
	return true;
}
