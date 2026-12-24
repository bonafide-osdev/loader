//              ---- libraries.c ----
// this source code (making up part of loader)
// is copyright 2006-2007 ScottNZ LTD, ALL RIGHTS RESERVED
// is copyright 2006-2007 Henry Harrington, ALL RIGHTS RESERVED
// this code is covered by the BGL (BFOS Global License)

#include "stdio.h"
#include "string.h"
#include "vfs/file.h"

#include "loader.h"

// Each library has an address, which is the same in every program that uses it. So they
// can all have the same pages for what's only read
#define FIRST_ADDRESS 0x60000000
#define LAST_ADDRESS 0xA0000000

static struct object libraries[MAX_OBJECTS];
static size_t library_count = 0;
static pointer next_address = FIRST_ADDRESS;

// Give a library the next address
static bool place(struct object *o, pointer *next){
	size_t end = 0;
	for(size_t i = 0; i < o->segments; i++){
		const struct segment *s = &o->segment[i];
		end = (s->start + s->size > end) ? s->start + s->size : end;
	}
	if(end > LAST_ADDRESS - *next){
		printf("%s: it's too big\n", o->name);
		return false;
	}
	o->base = *next;
	*next += end;
	return true;
}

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
	if(!place(o, &next_address)){
		return false;
	}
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
	}
	library_count++;
	return true;
}

static const struct object *find_on_cd(const char *name){
	for(size_t i = 0; i < library_count; i++){
		if(strcmp(libraries[i].name, name) == 0){
			return &libraries[i];
		}
	}
	return NULL;
}

// Load one from a directory (which ends with a '/', if it isn't empty). false: it isn't there, or can't be used
static bool load_from(struct object *o, const char *name, const char *directory, size_t length){
	char path[VFS_PATH_MAX];
	size_t size;
	if(length + strlen(name) >= sizeof(path)){
		return false;
	}
	memcpy(path, directory, length);
	strcpy(&path[length], name);
	const char *image = vfs_load(path, &size, FILE_MAX);
	if(image == NULL){
		return false;
	}
	if(object_init(o, name, image, size, ET_DYN)){
		o->loaded = true;
		if(o->dynamic != NULL){
			return true;
		}
		printf("%s: it has no symbols\n", name);
	}
	bunalloc((pointer)image, size);
	return false;
}

// These are after those from the CD, in this program. (No other has the same pages, as the file could
// have changed since then)
static bool load_from_disk(struct object *o, const char *name, const char *path, pointer *next){
	static const char shared[] = "/lib/";
	if(strchr(name, '/') != NULL){
		return false;
	}
	const char *end = (path != NULL) ? strrchr(path, '/') : NULL;
	if(!(end != NULL && load_from(o, name, path, end + 1 - path)) && !load_from(o, name, shared, strlen(shared))){
		return false;
	}
	if(!place(o, next)){
		object_unload(o);
		return false;
	}
	return true;
}

static bool have(const struct object *objects, size_t count, const char *name){
	for(size_t i = 1; i < count; i++){
		if(strcmp(objects[i].name, name) == 0){
			return true;
		}
	}
	return false;
}

bool libraries_find(struct object *objects, size_t *count, const char *path, bool disks){
	pointer next = next_address;
	for(size_t i = 0; i < *count; i++){
		for(size_t d = 0; d < objects[i].dynamics; d++){
			if(objects[i].dynamic[d].d_tag != DT_NEEDED){
				continue;
			}
			const char *name = object_string(&objects[i], objects[i].dynamic[d].d_val);
			if(have(objects, *count, name)){
				continue;
			}
			if(*count == MAX_OBJECTS){
				printf("%s: it needs %s, which is one too many\n", objects[i].name, name);
				return false;
			}
			const struct object *library = find_on_cd(name);
			if(library != NULL){
				objects[*count] = *library;
			}else if(!disks || !load_from_disk(&objects[*count], name, path, &next)){
				printf("%s: it needs %s, which isn't here\n", objects[i].name, name);
				return false;
			}
			(*count)++;
		}
	}
	return true;
}
