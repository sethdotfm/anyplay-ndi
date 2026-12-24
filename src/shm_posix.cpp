#include "shm.h"

#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <fstream>
#include <mutex>
#include <random>
#include <set>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

// AnyPlay ends a helper with SIGKILL, and then a POSIX name and its memory stay until the next
// restart of the computer. macOS cannot list the names, so each helper writes its names to a
// file in the temporary folder, and the next helper removes those of dead processes.

namespace {

constexpr const char* kNamePrefix = "/apndi-";
constexpr const char* kFilePrefix = "anyplay-ndi-";
constexpr const char* kFileSuffix = ".shm";

std::mutex g_mutex;
std::set<std::string> g_names;

std::string temp_dir() {
    const char* dir = std::getenv("TMPDIR");
    return dir && *dir ? dir : "/tmp";
}

std::string list_path(pid_t pid) {
    return temp_dir() + "/" + kFilePrefix + std::to_string(pid) + kFileSuffix;
}

// Best effort: without the list the helper still works.
void remember(const std::string& name) {
    const int fd = open(list_path(getpid()).c_str(), O_WRONLY | O_CREAT | O_APPEND | O_NOFOLLOW | O_CLOEXEC, 0600);
    if (fd < 0) return;
    const std::string line = name + "\n";
    const ssize_t written = write(fd, line.data(), line.size());
    (void)written;
    close(fd);
}

void forget(const std::string& name) {
    std::lock_guard<std::mutex> lock(g_mutex);
    shm_unlink(name.c_str());
    g_names.erase(name);
    if (g_names.empty()) unlink(list_path(getpid()).c_str());
}

// At most 31 bytes, the limit of macOS.
std::string new_name() {
    static unsigned count = 0;
    static const unsigned run = std::random_device{}();
    char buf[32];
    std::snprintf(buf, sizeof buf, "%s%x-%08x-%x", kNamePrefix, static_cast<unsigned>(getpid()), run, ++count);
    return buf;
}

bool reserve(int fd, uint64_t size) {
    if (ftruncate(fd, static_cast<off_t>(size)) != 0) return false;
#ifdef __linux__
    // Without this a full /dev/shm is a SIGBUS at the first write.
    errno = posix_fallocate(fd, 0, static_cast<off_t>(size));
    return errno == 0;
#else
    return true;
#endif
}

}  // namespace

std::unique_ptr<SharedMemory> SharedMemory::create(uint64_t size, std::string& error) {
    std::string name;
    {
        std::lock_guard<std::mutex> lock(g_mutex);
        name = new_name();
        g_names.insert(name);
        remember(name);
    }
    void* data = MAP_FAILED;
    int saved = 0;
    const int fd = shm_open(name.c_str(), O_RDWR | O_CREAT | O_EXCL, 0600);
    if (fd >= 0 && reserve(fd, size)) {
        data = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    }
    saved = errno;
    if (fd >= 0) close(fd);
    if (data == MAP_FAILED) {
        error = std::strerror(saved);
        forget(name);
        return nullptr;
    }
    return std::unique_ptr<SharedMemory>(
        new SharedMemory(name, static_cast<uint8_t*>(data), size, nullptr));
}

SharedMemory::~SharedMemory() {
    munmap(data_, size_);
    forget(name_);
}

void SharedMemory::remove_all() {
    std::lock_guard<std::mutex> lock(g_mutex);
    for (const std::string& name : g_names) shm_unlink(name.c_str());
    g_names.clear();
    unlink(list_path(getpid()).c_str());
}

void SharedMemory::sweep_stale() {
    DIR* dir = opendir(temp_dir().c_str());
    if (!dir) return;
    std::vector<pid_t> dead;
    while (const dirent* entry = readdir(dir)) {
        int pid = 0;
        char tail[8] = "";
        const std::string format = std::string(kFilePrefix) + "%d%7s";
        if (std::sscanf(entry->d_name, format.c_str(), &pid, tail) != 2 || std::strcmp(tail, kFileSuffix) != 0 || pid <= 0) {
            continue;
        }
        // A list with our own id is from an older process that had the same id.
        if (pid == getpid() || (kill(pid, 0) != 0 && errno == ESRCH)) dead.push_back(pid);
    }
    closedir(dir);
    for (const pid_t pid : dead) {
        std::ifstream list(list_path(pid));
        std::string name;
        while (std::getline(list, name)) {
            if (name.rfind(kNamePrefix, 0) == 0) shm_unlink(name.c_str());
        }
        unlink(list_path(pid).c_str());
    }
}
