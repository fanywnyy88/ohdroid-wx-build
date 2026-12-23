#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Wrap pinned DXVK tessellation modules in compute entry points."""

import argparse
import hashlib
from pathlib import Path
import re
import subprocess


FIXTURES = {
    "tesc": "84d780325a0d1a5b6fdc43b4cdf2559e0fd05d7bfe9e1413bbf59d05271a20f4",
    "tese": "0a7578deced5d9052ea6f4141c2bfc51092c513b67f1a0860a3cb0a1f112a548",
}
RESOURCE_FIXTURES = {
    "tesc": "adaf5f0478f8af1340f45e1c9f819e0fef2458b04fad6d1d7100ba75b51a2dbb",
    "tese": "2e7a95b99030129db829126131987818f9181e55cfb093a106727d43a8fabccf",
}
TRIANGLE_FIXTURES = {
    "tesc": "fcb3e2eb54f926c66219d9625d017f7502797b5c62d384b92834bc95634d669d",
    "tese": "b73810f58d5bef24d746bdad01d6c73bcc56ba6f83fd16626c733587e6425390",
}


def data_pointer(name, index):
    return f"{name} = OpAccessChain %probe_data_pointer %probe_data %probe_0 {index}"


def get_data(name, index):
    return [data_pointer(f"{name}_ptr", index), f"{name} = OpLoad %v4float {name}_ptr"]


def put_data(name, index, value):
    return [data_pointer(f"%probe_{name}_ptr", index), f"OpStore %probe_{name}_ptr {value}"]


def control(with_resources, triangle):
    hull_stride = 9 if triangle else 7
    hull_base = 256 if triangle else 16
    code = ["OpStore %vOutputControlPointId %probe_lane",
            "%probe_input = OpIMul %uint %probe_patch %probe_4",
            f"%probe_hull_offset = OpIMul %uint %probe_patch %probe_{hull_stride}",
            f"%probe_hull = OpIAdd %uint %probe_hull_offset %probe_{hull_base}"]
    for i in range(4):
        code += [f"%probe_input_{i} = OpIAdd %uint %probe_input %probe_{i}"]
        code += get_data(f"%probe_in_{i}", f"%probe_input_{i}")
        code += [f"%probe_in_xyz_{i} = OpVectorShuffle %v3float %probe_in_{i} %probe_in_{i} 0 1 2",
                 f"%probe_v0_{i} = OpAccessChain %_ptr_Input_v3float %v0 %probe_{i}",
                 f"OpStore %probe_v0_{i} %probe_in_xyz_{i}"]
    if with_resources:
        code.append("OpStore %vPrim %probe_patch")
    code += ["%probe_called = OpFunctionCall %void %main",
             "OpControlBarrier %probe_2 %probe_2 %probe_workgroup_memory",
             "%probe_control_output_ptr = OpAccessChain %_ptr_Output_v4float %oVertex %probe_lane %probe_0",
             "%probe_control = OpLoad %v4float %probe_control_output_ptr",
             "%probe_control_slot = OpIAdd %uint %probe_hull %probe_lane"]
    code += put_data("control", "%probe_control_slot", "%probe_control")
    code += ["%probe_leader = OpIEqual %bool %probe_lane %probe_0",
             "OpSelectionMerge %probe_done None",
             "OpBranchConditional %probe_leader %probe_export %probe_done", "%probe_export = OpLabel"]
    for i in range(4 if triangle else 2):
        code += [f"%probe_patch_slot_{i} = OpIAdd %uint %probe_hull %probe_{4 + i}",
                 f"%probe_patch_ptr_{i} = OpAccessChain %_ptr_Output_v4float %oPatch %probe_{i}",
                 f"%probe_patch_out_{i} = OpLoad %v4float %probe_patch_ptr_{i}"]
        code += put_data(f"patch_{i}", f"%probe_patch_slot_{i}", f"%probe_patch_out_{i}")
    code += ["%probe_factor_x_ptr = OpAccessChain %_ptr_Output_float %bTessLevelOuter %probe_0",
             "%probe_factor_y_ptr = OpAccessChain %_ptr_Output_float %bTessLevelOuter %probe_1",
             "%probe_factor_x = OpLoad %float %probe_factor_x_ptr",
             "%probe_factor_y = OpLoad %float %probe_factor_y_ptr"]
    if triangle:
        code += ["%probe_factor_z_ptr = OpAccessChain %_ptr_Output_float %bTessLevelOuter %probe_2",
                 "%probe_factor_w_ptr = OpAccessChain %_ptr_Output_float %bTessLevelInner %probe_0",
                 "%probe_factor_z = OpLoad %float %probe_factor_z_ptr",
                 "%probe_factor_w = OpLoad %float %probe_factor_w_ptr",
                 "%probe_factors = OpCompositeConstruct %v4float %probe_factor_x %probe_factor_y %probe_factor_z %probe_factor_w",
                 "%probe_factors_slot = OpIAdd %uint %probe_hull %probe_8",
                 "%probe_hull_count_ptr = OpAccessChain %probe_count_pointer %probe_counts %probe_0 %probe_0",
                 "%probe_hull_count = OpAtomicIAdd %uint %probe_hull_count_ptr %probe_2 %probe_0 %probe_1"]
    else:
        code += ["%probe_factors = OpCompositeConstruct %v4float %probe_factor_x %probe_factor_y %probe_zero %probe_zero",
                 "%probe_factors_slot = OpIAdd %uint %probe_hull %probe_6"]
    code += put_data("factors", "%probe_factors_slot", "%probe_factors")
    return code + ["OpBranch %probe_done", "%probe_done = OpLabel"]


