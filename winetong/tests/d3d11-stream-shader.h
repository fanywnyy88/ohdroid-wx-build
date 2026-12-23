/* SPDX-License-Identifier: LGPL-2.1-or-later */
/*
 * Copyright 2008 Henri Verbeet for CodeWeavers
 * Copyright 2015 Józef Kucia for CodeWeavers
 *
 * This library is free software; you can redistribute it and/or
 * modify it under the terms of the GNU Lesser General Public
 * License as published by the Free Software Foundation; either
 * version 2.1 of the License, or (at your option) any later version.
 *
 * This library is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * Lesser General Public License for more details.
 *
 * You should have received a copy of the GNU Lesser General Public
 * License along with this library; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin St, Fifth Floor, Boston, MA 02110-1301, USA
 */

/*
 * Wine b073859675060c9211fcbccfd90e4e87520dc2c2, dlls/d3d11/tests/d3d11.c
 * test_index_buffer_offset gs_code. The shader appends input[0] and restarts
 * a point strip, passing SV_POSITION and ATTRIB through unchanged.
 */
static const DWORD stream_geometry_shader[] = {
    0x43425844, 0x3d1dc497, 0xdf450406, 0x284ab03b, 0xa4ec0fd6, 0x00000001,
    0x00000170, 0x00000003, 0x0000002c, 0x00000080, 0x000000d4, 0x4e475349,
    0x0000004c, 0x00000002, 0x00000008, 0x00000038, 0x00000000, 0x00000001,
    0x00000003, 0x00000000, 0x00000f0f, 0x00000044, 0x00000000, 0x00000000,
    0x00000003, 0x00000001, 0x00000f0f, 0x505f5653, 0x5449534f, 0x004e4f49,
    0x52545441, 0xab004249, 0x4e47534f, 0x0000004c, 0x00000002, 0x00000008,
    0x00000038, 0x00000000, 0x00000001, 0x00000003, 0x00000000, 0x0000000f,
    0x00000044, 0x00000000, 0x00000000, 0x00000003, 0x00000001, 0x0000000f,
    0x505f5653, 0x5449534f, 0x004e4f49, 0x52545441, 0xab004249, 0x52444853,
    0x00000094, 0x00020040, 0x00000025, 0x05000061, 0x002010f2, 0x00000001,
    0x00000000, 0x00000001, 0x0400005f, 0x002010f2, 0x00000001, 0x00000001,
    0x0100085d, 0x0100085c, 0x04000067, 0x001020f2, 0x00000000, 0x00000001,
    0x03000065, 0x001020f2, 0x00000001, 0x0200005e, 0x00000001, 0x06000036,
    0x001020f2, 0x00000000, 0x00201e46, 0x00000000, 0x00000000, 0x06000036,
    0x001020f2, 0x00000001, 0x00201e46, 0x00000000, 0x00000001, 0x01000013,
    0x01000009, 0x0100003e,
};
