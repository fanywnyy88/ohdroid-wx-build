/* SPDX-License-Identifier: GPL-2.0-or-later */
/* ELF wrapper for Kernarium bed988d66df0b767f0b508db6bada10fbda86707,
 * darwin/cpu/arm64/aot/aot_blob.S. The blob is position independent. */
    .section .text.uml_arm64_aot,"ax",%progbits
    .p2align 14
    .globl uml_aot_blob
    .hidden uml_aot_blob
    .type uml_aot_blob,%object
uml_aot_blob:
    .incbin UML_AOT_BLOB
    .globl uml_aot_blob_end
    .hidden uml_aot_blob_end
uml_aot_blob_end:
    .size uml_aot_blob, uml_aot_blob_end - uml_aot_blob
    .section .note.GNU-stack,"",%progbits
