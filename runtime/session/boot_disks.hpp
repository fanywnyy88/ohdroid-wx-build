// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <cerrno>
#include <cstring>
#include <string>

namespace uml::ohos {

struct BootDiskArguments {
    std::string system;
    std::string data;
};

inline int BuildBootDiskArguments(const char *writable, const char *readOnly,
    const char *scratch, BootDiskArguments &out)
{
    const auto valid = [](const char *path) {
        return !path || (*path == '/' && !std::strpbrk(path, ",: \t\n\r"));
    };
    if (!valid(writable) || !valid(readOnly) || !valid(scratch) ||
        (readOnly && (!writable || std::strcmp(readOnly, writable) == 0)) ||
        (scratch && (readOnly || (writable && std::strcmp(writable, scratch) == 0))))
        return EINVAL;
    if (scratch) {
        out.system = writable ? std::string("ubd0d=") + writable : std::string{};
        out.data = std::string("ubd1d=") + scratch;
        return 0;
    }
    out.system = readOnly ? std::string("ubd0r=") + readOnly : std::string{};
    out.data = writable ? std::string(readOnly ? "ubd1d=" : "ubd0d=") + writable : std::string{};
    return 0;
}

} // namespace uml::ohos
