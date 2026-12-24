//              ---- loader.h ----
// this source code (making up part of loader)
// is copyright 2006-2007 ScottNZ LTD, ALL RIGHTS RESERVED
// is copyright 2006-2007 Henry Harrington, ALL RIGHTS RESERVED
// this code is covered by the BGL (BFOS Global License)

#ifndef _LOADER_H
#define _LOADER_H

#include "sys/os.h"
#include "extra/elf.h"
#include "extra/libraries.h"

#define PAGE_SIZE 4096
#define PAGE_ROUND(X) (((X) + PAGE_SIZE - 1) & ~(pointer)(PAGE_SIZE - 1))

#define NO_CAP ((cap_id){ CAP_ALL })

#define MAX_SEGMENTS 8
#define FILE_MAX (128 * 1024 * 1024) // the biggest one that we'll load from a disk (a C++ compiler is 29 MB)
#define MAX_OBJECTS 16 // (a program, and the libraries that it uses)

// A program or a library
struct object {
	const char *name;
	const char *image; // the file
	size_t size;
	bool loaded; // was it loaded only for this program ? (So it's freed with it)
	pointer base; // what's added to its addresses (0 for a program)
	struct segment {
		pointer start; // where its first page goes
		size_t size; // (whole pages)
		const Elf_Phdr *phdr;
		char *data; // what goes there
		bool shared; // (and every program has the same pages)
	} segment[MAX_SEGMENTS];
	size_t segments;
	// What's in its dynamic segment (NULL or 0: there isn't one)
	const Elf_Dyn *dynamic;
	size_t dynamics;
	const char *strings;
	size_t strings_size;
	const Elf_Sym *symbols;
	size_t symbol_count;
	const u32 *hash;
	struct {
		const Elf_Reloc *list;
		size_t count;
	} relocs[2];
	// A library's constructors [0] and destructors [1]
	struct {
		pointer list;
		size_t count;
	} functions[2];
};

// object.c: find out what's in a file. false: it can't be used (and it's said why)
bool object_init(struct object *o, const char *name, const char *image, size_t size, unsigned int type);
// Where some of its memory is here (NULL: it doesn't have that)
char *object_memory(const struct object *o, pointer address, size_t size, bool *shared);
const char *object_string(const struct object *o, size_t offset);
// Get memory for the segments that don't have any yet, and put what's in the file there
bool object_load(struct object *o);
// Free what's only for this program
void object_unload(struct object *o);

// libraries.c
// One that's on the CD: it's the same for every program
bool library_add(const char *name, const char *image, size_t size);
// Get the libraries that a program (the first object) needs, and what they need. They haven't got
// their own data yet. Those that aren't on the CD can be beside the program, which is at path (NULL:
// it isn't on a disk), or on the user's :lib: mount point (disks: do they have any ?)
bool libraries_find(struct object *objects, size_t *count, const char *path, bool disks);

// link.c: fill in the addresses in a program (which is first) and its libraries
bool link_objects(struct object *objects, size_t count);
// Tell a program which constructors and destructors its libraries have, after that
bool add_functions(const struct object *objects, size_t count);

#endif
