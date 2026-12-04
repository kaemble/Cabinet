#include "runner_filesystem.h"
#ifdef __linux__
#include <cerrno>
#include <fcntl.h>
#include <linux/landlock.h>
#include <stdexcept>
#include <sys/prctl.h>
#include <sys/syscall.h>
#include <system_error>
#include <unistd.h>

namespace
{
struct Descriptor
{
    int fd;
    ~Descriptor()
    {
        if (fd >= 0)
        {
            close(fd);
        }
    }
};

void fail(const char* operation)
{
    throw std::system_error(errno, std::generic_category(), operation);
}
}
#endif

void restrict_runner_filesystem(std::initializer_list<std::filesystem::path> writable_roots)
{
#ifdef __linux__
    const long abi = syscall(SYS_landlock_create_ruleset, nullptr, 0, LANDLOCK_CREATE_RULESET_VERSION);
    if (abi < 0)
    {
        fail("Cannot query Landlock ABI (filesystem sandbox requires ABI 3)");
    }
    if (abi < 3)
    {
        throw std::runtime_error("Filesystem sandbox requires Landlock ABI 3 or newer");
    }
    landlock_ruleset_attr rules{};
    rules.handled_access_fs = LANDLOCK_ACCESS_FS_WRITE_FILE | LANDLOCK_ACCESS_FS_TRUNCATE |
        LANDLOCK_ACCESS_FS_REFER | LANDLOCK_ACCESS_FS_REMOVE_FILE | LANDLOCK_ACCESS_FS_REMOVE_DIR |
        LANDLOCK_ACCESS_FS_MAKE_REG | LANDLOCK_ACCESS_FS_MAKE_DIR | LANDLOCK_ACCESS_FS_MAKE_SYM |
        LANDLOCK_ACCESS_FS_MAKE_FIFO | LANDLOCK_ACCESS_FS_MAKE_SOCK | LANDLOCK_ACCESS_FS_MAKE_CHAR |
        LANDLOCK_ACCESS_FS_MAKE_BLOCK;
    Descriptor ruleset{static_cast<int>(syscall(SYS_landlock_create_ruleset, &rules, sizeof(rules), 0))};
    if (ruleset.fd < 0)
    {
        fail("Cannot create Landlock ruleset");
    }
    for (const auto& root : writable_roots)
    {
        std::filesystem::create_directories(root);
        Descriptor directory{open(root.c_str(), O_PATH | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW)};
        if (directory.fd < 0)
        {
            throw std::system_error(errno, std::generic_category(), "Cannot open sandbox directory " + root.string());
        }
        landlock_path_beneath_attr rule{};
        rule.parent_fd = directory.fd;
        rule.allowed_access = rules.handled_access_fs;
        if (syscall(SYS_landlock_add_rule, ruleset.fd, LANDLOCK_RULE_PATH_BENEATH, &rule, 0) < 0)
        {
            fail("Cannot add Landlock directory rule");
        }
    }
    if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) < 0 || syscall(SYS_landlock_restrict_self, ruleset.fd, 0) < 0)
    {
        fail("Cannot enforce Landlock filesystem sandbox");
    }
#else
    (void)writable_roots;
#endif
}
