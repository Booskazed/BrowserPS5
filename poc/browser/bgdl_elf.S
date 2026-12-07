/* Copyright (C) 2026 BrowserPS5 contributors. GPL-3.0-or-later.

   bgdl.elf (../bgdl/main.c) inside the app (BrowserPS5 RN): the browser sends it to the console's payload loader
   as it leaves with downloads running (main.cpp, bgdl_hand_over()), and they go on without it. */

	.section .rodata
	.balign 16
	.global bgdl_elf
	.type bgdl_elf, @object
bgdl_elf:
	.incbin "bgdl.elf"
	.global bgdl_elf_end
bgdl_elf_end:
	.size bgdl_elf, . - bgdl_elf
