#pragma once
#include <atomic>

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
    const std::uint64_t head = head_.value.load(std::memory_order_acquire);
    const std::uint64_t tail = tail_.value.load(std::memory_order_relaxed);
    if (head - tail == N) [[unlikely]] {
      return false;  // Queue is full
    }

    buffer_[head & wrap_around] = value;
    tail_.value.store(tail + 1, std::memory_order_release);
    return true;
  }

  /// @brief This function atomically pops a value from the queue if it is not empty.
  /// @param value 
  /// @return bool indicating whether the pop operation was successful.
  bool pop(T& value) {
    // Implementation for popping a value from the queue
    const std::uint64_t tail = tail_.value.load(std::memory_order_acquire);
    const std::uint64_t head = head_.value.load(std::memory_order_relaxed);

    if (head == tail) [[unlikely]] {
      return false;  // Queue is empty
    }

    value = buffer_[tail & wrap_around];
    head_.value.store(head + 1, std::memory_order_release);
    return true;
  }

  /// @brief 
  /// @return 
  [[nodiscard]] bool empty() const noexcept {
    // Implementation for checking if the queue is empty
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