def evaluation():
    code = ["%probe_hull_offset = OpIMul %uint %probe_patch %probe_7",
            "%probe_hull = OpIAdd %uint %probe_hull_offset %probe_16",
            "%probe_factors_slot = OpIAdd %uint %probe_hull %probe_6"]
    code += get_data("%probe_factors", "%probe_factors_slot")
    code += ["%probe_factor_x = OpCompositeExtract %float %probe_factors 0",
             "%probe_factor_y = OpCompositeExtract %float %probe_factors 1",
             "%probe_lines_match = OpFOrdEqual %bool %probe_factor_x %probe_four",
             "%probe_segments_match = OpFOrdEqual %bool %probe_factor_y %probe_four",
             "%probe_active = OpLogicalAnd %bool %probe_lines_match %probe_segments_match",
             "OpSelectionMerge %probe_done None",
             "OpBranchConditional %probe_active %probe_run %probe_done", "%probe_run = OpLabel"]
    for i in range(6):
        code += [f"%probe_slot_{i} = OpIAdd %uint %probe_hull %probe_{i}"]
        code += get_data(f"%probe_read_{i}", f"%probe_slot_{i}")
        suffix = f"%vVertex %probe_{i} %probe_0" if i < 4 else f"%vPatch %probe_{i - 4}"
        code += [f"%probe_in_{i} = OpAccessChain %_ptr_Input_v4float {suffix}",
                 f"OpStore %probe_in_{i} %probe_read_{i}"]
    code += ["%probe_point = OpUMod %uint %probe_lane %probe_5",
             "%probe_line = OpUDiv %uint %probe_lane %probe_5",
             "%probe_u = OpConvertUToF %float %probe_point",
             "%probe_v = OpConvertUToF %float %probe_line",
             "%probe_domain_x = OpFMul %float %probe_u %probe_quarter",
             "%probe_domain_y = OpFMul %float %probe_v %probe_quarter",
             "%probe_domain = OpCompositeConstruct %v3float %probe_domain_x %probe_domain_y %probe_zero",
             "OpStore %vDomain %probe_domain",
             "%probe_called = OpFunctionCall %void %main",
             "%probe_patch_base = OpIMul %uint %probe_patch %probe_20",
             "%probe_item = OpIAdd %uint %probe_patch_base %probe_lane",
             "%probe_positions_slot = OpIMul %uint %probe_item %probe_2",
             "%probe_position_slot = OpIAdd %uint %probe_40 %probe_positions_slot",
             "%probe_color_slot = OpIAdd %uint %probe_position_slot %probe_1",
             "%probe_position = OpLoad %v4float %out_position",
             "%probe_color = OpLoad %v4float %o1"]
    code += put_data("position", "%probe_position_slot", "%probe_position")
    code += put_data("color", "%probe_color_slot", "%probe_color")
    code += ["%probe_count_ptr = OpAccessChain %probe_count_pointer %probe_counts %probe_0 %probe_item",
             "%probe_count = OpAtomicIAdd %uint %probe_count_ptr %probe_2 %probe_0 %probe_1",
             "OpBranch %probe_done", "%probe_done = OpLabel"]
    return code


