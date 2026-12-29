#pragma once

#include <array>
#include <cstddef>
#include <memory>

namespace fm::custom_memory_pool {

template <typename T, std::size_t N>
class IntrusiveMemoryPool {
 public:
  IntrusiveMemoryPool(const IntrusiveMemoryPool&) = delete;
  IntrusiveMemoryPool& operator=(const IntrusiveMemoryPool&) = delete;
  IntrusiveMemoryPool(IntrusiveMemoryPool&&) = delete;
  IntrusiveMemoryPool& operator=(IntrusiveMemoryPool&&) = delete;

  IntrusiveMemoryPool() : slots_(std::make_unique<Slot[]>(N)) { init_free_list(); }

  [[nodiscard]]
  T* allocate() noexcept {
    if (free_list_head_ == nullptr) [[unlikely]] {
      return nullptr;  // allocation failed due to no free slots available
    }
    FreeNode* node = free_list_head_;
    free_list_head_ = node->next_;
    ++curr_allocated_ct_;
    return reinterpret_cast<T*>(node);
  }

  void deallocate(T* obj_ptr) noexcept {
    if (obj_ptr == nullptr) [[unlikely]] {
      return;
    }
    std::destroy_at(obj_ptr);
    auto* node = reinterpret_cast<FreeNode*>(obj_ptr);
    node->next_ = free_list_head_;
    free_list_head_ = node;
    --curr_allocated_ct_;
  }

 private:
  static_assert(N > 0, "Memory pool capacity must be greater than zero");
  static_assert(sizeof(T) >= sizeof(void*),
                "Object storage must fit an intrusive free-list pointer");
  struct alignas((alignof(T) > 64U) ? alignof(T) : 64U) Slot {
    std::array<std::byte, sizeof(T)> storage_{};
  };
  struct FreeNode {
    FreeNode* next_{};
  };
  std::unique_ptr<Slot[]> slots_;
  FreeNode* free_list_head_{};
  std::size_t curr_allocated_ct_{0};

  void init_free_list() {
    free_list_head_ = nullptr;
    for (std::size_t i{0}; i < N; ++i) {
      auto* node = reinterpret_cast<FreeNode*>(slots_[i].storage_.data());
      node->next_ = free_list_head_;
      free_list_head_ = node;
    }
  }
};

}  // namespace fm::custom_memory_pool
