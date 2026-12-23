/* SPDX-License-Identifier: GPL-2.0-or-later */
	.section .text.uml_probe.bank,"ax",%progbits
	.p2align 14
	.space 48
	.globl uml_probe_bank
	.hidden uml_probe_bank
	.type uml_probe_bank,%function
uml_probe_bank:
	b uml_probe_cold
	.size uml_probe_bank, . - uml_probe_bank

	.section .text.uml_probe.cold,"ax",%progbits
	.p2align 6
	.space 4
uml_probe_cold:
	b uml_probe_helper
	.hidden uml_probe_helper

	.section .data.rel.ro.uml_probe_table,"aw",%progbits
	.p2align 3
	.globl uml_probe_entry
	.hidden uml_probe_entry
	.type uml_probe_entry,%object
uml_probe_entry:
	.xword uml_probe_bank
	.size uml_probe_entry, . - uml_probe_entry

	.text
	.arch_extension lse
	.globl uml_probe_casp
	.hidden uml_probe_casp
	.type uml_probe_casp,%function
uml_probe_casp:
	mov x2, #11
	mov x3, #22
	mov x4, #33
	mov x5, #44
	caspal x2, x3, x4, x5, [x0]
	ret
	.size uml_probe_casp, . - uml_probe_casp

	.section .note.GNU-stack,"",%progbits
