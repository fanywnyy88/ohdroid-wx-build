/* SPDX-License-Identifier: GPL-2.0-or-later */
SECTIONS
{
    .text.uml_x86_gadgets : ALIGN(16384)
    {
        KEEP(*(.text.uml_gadget.__x86_bank))
        KEEP(*(.text.uml_gadget.__x86_cold))
    }
}
INSERT BEFORE .text;
