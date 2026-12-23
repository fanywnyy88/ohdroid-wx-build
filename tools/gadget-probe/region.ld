/* SPDX-License-Identifier: GPL-2.0-or-later */
SECTIONS
{
    .text.uml_probe : ALIGN(16384)
    {
        KEEP(*(.text.uml_probe.bank))
        KEEP(*(.text.uml_probe.cold))
    }
}
INSERT BEFORE .text;