def triangle_evaluation():
    code = ["%probe_hull_offset = OpIMul %uint %probe_patch %probe_9",
            "%probe_hull = OpIAdd %uint %probe_hull_offset %probe_256",
            "%probe_factors_slot = OpIAdd %uint %probe_hull %probe_8"]
    code += get_data("%probe_factors", "%probe_factors_slot")
    for component in range(4):
        code += [f"%probe_factor_{component} = OpCompositeExtract %float %probe_factors {component}",
                 f"%probe_matches_{component} = OpFOrdEqual %bool %probe_factor_{component} %probe_four"]
    code += ["%probe_pair_xy = OpLogicalAnd %bool %probe_matches_0 %probe_matches_1",
             "%probe_pair_zw = OpLogicalAnd %bool %probe_matches_2 %probe_matches_3",
             "%probe_active = OpLogicalAnd %bool %probe_pair_xy %probe_pair_zw",
             "%probe_leader = OpIEqual %bool %probe_lane %probe_0",
             "OpSelectionMerge %probe_args_done None",
             "OpBranchConditional %probe_leader %probe_args_init %probe_args_done",
             "%probe_args_init = OpLabel",
             "%probe_first = OpIMul %uint %probe_patch %probe_5",
             "%probe_args = OpIAdd %uint %probe_first %probe_4",
             "%probe_index_count = OpSelect %uint %probe_active %probe_72 %probe_0",
             "%probe_vertex = OpIMul %uint %probe_patch %probe_19"]
    for i, value in enumerate(["%probe_index_count", "%probe_1", "%probe_0", "%probe_vertex", "%probe_0"]):
        code += [f"%probe_arg_{i} = OpIAdd %uint %probe_args %probe_{i}",
                 f"%probe_arg_ptr_{i} = OpAccessChain %probe_count_pointer %probe_counts %probe_0 %probe_arg_{i}",
                 f"OpStore %probe_arg_ptr_{i} {value}"]
    for i in range(3):
        code.append(f"%probe_zero_outer_{i} = OpFOrdLessThanEqual %bool %probe_factor_{i} %probe_zero")
    code += ["%probe_cull_xy = OpLogicalOr %bool %probe_zero_outer_0 %probe_zero_outer_1",
             "%probe_culled = OpLogicalOr %bool %probe_cull_xy %probe_zero_outer_2",
             "%probe_known = OpLogicalOr %bool %probe_active %probe_culled",
             "%probe_invalid = OpSelect %uint %probe_known %probe_0 %probe_1",
             "%probe_invalid_ptr = OpAccessChain %probe_count_pointer %probe_counts %probe_0 %probe_2",
             "%probe_invalid_count = OpAtomicIAdd %uint %probe_invalid_ptr %probe_2 %probe_0 %probe_invalid",
             "OpBranch %probe_args_done", "%probe_args_done = OpLabel",
             "OpSelectionMerge %probe_done None",
             "OpBranchConditional %probe_active %probe_run %probe_done", "%probe_run = OpLabel"]
    for i in range(8):
        code.append(f"%probe_slot_{i} = OpIAdd %uint %probe_hull %probe_{i}")
        code += get_data(f"%probe_read_{i}", f"%probe_slot_{i}")
        suffix = f"%vVertex %probe_{i} %probe_0" if i < 4 else f"%vPatch %probe_{i - 4}"
        code += [f"%probe_in_{i} = OpAccessChain %_ptr_Input_v4float {suffix}",
                 f"OpStore %probe_in_{i} %probe_read_{i}"]
    code += ["%probe_domain_slot = OpIAdd %uint %probe_3264 %probe_lane"]
    code += get_data("%probe_barycentric", "%probe_domain_slot")
    code += ["%probe_domain = OpVectorShuffle %v3float %probe_barycentric %probe_barycentric 0 1 2",
             "OpStore %vDomain %probe_domain",
             "%probe_called = OpFunctionCall %void %main",
             "%probe_patch_base = OpIMul %uint %probe_patch %probe_19",
             "%probe_item = OpIAdd %uint %probe_patch_base %probe_lane",
             "%probe_positions_slot = OpIMul %uint %probe_item %probe_2",
             "%probe_position_slot = OpIAdd %uint %probe_832 %probe_positions_slot",
             "%probe_color_slot = OpIAdd %uint %probe_position_slot %probe_1",
             "%probe_position = OpLoad %v4float %out_position",
             "%probe_color = OpLoad %v4float %o1"]
    code += put_data("position", "%probe_position_slot", "%probe_position")
    code += put_data("color", "%probe_color_slot", "%probe_color")
    code += ["%probe_count_ptr = OpAccessChain %probe_count_pointer %probe_counts %probe_0 %probe_1",
             "%probe_count = OpAtomicIAdd %uint %probe_count_ptr %probe_2 %probe_0 %probe_1",
             "OpBranch %probe_done", "%probe_done = OpLabel"]
    return code


