; (what's an address is as big as one: on AMD64, the magic has room after it)
%ifidn __OUTPUT_FORMAT__, elf64
%define address dq
%else
%define address dd
%endif
dd 0x12345678 ;		# Magic
%ifidn __OUTPUT_FORMAT__, elf64
dd 0
%endif
extern __executable_start
address __executable_start ;	# Load address
extern _edata
address _edata ;		# Text/data end
extern __bss_start
address __bss_start ;	# BSS start
extern _end
address _end		;	# BSS end
extern _start
address _start	;	# Entry point
extern _data_start
address _data_start ;	# The first page that's written to (MM needs it)
