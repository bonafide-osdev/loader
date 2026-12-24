# The program the kernel starts, which starts the others: it's linked its own
# way, as the kernel reads its header (header.s) rather than ELF's
C_CODE = loader.c object.c libraries.c link.c
ASM_CODE = header.s
CLEAN = loader.elf loader.elf.map

all: loader.bin

INSTALL_BINS = loader.bin
INSTALL_LIBS =
INSTALL_HEADERS =

CFLAGS += $(LIBC_CFLAGS)

include $(BUILD_HELPERS)/Makefile.common

# (each can need the others)
LIBS := $(STAGING)/lib/libvfs.a $(STAGING)/lib/libauth.a $(STAGING)/lib/libuser.a $(STAGING)/lib/libc.a $(shell $(GCC) -print-libgcc-file-name)

loader.elf: $(OBJECTS) $(STAGING)/lib/start.o $(LIBS) user.ld
	@echo Linking $(@)...
	$(Q)$(LD) --no-warn-rwx-segments -T user.ld -o $(@) -Map $(@).map header.o $(STAGING)/lib/start.o $(C_OBJS) --start-group $(LIBS) --end-group

loader.bin: loader.elf
	@echo Making $(@)...
	$(Q)$(OBJCOPY) -O binary $(<) $(@)
