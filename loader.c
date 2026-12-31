//              ---- loader.c ----
// this source code (making up part of loader)
// is copyright 2006 Scott Parlane, ALL RIGHTS RESERVED
// is copyright 2006 Henry Harrington, ALL RIGHTS RESERVED
// this code is covered by the BGL (BFOS Global License)

#include "sys/os.h"
#include "stdio.h"
#include "extra/elf.h"
#include "string.h"
#include "stdlib.h"
#include "extra/diag.h"
#include "extra/program_io.h"
#include "auth/auth.h"
#include "loader/start.h"
#include "vfs/file.h"
#include "devmgr/devmgr.h"

#include "loader.h"

// Can a program write to any of the pages that this segment is in ? (It can share its first or last one with
// another)
static bool writable(const struct object *o, const struct segment *s){
	for(size_t i = 0; i < o->segments; i++){
		const struct segment *other = &o->segment[i];
		if((other->phdr->p_flags & PF_W) && other->start < s->start + s->size && s->start < other->start + other->size){
			return true;
		}
	}
	return false;
}

// Make a process of a program and its libraries, on this machine (0) or another one
static cap_id make_process(const struct object *objects, size_t count, u32 machine){
	char host[] = "localhost";
	if(machine != 0){
		snprintf(host, sizeof(host), "%x", (unsigned)machine);
	}
	cap_id c = create_process(machine == 0, host, sizeof(host));
	if(!c.id){
		printf("Failed to create process\n");
		return NO_CAP;
	}
	for(size_t i = 0; i < count; i++){
		for(size_t j = 0; j < objects[i].segments; j++){
			const struct segment *s = &objects[i].segment[j];
			bool written = writable(&objects[i], s);
			if(written && (s->phdr->p_flags & PF_X)){ // (it's from before lib's elf.ld kept them apart)
				printf("Warning: its code and data share a page, so it can't run on AMD64\n");
			}
			bool (*map)(cap_id, pointer, pointer, size_t) = written ? process_map : process_map_read_only;
			if(!map(c, objects[i].base + s->start, (pointer)s->data, s->size)){
				printf("process_map failed\n");
				cap_destroy(c);
				return NO_CAP;
			}
		}
	}
	return c;
}

// Make a process for a program, which isn't started. Returns a cap for it, or NO_CAP. path is where
// it is, if that's on a disk, and user: can they have libraries on disks ? end gets the first address
// after all of it. machine is where to make it
static cap_id load_elf_exec(const char *name, const char *image, size_t size, const char *path, bool user, u32 machine, pointer *end){
	static struct object objects[MAX_OBJECTS];
	size_t count = 1;
	if(!object_init(&objects[0], name, image, size, ET_EXEC)){
		return NO_CAP;
	}
	bool ok = libraries_find(objects, &count, path, user);
	for(size_t i = 0; i < count && ok; i++){
		ok = object_load(&objects[i]);
	}
	cap_id c = (ok && link_objects(objects, count) && add_functions(objects, count)) ? make_process(objects, count, machine) : NO_CAP;
	*end = 0;
	for(size_t i = 0; i < count; i++){
		for(size_t j = 0; j < objects[i].segments; j++){
			const struct segment *s = &objects[i].segment[j];
			const pointer last = objects[i].base + s->start + s->size;
			if(last > *end) *end = last;
		}
		object_unload(&objects[i]);
	}
	return c;
}

// One that ends more than this often in this long (in 100ths of a second) isn't going to work
#define MOST_RESTARTS 5
#define RESTARTS_IN 6000

struct module {
	char name[24];
	char type; // who to tell about it: 'a' is auth, 'd' is devmgr, 's' is for a shared library, and 0 is nobody
	           // ('o' is optional: it isn't started until someone asks. 'x' isn't a program, but some use it)
	u32 rights; // RIGHT_*
	const char *data;
	size_t size;
	cap_id cap; // for its process, if it could be loaded. (A driver's is kept, so that it can be ended, and
	            // nothing gets its memory until its devices have stopped)
	pointer entry; // where it starts
	bool restarts; // it's started again if it ends (as its rights say. That's for services: devmgr decides about drivers)
	u64 ended[MOST_RESTARTS]; // when it last did, in 100ths of a second (0: it hasn't)
};

