dd 0x12345678 ;		# Magic
extern __executable_start
dd __executable_start ;	# Load address
extern _edata
dd _edata ;		# Text/data end
extern __bss_start
dd __bss_start ;	# BSS start
extern _end
dd _end		;	# BSS end
extern _start
dd _start	;	# Entry point
