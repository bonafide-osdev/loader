//              ---- libraries.c ----
// this source code (making up part of loader)
// is copyright 2006-2007 ScottNZ LTD, ALL RIGHTS RESERVED
// is copyright 2006-2007 Henry Harrington, ALL RIGHTS RESERVED
// this code is covered by the BGL (BFOS Global License)

#include "stdio.h"
#include "string.h"

#include "loader.h"

// Each library has an address, which is the same in every program that uses it. So they
// can all have the same pages for what's only read
#define FIRST_ADDRESS 0x60000000

static struct object libraries[MAX_OBJECTS];
static size_t library_count = 0;
static pointer next_address = FIRST_ADDRESS;

bool library_add(const char *name, const char *image, size_t size){
	if(library_count == MAX_OBJECTS){
		printf("%s: too many libraries\n", name);
		return false;
	}
	struct object *o = &libraries[library_count];
	if(!object_init(o, name, image, size, ET_DYN)){
		return false;
	}
	if(o->dynamic == NULL){
		printf("%s: it has no symbols\n", name);
		return false;
	}
	o->base = next_address;
	for(size_t i = 0; i < o->segments; i++){
		struct segment *s = &o->segment[i];
		if(!(s->phdr->p_flags & PF_W)){
			s->shared = true;
			s->data = balloc(s->size);
			if(s->data == NULL){
				printf("%s: there's no memory for it\n", name);
				return false;
			}
			size_t offset = s->phdr->p_vaddr - s->start;
			memcpy(s->data, image + s->phdr->p_offset - offset, offset + s->phdr->p_filesz);
		}
		if(o->base + s->start + s->size > next_address){
			next_address = o->base + s->start + s->size;
		}
	}
	library_count++;
	return true;
}

const struct object *library_find(const char *name){
	for(size_t i = 0; i < library_count; i++){
		if(strcmp(libraries[i].name, name) == 0){
			return &libraries[i];
		}
	}
	return NULL;
}
