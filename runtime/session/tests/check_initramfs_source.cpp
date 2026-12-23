// SPDX-License-Identifier: GPL-2.0-or-later
/* Build-machine checks for the initramfs descriptor contract. See
 * check_initramfs_source.sh. */

#include "initramfs_source.hpp"

#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <limits>

namespace {

int checks;
int failures;

void expect(const char *name, int actual, int expected)
{
    ++checks;
    if (actual == expected) {
        std::printf("PASS %s\n", name);
        return;
    }
    ++failures;
    std::printf("FAIL %s: expected %d, got %d\n", name, expected, actual);
}

} // namespace

int main()
{
    using uml::ohos::check_initramfs_backing;
    using uml::ohos::check_initramfs_descriptor;
    constexpr std::uint64_t no_range = 0;
    constexpr std::uint64_t max = std::numeric_limits<std::uint64_t>::max();

    expect("absent descriptor accepted", check_initramfs_descriptor(-1, no_range, no_range), 0);
    expect("absent with offset rejected", check_initramfs_descriptor(-1, 1, no_range), EINVAL);
    expect("absent with length rejected", check_initramfs_descriptor(-1, no_range, 1), EINVAL);
    expect("absent with range rejected", check_initramfs_descriptor(-1, 7, 7), EINVAL);
    expect("second negative descriptor rejected", check_initramfs_descriptor(-2, no_range, no_range), EINVAL);
    expect("provided descriptor accepted", check_initramfs_descriptor(3, no_range, 4096), 0);
    expect("stdin descriptor accepted", check_initramfs_descriptor(0, no_range, 4096), 0);
    expect("provided offset accepted", check_initramfs_descriptor(3, 512, 4096), 0);
    expect("empty provided range rejected", check_initramfs_descriptor(3, no_range, no_range), EINVAL);

    expect("absent backing accepted", check_initramfs_backing(-1, no_range, no_range, false, no_range), 0);
    expect("absent backing ignores file shape", check_initramfs_backing(-1, no_range, no_range, true, 8192), 0);
    expect("regular file range accepted", check_initramfs_backing(3, no_range, 4096, true, 8192), 0);
    expect("whole regular file accepted", check_initramfs_backing(3, 4096, 4096, true, 8192), 0);
    expect("empty backing rejected", check_initramfs_backing(3, no_range, 1, true, no_range), EINVAL);
    expect("non-regular backing rejected", check_initramfs_backing(3, no_range, 1, false, 8192), EINVAL);
    expect("offset past end rejected", check_initramfs_backing(3, 8193, 1, true, 8192), EINVAL);
    expect("length past end rejected", check_initramfs_backing(3, no_range, 8193, true, 8192), EINVAL);
    expect("wrapping range rejected", check_initramfs_backing(3, 1, max, true, 8192), EINVAL);
    expect("empty provided range with backing rejected", check_initramfs_backing(3, no_range, no_range, true, 8192), EINVAL);

    if (failures) {
        std::printf("INITRAMFS_SOURCE_CHECK=fail failed=%d\n", failures);
        return 1;
    }
    std::printf("INITRAMFS_SOURCE_CHECK=pass checks=%d\n", checks);
    return 0;
}