def wrap(assembly, stage, with_resources, triangle):
    control_stage = stage == "tesc"
    size = 4 if control_stage else 19 if triangle else 20
    lines = assembly.splitlines()
    entry_index = next(i for i, line in enumerate(lines) if "OpEntryPoint" in line)
    original_io = lines[entry_index].split('"main"')[1].split()
    entry_io = " ".join([*original_io, "%probe_group_id", "%probe_local_index", "%probe_data", "%probe_counts"])
    lines[entry_index] = f'OpEntryPoint GLCompute %probe_main "main" {entry_io}'
    lines = [line for line in lines if not re.search(
        r"OpCapability (Tessellation|ClipDistance|CullDistance)|OpExecutionMode (?!.*SignedZeroInfNanPreserve)|"
        r"OpDecorate %\S+ (BuiltIn|Location|Patch|Invariant)", line)]
    entry_index = next(i for i, line in enumerate(lines) if "OpEntryPoint" in line)
    lines.insert(entry_index + 1, f"OpExecutionMode %probe_main LocalSize {size} 1 1")
    lines = [line.replace("OpExecutionMode %main", "OpExecutionMode %probe_main") for line in lines]
    type_index = next(i for i, line in enumerate(lines) if "OpType" in line)
    lines[type_index:type_index] = [
        "OpDecorate %probe_group_id BuiltIn WorkgroupId",
        "OpDecorate %probe_local_index BuiltIn LocalInvocationIndex",
        "OpDecorate %probe_data_array ArrayStride 16",
        "OpMemberDecorate %probe_data_block 0 Offset 0",
        "OpDecorate %probe_data_block Block",
        "OpDecorate %probe_data DescriptorSet 0",
        "OpDecorate %probe_data Binding 0",
        "OpDecorate %probe_counts_array ArrayStride 4",
        "OpMemberDecorate %probe_counts_block 0 Offset 0",
        "OpDecorate %probe_counts_block Block",
        "OpDecorate %probe_counts DescriptorSet 0",
        "OpDecorate %probe_counts Binding 1",
    ]
    output_storage = "Workgroup" if control_stage else "Private"
    lines = [re.sub(r"\b(Input|Output)\b", lambda m: "Private" if m[0] == "Input" else output_storage, line)
             if re.search(r" (OpTypePointer|OpVariable) ", line) else line for line in lines]
    if control_stage:
        lines = [line.replace("OpControlBarrier %uint_2 %uint_2 %uint_28680",
                              "OpControlBarrier %uint_2 %uint_2 %probe_workgroup_memory") for line in lines]
    index = next(i for i, line in enumerate(lines) if "OpFunction " in line)
    function_type = next(re.search(r"(%\S+) = OpTypeFunction %void$", line.strip())[1] for line in lines
                         if re.search(r"= OpTypeFunction %void$", line.strip()))
    has_bool = any("%bool = OpTypeBool" in line for line in lines)
    has_group_type = any("%v3uint = OpTypeVector %uint 3" in line for line in lines)
    lines[index:index] = [
        *([] if has_bool else ["%bool = OpTypeBool"]),
        *([] if has_group_type else ["%v3uint = OpTypeVector %uint 3"]),
        *(f"%probe_{value} = OpConstant %uint {value}" for value in
          ([*range(10), 19, 72, 256, 832, 3264] if triangle else [*range(8), 16, 20, 40])),
        "%probe_zero = OpConstant %float 0",
        "%probe_quarter = OpConstant %float 0.25",
        "%probe_four = OpConstant %float 4",
        # AcquireRelease | WorkgroupMemory | MakeAvailable | MakeVisible.
        "%probe_workgroup_memory = OpConstant %uint 24840",
        "%probe_group_pointer = OpTypePointer Input %v3uint",
        "%probe_local_pointer = OpTypePointer Input %uint",
        "%probe_data_array = OpTypeRuntimeArray %v4float",
        "%probe_data_block = OpTypeStruct %probe_data_array",
        "%probe_data_binding = OpTypePointer StorageBuffer %probe_data_block",
        "%probe_data_pointer = OpTypePointer StorageBuffer %v4float",
        "%probe_counts_array = OpTypeRuntimeArray %uint",
        "%probe_counts_block = OpTypeStruct %probe_counts_array",
        "%probe_counts_binding = OpTypePointer StorageBuffer %probe_counts_block",
        "%probe_count_pointer = OpTypePointer StorageBuffer %uint",
        "%probe_group_id = OpVariable %probe_group_pointer Input",
        "%probe_local_index = OpVariable %probe_local_pointer Input",
        "%probe_data = OpVariable %probe_data_binding StorageBuffer",
        "%probe_counts = OpVariable %probe_counts_binding StorageBuffer",
    ]
    instructions = control(with_resources, triangle) if control_stage else triangle_evaluation() if triangle else evaluation()
    lines += [f"%probe_main = OpFunction %void None {function_type}",
              "%probe_entry = OpLabel",
              "%probe_ids = OpLoad %v3uint %probe_group_id",
              "%probe_patch = OpCompositeExtract %uint %probe_ids 0",
              "%probe_lane = OpLoad %uint %probe_local_index",
              *instructions, "OpReturn", "OpFunctionEnd"]
    return "\n".join(lines) + "\n"


