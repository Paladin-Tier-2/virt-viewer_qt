.text
.macro port size reg
.globl __in\size
__in\size:
  movw %cx, %dx
  in %dx, %\reg
  ret
.globl __out\size
__out\size:
  movl %edx, %eax
  movw %cx, %dx
  out %\reg, %dx
  ret
.endm
port byte, al
port word, ax
port dword, eax
