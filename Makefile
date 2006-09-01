# The program the kernel starts, which starts the others: it's linked its own
# way, as the kernel reads its header (header.s) rather than ELF's
C_CODE = loader.c
ASM_CODE = header.s
CLEAN = loader.elf loader.elf.map

all: loader.bin

INSTALL_BINS = loader.bin
INSTALL_LIBS =
INSTALL_HEADERS =

CFLAGS += -I$(STAGING)/include

include $(BUILD_HELPERS)/Makefile.common

LIBGCC := $(shell $(GCC) -print-libgcc-file-name)

loader.elf: $(OBJECTS) $(STAGING)/lib/start.o $(STAGING)/lib/libuser.a $(STAGING)/lib/libbfos.a user.ld
	@echo Linking $(@)...
	$(Q)$(LD) --no-warn-rwx-segments -T user.ld -o $(@) -Map $(@).map header.o $(STAGING)/lib/start.o loader.o $(STAGING)/lib/libuser.a $(STAGING)/lib/libbfos.a $(LIBGCC)

loader.bin: loader.elf
	@echo Making $(@)...
	$(Q)$(OBJCOPY) -O binary $(<) $(@)