def build_triangle_stream_fixture(code, output):
    decorations = {
        r"(^\s*OpCapability Tessellation$)": r"\1\nOpCapability TransformFeedback",
        r"(^\s*OpEntryPoint TessellationEvaluation %main .*$)": r"\1\nOpExecutionMode %main Xfb",
        r"(^\s*OpDecorate %o1 Location 1$)":
            r"\1\nOpDecorate %o1 XfbBuffer 0\nOpDecorate %o1 XfbStride 24\nOpDecorate %o1 Offset 4",
    }
    for pattern, replacement in decorations.items():
        code, replacements = re.subn(pattern, replacement, code, flags=re.MULTILINE)
        if replacements != 1:
            raise SystemExit("unexpected tessellation evaluation interface for stream output")
    binary = output / "dxvk.tese.xfb.spv"
    subprocess.run(["spirv-as", "--target-env", "vulkan1.3", "-", "-o", str(binary)], input=code, text=True, check=True)
    subprocess.run(["spirv-val", "--target-env", "vulkan1.3", str(binary)], check=True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("input", type=Path, help="directory containing dxvk.tesc.spv and dxvk.tese.spv")
    parser.add_argument("output", type=Path)
    profile = parser.add_mutually_exclusive_group()
    profile.add_argument("--resources", action="store_true", help="use the patch dependency and uniform buffer fixture")
    profile.add_argument("--triangle", action="store_true", help="use the integer triangle workload from the 256-instance test")
    options = parser.parse_args()
    options.output.mkdir(parents=True, exist_ok=True)
    fixtures = TRIANGLE_FIXTURES if options.triangle else RESOURCE_FIXTURES if options.resources else FIXTURES
    for stage, digest in fixtures.items():
        source = options.input / f"dxvk.{stage}.spv"
        if hashlib.sha256(source.read_bytes()).hexdigest() != digest:
            raise SystemExit(f"unexpected DXVK shader: {source}")
        code = subprocess.check_output(["spirv-dis", str(source)], text=True)
        assembly = options.output / f"{stage}.comp.spvasm"
        assembly.write_text(wrap(code, stage, options.resources, options.triangle))
        binary = assembly.with_suffix(".spv")
        raw = assembly.with_suffix(".raw.spv")
        subprocess.run(["spirv-as", "--target-env", "vulkan1.3", str(assembly), "-o", str(raw)], check=True)
        subprocess.run(["spirv-opt", "--skip-validation", "--remove-duplicates", str(raw), "-o", str(binary)], check=True)
        subprocess.run(["spirv-val", "--target-env", "vulkan1.3", str(binary)], check=True)
        if options.triangle and stage == "tese":
            build_triangle_stream_fixture(code, options.output)


if __name__ == "__main__":
    main()
