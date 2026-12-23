# SPDX-License-Identifier: GPL-2.0-or-later

# The strace file covers the application and its threads. A thread's text
# mappings may be recorded under its creator's TID. Report each distinct
# file mapping that contains the first faulting PC.
function hex(text,    value, i, digit) {
    sub(/^0x/, "", text)
    text = tolower(text)
    value = 0
    for (i = 1; i <= length(text); ++i) {
        digit = index("0123456789abcdef", substr(text, i, 1)) - 1
        if (digit < 0) return -1
        value = 16 * value + digit
    }
    return value
}

/ mmap\(/ && /PROT_EXEC/ && /<\/[^>]+>/ && / = 0x[0-9a-f]+$/ {
    address = hex($NF)
    arguments = substr($0, index($0, "mmap(") + 5)
    if (split(arguments, fields, ", ") < 6) next
    if (!match(fields[5], /<\/[^>]+>/)) next
    path = substr(fields[5], RSTART + 1, RLENGTH - 2)
    offset = fields[6]
    sub(/\).*/, "", offset)
    key = address SUBSEP path SUBSEP offset
    start[key] = address
    finish[key] = address + fields[2]
    files[key] = path
    file_offset[key] = hex(offset)
}

!found && / --- SIG(SEGV|ILL) / && $2 ~ /^\[[0-9a-f]+\]$/ {
    pc = hex(substr($2, 2, length($2) - 2))
    if (pc <= 0) next
    found = 1
    for (key in files) {
        if (start[key] <= pc && pc < finish[key]) {
            # POSIX awk %x often narrows to 32 bits. File offsets are small.
            printf "WINETONG_D3D9_FAULT_MODULE ip=%s file_offset=0x%x module=%s\n", \
                $2, pc - start[key] + file_offset[key], files[key]
            matched = 1
        }
    }
    if (!matched) printf "WINETONG_D3D9_FAULT_MODULE ip=%s module=unknown\n", $2
}
