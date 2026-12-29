#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace fm::ipc {

template <typename T, std::size_t N>
class AtomicQueue {
 public:
  AtomicQueue() = default;
  AtomicQueue(const AtomicQueue&) = delete;
  AtomicQueue& operator=(const AtomicQueue&) = delete;
  AtomicQueue(AtomicQueue&&) = delete;
  AtomicQueue& operator=(AtomicQueue&&) = delete;

  /// @brief This function atomically pushes a value into the queue if it is not full.
  /// @param value
  /// @return bool indicating whether the push operation was successful.
  bool push(const T& value) noexcept {
    // Implementation for pushing a value into the queue
    const std::uint64_t tail = tail_.value.load(std::memory_order_relaxed);
    const std::uint64_t head = head_.value.load(std::memory_order_acquire);
    if (tail - head == N) [[unlikely]] {
      return false;  // Queue is full
    }

    buffer_[tail & wrap_around] = value;
    tail_.value.store(tail + 1, std::memory_order_release);
    return true;
  }

  /// @brief This function atomically pops a value from the queue if it is not empty.
  /// @param value
  /// @return bool indicating whether the pop operation was successful.
  bool pop(T& value) {
    // Implementation for popping a value from the queue
    const std::uint64_t head = head_.value.load(std::memory_order_relaxed);
    const std::uint64_t tail = tail_.value.load(std::memory_order_acquire);

    if (head == tail) [[unlikely]] {
      return false;  // Queue is empty
    }

    value = buffer_[head & wrap_around];
    head_.value.store(head + 1, std::memory_order_release);
    return true;
  }

  /// @brief Checks if the queue is empty. The other thread may change this right after.
  /// @return bool indicating whether the queue was empty when it was checked.
  [[nodiscard]] bool empty() const noexcept {
    return head_.value.load(std::memory_order_acquire) ==
           tail_.value.load(std::memory_order_acquire);
  }

 private:
  static constexpr std::size_t wrap_around = N - 1U;
  std::array<T, N> buffer_{};
  struct alignas(128) Cursor {
    std::atomic<std::uint64_t> value{0};
  };
  Cursor head_{};
  Cursor tail_{};
  static_assert(N > 1, "AtomicQueue requires at least two slots.");
  static_assert((N & (N - 1U)) == 0U, "AtomicQueue capacity must be a power of two.");
  static_assert(std::is_trivially_copyable_v<T>,
                "AtomicQueue payloads must be trivially copyable.");
};

}  // namespace fm::ipc
