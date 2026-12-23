/* SPDX-License-Identifier: GPL-2.0-or-later */
	.section .rodata.uml_a64_check,"a",%progbits
	.p2align 2

	.macro label name
	.globl uml_a64_check_\name
	.hidden uml_a64_check_\name
uml_a64_check_\name:
	.endm

	label begin
	ldr x4, [x1]
	add x0, x4, #7
	cbnz x2, 1f
	mov x0, #0xbad
1:
	label store
	str x0, [x5]
	svc #0

	label fp
	fmov d0, x0
	fadd d0, d0, d0
	fmov x0, d0
	svc #0

	label exclusive
	ldxr x8, [x6]
	b 2f
2:
	add x8, x8, #1
	stxr w10, x8, [x6]
	cbnz w10, uml_a64_check_exclusive
	ldr x0, [x6]
	svc #0

	label sme
	.inst 0xd503437f // SMSTART SM
	svc #0

	label value
	mov x0, #11
	svc #0
	label end

	label alternate
	mov x0, #17
	svc #0
	label alternate_end

	label replacement
	mov x0, #29

	.section .note.GNU-stack,"",%progbits
