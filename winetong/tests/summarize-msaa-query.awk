# SPDX-License-Identifier: GPL-2.0-or-later
# Keep Vulkan object handles from the LunarG API dump to associate queries with draws.
function flush() {
    if (!keep || record == previous)
        return
    printf "WINETONG_D3D_MSAA_API %.240s\n", record
    previous = record
}

/^vk[[:alnum:]_]+\(/ {
    flush()
    name = $1
    sub(/\(.*/, "", name)
    keep = name ~ /^vk(CreateQueryPool|ResetQueryPool(EXT)?|Cmd(ResetQueryPool|BeginQuery|EndQuery|Draw|ExecuteCommands)|GetQueryPoolResults|QueueSubmit(2(KHR)?)?)$/
    result = ""
    if (match($0, /returns VkResult VK_[A-Z0-9_]+/))
        result = substr($0, RSTART + 17, RLENGTH - 17)
    record = name ":" (result == "" ? "" : " result=" result)
    next
}

keep && /^[[:space:]]+(queryPool|pQueryPool|queryCount|queryType|pipelineStatistics|firstQuery|query|commandBuffer|pCommandBuffers\[[0-9]+\]|vertexCount|firstVertex|flags)[[:space:]]*:/ {
    name = $1
    sub(/:$/, "", name)
    value = $0
    sub(/^[^:]+:[[:space:]]*/, "", value)
    sub(/^.* = /, "", value)
    sub(/:$/, "", value)
    record = record " " name "=" value
}

END { flush() }
