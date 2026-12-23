# SPDX-License-Identifier: GPL-2.0-or-later

function report(    name, found, unknown, missing, count, list) {
    if (!creating)
        return
    for (name in requested) {
        if (name in reported) {
            found++
            if (!reported[name]) {
                missing++
                printf "WINETONG_VK_UNREPORTED %s requested=1 reported=0\n", name
            }
        } else {
            unknown++
        }
        list = list (list ? "," : "") name
        count++
        if (length(list) >= 350) {
            printf "WINETONG_VK_REQUESTED %s\n", list
            list = ""
        }
    }
    if (list)
        printf "WINETONG_VK_REQUESTED %s\n", list
    printf "WINETONG_VK_CREATE_FEATURES requested=%d observed=%d missing=%d unqueried=%d %s\n", \
        count, found, missing, unknown, result
    delete requested
    calls++
}

/^vk[A-Z][A-Za-z0-9_]*\(/ {
    report()
    querying = $0 ~ /^vkGetPhysicalDeviceFeatures(2(KHR)?)?\(/
    creating = $0 ~ /^vkCreateDevice\(/
    if (creating) {
        result = $0
        sub(/^.* returns /, "", result)
        sub(/:$/, "", result)
    }
}

/^[[:space:]]*[A-Za-z][A-Za-z0-9_]*:[[:space:]]+VkBool32 = [01][[:space:]]*$/ && (querying || creating) {
    name = $1
    sub(/:$/, "", name)
    if (querying)
        reported[name] = $NF + 0
    else if ($NF == 1)
        requested[name] = 1
}

END {
    report()
    if (!calls)
        print "WINETONG_VK_CREATE_NOT_CAPTURED"
}
