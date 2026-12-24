// One named shared memory area, made by the helper and mapped by AnyPlay.
#pragma once

#include <cstdint>
#include <memory>
#include <string>

class SharedMemory {
  public:
    // Zero-filled. Null on failure, with the reason in `error`.
    static std::unique_ptr<SharedMemory> create(uint64_t size, std::string& error);
    // Takes the name away. A reader that mapped the area keeps its mapping.
    ~SharedMemory();
    SharedMemory(const SharedMemory&) = delete;
    SharedMemory& operator=(const SharedMemory&) = delete;

    uint8_t* data() const { return data_; }
    uint64_t size() const { return size_; }
    const std::string& name() const { return name_; }

    // For an exit without destructors.
    static void remove_all();
    // Removes areas of helpers that were killed. POSIX names outlive their process; Windows
    // names do not.
    static void sweep_stale();

  private:
    SharedMemory(std::string name, uint8_t* data, uint64_t size, void* handle)
        : name_(std::move(name)), data_(data), size_(size), handle_(handle) {}

    std::string name_;
    uint8_t* data_;
    uint64_t size_;
    [[maybe_unused]] void* handle_;  // Windows only.
};
