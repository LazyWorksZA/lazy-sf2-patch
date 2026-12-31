; The import slots of the two functions, defined here so that the linker does not take them from kernel32.lib.
; C++ cannot spell these names. See win7_imports.h.
.386
.model flat

extern _lazysf2_precise_time@4 : proc
extern _lazysf2_create_file2@20 : proc

public __imp__GetSystemTimePreciseAsFileTime@4
public __imp__CreateFile2@20

.const
__imp__GetSystemTimePreciseAsFileTime@4 dd _lazysf2_precise_time@4
__imp__CreateFile2@20 dd _lazysf2_create_file2@20

end
