// SPDX-License-Identifier: GPL-2.0-or-later
#include "android_boot.hpp"
#include "boot_disks.hpp"
#include "disk_fault.hpp"
#include "shell_management.hpp"

#include <cassert>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sys/socket.h>
#include <sys/un.h>
#include <thread>

using namespace uml::ohos;

int main(int argc, char **argv)
{
    BootDiskArguments args;
    assert(BuildBootDiskArguments("/sandbox/data.img", nullptr, nullptr, args) == 0);
    assert(args.system.empty() && args.data == "ubd0d=/sandbox/data.img");
    assert(BuildBootDiskArguments("/sandbox/data.img", "/sandbox/system.img", nullptr, args) == 0);
    assert(args.system == "ubd0r=/sandbox/system.img" && args.data == "ubd1d=/sandbox/data.img");
    assert(BuildBootDiskArguments(nullptr, "/sandbox/system.img", nullptr, args) == EINVAL);
    assert(BuildBootDiskArguments("/sandbox/system.img", "/sandbox/system.img", nullptr, args) == EINVAL);
    assert(BuildBootDiskArguments("/sandbox/break,delimiter", nullptr, nullptr, args) == EINVAL);
    assert(BuildBootDiskArguments("/sandbox/data.img", nullptr, "/sandbox/scratch.img", args) == 0);
    assert(args.system == "ubd0d=/sandbox/data.img" && args.data == "ubd1d=/sandbox/scratch.img");
    assert(BuildBootDiskArguments(nullptr, nullptr, "/sandbox/scratch.img", args) == 0);
    assert(args.system.empty() && args.data == "ubd1d=/sandbox/scratch.img");
    assert(BuildBootDiskArguments("/sandbox/data.img", nullptr, "/sandbox/data.img", args) == EINVAL);
    assert(BuildBootDiskArguments("/sandbox/data.img", "/sandbox/system.img", "/sandbox/scratch.img", args) == EINVAL);
    assert(BuildBootDiskArguments("/sandbox/data.img", nullptr, "/sandbox/break,delimiter", args) == EINVAL);

    std::vector<std::string> android;
    assert(BuildAndroidArguments("init=/init ubd0r=/replace.img", android) == EINVAL);
    assert(BuildAndroidArguments("init=/init androidboot.kernarium.adb_auth=0", android) == EINVAL);
    if (argc == 2) {
        std::ifstream file(argv[1]);
        const std::string command{std::istreambuf_iterator<char>(file), {}};
        assert(BuildAndroidArguments(command.c_str(), android) == 0);
        assert(android.back() == "androidboot.kernarium.adb_tcp=0");
    }

    char directory[] = "/tmp/ulix-compat-XXXXXX";
    assert(mkdtemp(directory));
    const std::string control = std::string(directory) + "/mconsole";
    const int server = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    assert(server >= 0);
    sockaddr_un address{AF_UNIX, {}};
    std::memcpy(address.sun_path, control.c_str(), control.size() + 1);
    assert(bind(server, reinterpret_cast<sockaddr *>(&address), sizeof(address)) == 0);
    std::thread guest([&] {
        sockaddr_un client{};
        socklen_t clientSize = sizeof(client);
        struct { std::uint32_t magic, version, length; char bytes[512]; } request{};
        assert(recvfrom(server, &request, sizeof(request), 0, reinterpret_cast<sockaddr *>(&client),
            &clientSize) == sizeof(request));
        assert(request.magic == 0xcafebabe && request.version == 2);
        assert(std::string_view(request.bytes, request.length) == "winsize 31 102");
        const struct { std::uint32_t error, more, length; char bytes[8]; } reply{0, 0, 8, "resized"};
        assert(sendto(server, &reply, sizeof(reply), 0, reinterpret_cast<sockaddr *>(&client),
            clientSize) == sizeof(reply));
    });
    std::string managementReply;
    assert(RequestShellManagement(directory, "winsize 31 102", &managementReply) == 0);
    assert(managementReply == "resized");
    guest.join();
    close(server);

    std::string backing = std::string(directory) + "/disk-XXXXXX";
    std::string unrelated = std::string(directory) + "/other-XXXXXX";
    const int target = mkstemp(backing.data());
    const int other = mkstemp(unrelated.data());
    assert(target >= 0 && other >= 0 && ftruncate(target, 1024 * 1024) == 0);
    DiskWriteFault fault;
    constexpr char value = 'a';
    assert(fault.Arm(backing.c_str()) == 0);
    assert(fault.Write(other, &value, 1, DiskFaultOffset) == 1);
    assert(fault.Write(target, &value, 1, DiskFaultOffset + 1) == 1);
    assert(fault.Write(target, &value, 1, DiskFaultOffset) == -1 && errno == EIO);
    char readBack = 'z';
    assert(pread(target, &readBack, 1, DiskFaultOffset) == 1 && readBack == 0);
    assert(fault.Write(target, &value, 1, DiskFaultOffset) == 1);
    assert(pread(target, &readBack, 1, DiskFaultOffset) == 1 && readBack == value);
    close(target);
    close(other);
    std::filesystem::remove_all(directory);
    std::puts("ULIX_COMPAT_HOST_CHECK=pass");
}
