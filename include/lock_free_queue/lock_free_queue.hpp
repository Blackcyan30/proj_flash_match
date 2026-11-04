#pragma once
#include <array>
#include <type_traits>
#include <cstddef>
#include <atomic>
#include <cstdint>
#include <memory>

namespace lfq {
template <typename T, std::size_t N>
class Atomic_Queue {
  static_assert(N > 1, "AtomicQueue requires at least two slots.");
  static_assert((N & (N - 1U)) == 0U,
                "AtomicQueue capacity must be a power of two.");
  static_assert(std::is_trivially_copyable_v<T>,
                "AtomicQueue payloads must be trivially copyable.");

  struct alignas(128) Cursor {
    std::atomic<std::uint64_t> value{0};
  };

public:
  Atomic_Queue() = default;
  Atomic_Queue(const Atomic_Queue &) = delete;
  Atomic_Queue &operator=(const Atomic_Queue &) = delete;
  Atomic_Queue(Atomic_Queue &&) = delete;
  Atomic_Queue &operator=(Atomic_Queue &&) = delete;
  ~Atomic_Queue() = default;

  bool push(const T &value) noexcept {
    const std::uint64_t tail = tail_.value.load(std::memory_order_relaxed);
    const std::uint64_t head = head_.value.load(std::memory_order_acquire);

    if ((tail - head) == N) [[unlikely]] {
      return false;
    }

    buffer_[tail & MASK] = value;
    tail_.value.store(tail + 1U, std::memory_order_release);
    return true;
  }

  bool pop(T &value) noexcept {
    const std::uint64_t head = head_.value.load(std::memory_order_relaxed);
    const std::uint64_t tail = tail_.value.load(std::memory_order_acquire);

    if (head == tail) [[unlikely]] {
      return false;
    }

    value = buffer_[head & MASK];
    head_.value.store(head + 1U, std::memory_order_release);
    return true;
  }

  [[nodiscard]] bool empty() const noexcept {
    return head_.value.load(std::memory_order_acquire) ==
           tail_.value.load(std::memory_order_acquire);
  }


private:
  static constexpr std::size_t MASK = N - 1U;

  std::array<T, N> buffer_{};

  Cursor head_{};
  Cursor tail_{};

};
} // namespace lfq