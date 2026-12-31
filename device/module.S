.section .rodata.nxb_module, "a", %progbits
.balign 16
.global nxb_module
.global nxb_module_end
nxb_module:
.incbin "build/exefs.nsp"
nxb_module_end:
