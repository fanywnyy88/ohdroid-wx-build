/* SPDX-License-Identifier: GPL-2.0-or-later */
SECTIONS
{
    .text.uml_arm64_gadgets : ALIGN(16384)
    {
        KEEP(*(.text.uml_gadget.__a64_bank))
        KEEP(*(.text.uml_gadget.__a64_forward))
        KEEP(*(.text.uml_gadget.__a64_vforward))
        KEEP(*(.text.uml_gadget.__a64_cold))
        KEEP(*(.text.uml_gadget.__a64_afp))
        KEEP(*(.text.uml_gadget.__a64_veneer))
        KEEP(*(.text.uml_gadget.__a32_bank))
        KEEP(*(.text.uml_gadget.__a32_cold))
        KEEP(*(.text.uml_gadget.__a32_veneer))
        KEEP(*(.text.uml_gadget.__a64_runs))
    }
}
INSERT BEFORE .text;