// A module's name can have its type after it ("vfs.bin a"), and then what it's allowed to do ("ide.bin dh"). It has no
// type if that's a '-'
static void split_name(struct module *mod)
{
	char *space = strchr(mod->name, ' ');
	mod->type = '\0';
	mod->rights = 0;
	mod->restarts = false;
	if(!space) {
		return;
	}
	*space = '\0';
	mod->type = (space[1] == '-') ? '\0' : space[1];
	for(const char *r = space + 1; *r && *++r; ) {
		switch(*r) {
			case 'h': mod->rights |= RIGHT_HARDWARE; break;
			case 'm': mod->rights |= RIGHT_MODULES; break;
			case 'n': mod->rights |= RIGHT_MACHINES; break;
			case 'r': mod->restarts = true; break;
			default: printf("%s: there's no right called '%c'\n", mod->name, *r);
		}
	}
}

// Send a packet, with a cap to talk to the program with
static bool send_about(cap_id to, const struct module *mod, void *packet, size_t size)
{
	cap_id caps[2];
	if(!create_cap(mod->cap, caps)) {
		return false;
	}
	bool ok = ipc_reply(to, packet, size, caps, 1);
	if(!ok) {
		cap_destroy(caps[0]);
	}
	return ok;
}

// Tell auth about a program
static bool add_service(cap_id auth_cap, const struct module *mod)
{
	size_t data_length = strcspn(mod->name, "."); // ("vfs.bin" is just "vfs")
	auth_packet *ap = calloc(1, sizeof(auth_packet) + data_length);
	if(!ap) {
		return false;
	}
	ap->type = AUTH_ADD_SERV;
	ap->data_length = data_length;
	memcpy(ap->data, mod->name, data_length);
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

// Tell someone about the programs of a type. Returns the cap to talk to them with
static cap_id tell(const struct module *mods, size_t mod_count, const char *who, char type,
	bool (*add)(cap_id, const struct module *))
{
	cap_id cap = find_program(mods, mod_count, who);
	if(!cap.id) {
		printf("%s NOT FOUND\n", who);
		return cap;
	}
	for(size_t i = 0; i < mod_count; i++) {
		if(mods[i].cap.id && mods[i].type == type && !add(cap, &mods[i])) {
			printf("Couldn't tell %s about %s\n", who, mods[i].name);
		}
	}
	return cap;
}

// A program that's asked us for something, and which user it was then
struct client {
	cap_id cap;
	u32 user;
	u32 rights; // AUTH_RIGHT_*
	char *text; // what LOADER_MORE has brought for the next program that it starts
	size_t length;
};
static struct client *clients = NULL;
static size_t client_count = 0;

static void add_client(cap_id cap, u32 user, u32 rights)
{
	struct client *more = realloc(clients, sizeof(struct client) * (client_count + 1));
	if(!more) {
		printf("LOADER: no memory for a client\n");
		cap_destroy(cap);
		return;
	}
	clients = more;
	clients[client_count++] = (struct client){ .cap = cap, .user = user, .rights = rights };
}

static struct client *find_client(cap_id cap)
{
	for(size_t i = 0; i < client_count; i++) {
		if(clients[i].cap.id == cap.id) {
			return &clients[i];
		}
	}
	return NULL;
}

static void forget_text(struct client *client)
{
	free(client->text);
	client->text = NULL;
	client->length = 0;
}

static bool add_text(struct client *client, const char *text, size_t length)
{
	char *more = (length <= LOADER_TEXT_ALL - client->length) ? realloc(client->text, client->length + length) : NULL;
	if(!more) {
		forget_text(client);
		return false;
	}
	memcpy(more + client->length, text, length);
	client->text = more;
	client->length += length;
	return true;
}

// What a program's given when it starts
struct arguments {
	const char *text; // (each is ended by a 0: see loader_start's)
	size_t length;
	size_t count, variables;
	u32 pid;
	bool replaces; // (PROGRAM_REPLACES)
};

// Put its arguments in a process, at this address: see extra/program_io.h. connection is its cap for whoever
// started it, or 0, and signals the same
static bool give_arguments(cap_id process, pointer where, const struct arguments *a, u32 connection, u32 signals)
{
	const size_t strings = a->count + a->variables + 2;
	const size_t numbers = 1 + a->count + 1 + a->variables + 1 + 6 * 2 + 2;
	const size_t size = PAGE_ROUND(numbers * sizeof(pointer) + a->length);
	pointer *block = balloc(size);
	if(!block) {
		return false;
	}
	pointer *next = block, text = where + numbers * sizeof(pointer);
	memcpy(block + numbers, a->text, a->length);
	*next++ = a->count;
	size_t at = 0;
	for(size_t i = 0; i < strings; i++) {
		if(i == a->count) {
			*next++ = 0;
		}
		if(i == a->count + a->variables) { // (after those are the directory, and the files)
			*next++ = 0;
			*next++ = PROGRAM_DIRECTORY;
		}
		if(i == strings - 1) {
			if(a->text[at] == '\0') {
				break;
			}
			*next++ = PROGRAM_FILES;
		}
		*next++ = text + at;
		at += strlen(a->text + at) + 1;
	}
	*next++ = PROGRAM_ID;
	*next++ = a->pid;
	if(connection != 0) {
		*next++ = PROGRAM_CONNECTION;
		*next++ = connection;
		*next++ = PROGRAM_SIGNALS;
		*next++ = signals;
	}
	if(a->replaces) {
		*next++ = PROGRAM_REPLACES;
		*next++ = 1;
	}
	*next++ = 0;
	*next++ = 0;
	bool ok = process_map(process, where, (pointer)block, size);
	bunalloc((pointer)block, size);
	return ok;
}

// Start a program for a user, from its file. (path: where that is, if it's on a disk.) If ours isn't NULL,
// it gets a cap for the program, one for its signals (or none, if it doesn't connect), and then its process, which can be
// given to whoever asked
static bool start_file(cap_id auth_cap, const char *name, const char *data, size_t size, const char *path, u32 user, u32 machine,
	const struct arguments *arguments, bool connect, cap_id *ours)
{
	pointer end;
	const Elf_Ehdr *ehdr = (const Elf_Ehdr *)data;
	struct module mod = { .cap = load_elf_exec(name, data, size, path, true, machine, &end) };
	if(!mod.cap.id) {
		return false;
	}
	struct {
		auth_packet header;
		auth_add_program program;
	} add = { { AUTH_ADD_PROGRAM, sizeof(add.program) }, { user } };
	// (auth has to know whose it is before it can say anything)
	cap_id caps[2] = { NO_CAP, NO_CAP }, signals[2] = { NO_CAP, NO_CAP };
	const pointer block = end + PAGE_SIZE; // (with a page between them that isn't there)
	bool ok = (!connect || (create_cap(mod.cap, caps) && create_cap(mod.cap, signals)))
		&& give_arguments(mod.cap, block, arguments, caps[1].id, signals[1].id)
		&& send_about(auth_cap, &mod, &add, sizeof(add)) && process_thread_create(mod.cap, ehdr->e_entry, block);
	if(ok && ours != NULL) {
		ours[0] = caps[0];
		ours[1] = signals[0];
		ours[2] = mod.cap;
		return true;
	}
	if(caps[0].id) {
		cap_destroy(caps[0]);
	}
	if(signals[0].id) {
		cap_destroy(signals[0]);
	}
	cap_destroy(mod.cap); // (it lasts as long as its threads)
	return ok;
}

// Start one of the optional programs, or one from a disk
static bool start(const struct module *mods, size_t mod_count, cap_id auth_cap, const char *name, u32 user, u32 machine,
	const struct arguments *arguments, bool connect, cap_id *ours)
{
	const size_t length = strlen(name);
	vfs_for_user(user); // (the paths of the program, and its libraries, are theirs)
	for(size_t i = 0; i < mod_count; i++) {
		const struct module *mod = &mods[i];
		if(mod->type == 'o' && mod->data && strncmp(mod->name, name, length) == 0
		   && (mod->name[length] == '\0' || strcmp(mod->name + length, ".bin") == 0)) {
			return start_file(auth_cap, mod->name, mod->data, mod->size, NULL, user, machine, arguments, connect, ours);
		}
	}
	size_t size;
	char *data = (length > 0) ? vfs_load(name, &size, FILE_MAX) : NULL;
	if(!data) {
		return false;
	}
	bool ok = start_file(auth_cap, name, data, size, name, user, machine, arguments, connect, ours);
	bunalloc((pointer)data, size);
	return ok;
}

// Are the arguments what they say they are ?
static bool check_arguments(const struct arguments *a)
{
	size_t count = 0;
	for(size_t i = 0; i < a->length; i++) {
		count += (a->text[i] == '\0');
	}
	// (each number is checked first, as their sum could go around)
	return a->count <= a->length && a->variables <= a->length && count == a->count + a->variables + 2
		&& a->text[a->length - 1] == '\0';
}

static bool load_module(struct module *mod)
{
	const Elf_Ehdr *ehdr = (const Elf_Ehdr *)mod->data;
	pointer end; // (they aren't given anything)
	printf("loading %s\n", mod->name);
	mod->cap = load_elf_exec(mod->name, mod->data, mod->size, NULL, false, 0, &end);
	mod->entry = ehdr->e_entry;
	if(!mod->cap.id) {
		printf("Couldn't load it\n");
		return false;
	}
	if(mod->rights != 0 && !process_allow(mod->cap, mod->rights)) {
		printf("Couldn't allow it what it needs\n"); // (it finds out what that is)
	}
	return true;
}

// The driver whose process this is, or that has this name
static struct module *find_driver(struct module *mods, size_t mod_count, cap_id cap, const char *name)
{
	for(size_t i = 0; i < mod_count; i++) {
		if(mods[i].type == 'd' && mods[i].data && (name ? strcmp(mods[i].name, name) == 0 : mods[i].cap.id == cap.id)) {
			return &mods[i];
		}
	}
	return NULL;
}

// Drivers that have ended, whose devices haven't been reset since. The kernel keeps the memory that it gave them for
// those until nothing has their caps
struct ended {
	struct ended *next;
	const struct module *mod;
	cap_id cap;
};
static struct ended *all_ended;

static bool has_ended(cap_id cap)
{
	for(const struct ended *e = all_ended; e; e = e->next) {
		if(e->cap.id == cap.id) {
			return true;
		}
	}
	return false;
}

static void keep_ended(struct module *mod)
{
	struct ended *e = malloc(sizeof(*e));
	if(e) {
		*e = (struct ended){ .next = all_ended, .mod = mod, .cap = mod->cap };
		all_ended = e;
	} else {
		printf("LOADER: no memory, so %s's is never given back\n", mod->name);
	}
	mod->cap = NO_CAP;
}

static void forget_ended(const struct module *mod)
{
	for(struct ended **at = &all_ended; *at; ) {
		struct ended *e = *at;
		if(e->mod == mod) {
			*at = e->next;
			cap_destroy(e->cap);
			free(e);
		} else {
			at = &e->next;
		}
	}
}

// devmgr has decided what happens to a driver
static void driver_over(struct module *mods, size_t mod_count, cap_id devmgr_cap, devmgr_driver_over *ddo)
{
	ddo->name[sizeof(ddo->name) - 1] = '\0';
	struct module *mod = find_driver(mods, mod_count, NO_CAP, ddo->name);
	if(mod && mod->cap.id && ddo->what == devmgr_over_end) {
		process_destroy(mod->cap); // (devmgr finds out when it's ended, as it does for any other reason)
		return;
	}
	if(ddo->what == devmgr_over_unused) {
		forget_ended(mod);
		return;
	}
	if(mod && mod->cap.id) {
		process_destroy(mod->cap); // (it has ended, as far as devmgr knows)
		keep_ended(mod);
	}
	if(ddo->what != devmgr_over_again) {
		return;
	}
	if(mod && load_module(mod)) {
		// (in this order, so that devmgr knows about it first)
		if(add_driver(devmgr_cap, mod) && process_thread_create(mod->cap, mod->entry, 0x0)) {
			return;
		}
		cap_destroy(mod->cap);
		mod->cap = NO_CAP;
	}
	printf("LOADER: couldn't start '%s' again\n", ddo->name);
	if(!ipc_reply(devmgr_cap, ddo, sizeof(*ddo), NULL, 0)) {
		printf("LOADER: couldn't tell devmgr\n");
	}
}

// The service whose process this is, or that's called this, if it's one that's started again
static struct module *find_service(struct module *mods, size_t mod_count, cap_id cap, const char *name)
{
	const size_t length = name ? strlen(name) : 0;
	for(size_t i = 0; i < mod_count; i++) {
		struct module *mod = &mods[i];
		const bool same = name ? strncmp(mod->name, name, length) == 0 && strcmp(mod->name + length, ".bin") == 0 : mod->cap.id == cap.id;
		if(mod->restarts && mod->type == 'a' && mod->data && same) {
			return mod;
		}
	}
	return NULL;
}

// Has it ended too often to be any use ?
static bool too_often(struct module *mod)
{
	u64 now = 0;
	get_time(&now);
	const u64 first = mod->ended[0];
	memmove(&mod->ended[0], &mod->ended[1], sizeof(mod->ended) - sizeof(mod->ended[0]));
	mod->ended[MOST_RESTARTS - 1] = now;
	return first != 0 && now - first < RESTARTS_IN;
}

static void start_service(cap_id auth_cap, struct module *mod)
{
	if(load_module(mod)) {
		// (in this order, so that auth knows about it first)
		if(add_service(auth_cap, mod) && process_thread_create(mod->cap, mod->entry, 0x0)) {
			printf("LOADER: '%s' has been started again\n", mod->name);
			return;
		}
		cap_destroy(mod->cap);
	}
	mod->cap = NO_CAP;
	printf("LOADER: couldn't start '%s' again\n", mod->name);
}

static void service_over(cap_id auth_cap, struct module *mod)
{
	cap_destroy(mod->cap);
	mod->cap = NO_CAP;
	if(too_often(mod)) {
		printf("LOADER: '%s' won't work, so it isn't started again\n", mod->name);
	} else {
		start_service(auth_cap, mod);
	}
}

// Someone wants that, whatever it's been doing
static u32 restart_service(struct module *mods, size_t mod_count, cap_id auth_cap, const struct client *client, const char *name)
{
	struct module *mod = find_service(mods, mod_count, NO_CAP, name);
	if(client->user != 0 && !(client->rights & AUTH_RIGHT_DRIVERS)) {
		return loader_restart_not_allowed;
	}
	if(!mod) {
		return loader_restart_none;
	}
	memset(mod->ended, 0, sizeof(mod->ended));
	if(mod->cap.id != NO_CAP.id) {
		process_destroy(mod->cap); // (and we hear when it has: see service_over)
	} else {
		start_service(auth_cap, mod);
	}
	return loader_restart_ok;
}

// Start programs for whoever asks
static void serve(struct module *mods, size_t mod_count, cap_id auth_cap, cap_id devmgr_cap)
{
	u32 last_pid = 1; // (that's what started at boot)
	auth_use(auth_cap);
	while(1) {
		// (some can come while we wait for something else from auth)
		for(auth_service_cap kept; auth_kept_client(&kept); ) {
			add_client(kept.cap, kept.user, kept.rights);
		}
		union {
			auth_packet header;
			char client[sizeof(auth_packet) + sizeof(auth_service_cap)];
			loader_start start;
			loader_more more;
			loader_restart restart;
			devmgr_driver_over over;
			char space[sizeof(loader_start) + LOADER_TEXT_MAX];
		} p;
		cap_id from = { CAP_ALL }, cap = { 0 };
		size_t size = ipc_recv(&from, &p, sizeof(p), &cap, 1, true);
		struct client *client = find_client(from);
		if(size == 0) {
			if(client != NULL) {
				forget_text(client);
				*client = clients[--client_count];
			}
			struct module *service = (from.id != CAP_ALL) ? find_service(mods, mod_count, from, NULL) : NULL;
			if(service != NULL) {
				service_over(auth_cap, service);
			} else if(from.id != CAP_ALL && !find_driver(mods, mod_count, from, NULL) && !has_ended(from)) { // (devmgr says when, for those)
				cap_destroy(from); // (it's gone, but its cap is ours to free)
			}
			yield(); // (NPM's doesn't wait)
		} else if(from.id == auth_cap.id) {
			if(size == sizeof(p.client) && p.header.type == AUTH_SERVICE_CAP) {
				auth_service_cap asc;
				memcpy(&asc, p.header.data, sizeof(asc));
				add_client(asc.cap, asc.user, asc.rights);
			}
		} else if(devmgr_cap.id && from.id == devmgr_cap.id) {
			if(size == sizeof(p.over) && p.header.type == DEVMGR_DRIVER_OVER) {
				driver_over(mods, mod_count, devmgr_cap, &p.over);
			}
		} else if(client != NULL && size >= sizeof(p.header) && p.header.type == LOADER_MORE && size > sizeof(p.more)) {
			p.more.ok = add_text(client, p.more.text, size - sizeof(p.more));
			p.more.data_length = sizeof(p.more) - sizeof(auth_packet);
			if(!ipc_reply(from, &p, sizeof(p.more), NULL, 0)) {
				printf("LOADER: couldn't answer\n");
			}
		} else if(client != NULL && size == sizeof(p.restart) && p.header.type == LOADER_RESTART) {
			p.restart.name[sizeof(p.restart.name) - 1] = '\0';
			p.restart.answer = restart_service(mods, mod_count, auth_cap, client, p.restart.name);
			if(!ipc_reply(from, &p, sizeof(p.restart), NULL, 0)) {
				printf("LOADER: couldn't answer\n");
			}
		} else if(client != NULL && size >= sizeof(p.start) && p.header.type == LOADER_START && p.start.length == size - sizeof(p.start)) {
			p.start.name[sizeof(p.start.name) - 1] = '\0';
			// The console and so on can say who it's for: they've no user of their own
			u32 user = (client->user != 0) ? client->user : p.start.user;
			struct arguments a = { p.start.text, p.start.length, p.start.count, p.start.variables,
				p.start.replaces ? p.start.pid : ++last_pid, p.start.replaces };
			bool good = !a.replaces || (p.start.connect && a.pid > 0 && a.pid <= last_pid);
			if(client->length > 0) { // (the rest came first)
				good = add_text(client, p.start.text, p.start.length) && good;
				a.text = client->text;
				a.length = client->length;
			}
			good = good && check_arguments(&a);
			char *with_name = NULL;
			if(good && a.count == 0) { // (its name is the first)
				const size_t extra = strlen(p.start.name) + 1;
				with_name = malloc(extra + a.length);
				good = (with_name != NULL);
				if(good) {
					memcpy(with_name, p.start.name, extra);
					memcpy(with_name + extra, a.text, a.length);
					a.text = with_name;
					a.length += extra;
					a.count = 1;
				}
			}
			cap_id ours[3] = { NO_CAP, NO_CAP, NO_CAP };
			p.start.pid = a.pid;
			const bool connect = p.start.connect;
			p.start.ok = good && user != 0 && start(mods, mod_count, auth_cap, p.start.name, user, p.start.host, &a, connect,
				(connect || p.start.process) ? ours : NULL);
			free(with_name);
			forget_text(client);
			p.start.data_length = sizeof(p.start) - sizeof(auth_packet);
			printf("LOADER: %s '%s' for user %u%s\n", p.start.ok ? "started" : "couldn't start", p.start.name, (unsigned)user,
				p.start.host ? " on another machine" : "");
			// (its process is the last. They're all there, or that's the only one)
			const size_t count = connect ? 3 : 1, first = 3 - count;
			if(!ipc_reply(from, &p, sizeof(p.start), &ours[first], ours[2].id ? count : 0)) {
				for(size_t i = first; i < 3 && ours[2].id; i++) {
					cap_destroy(ours[i]);
				}
				printf("LOADER: couldn't answer\n");
			}
		} else {
			printf("LOADER: an unknown request 0x%x (%u bytes) from 0x%x\n", (unsigned)p.header.type, (unsigned)size, (unsigned)from.id);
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
	// The libraries, which the programs need. (Their files stay here for that)
	for(size_t i = 0; i < mod_count; i++) {
		struct module *mod = &mods[i];
		if(mod->data && mod->type == 's' && library_add(mod->name, mod->data, mod->size)) {
			printf("%s is a library\n", mod->name);
		}
	}
	/* Looking for runnable processes (ET_EXEC) */
	for(size_t i = 0; i < mod_count; i++) { // now load em
		struct module *mod = &mods[i];
		if(!mod->data || mod->type == 's' || mod->type == 'x') {
			continue;
		}
		if(mod->type == 'o') {
			printf("%s is optional\n", mod->name); // (its file stays here too)
			continue;
		}
		const Elf_Ehdr *ehdr = (const Elf_Ehdr *)mod->data;
		if(mod->size >= sizeof(Elf_Ehdr) && memcmp(ehdr->e_ident, "\177ELF", 4) == 0 && ehdr->e_type == ET_EXEC) {
			/* Probably an executable, run run run! */
			if(load_module(mod) && (mod->type == 'd' || (mod->type == 'a' && mod->restarts))) {
				continue; // (it could need starting again)
			}
		} else {
			printf("%s: Not an elf\n", mod->name);
		}
		bunalloc((pointer)mod->data, mod->size);
		mod->data = NULL;
	}
	// now we find auth and devmgr, and tell them what's there
	cap_id auth_cap = tell(mods, mod_count, "auth.bin", 'a', add_service);
	cap_id devmgr_cap = tell(mods, mod_count, "devmgr.bin", 'd', add_driver);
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
	// Nothing needs these now, other than the drivers' and those of what's started again. (The programs last as long as their threads)
	for(size_t i = 0; i < mod_count; i++) {
		if(mods[i].cap.id && mods[i].type != 'd' && !(mods[i].type == 'a' && mods[i].restarts)) {
			cap_destroy(mods[i].cap);
		}
	}
	if(!auth_cap.id) {
		return 1;
	}
	serve(mods, mod_count, auth_cap, devmgr_cap);
}
