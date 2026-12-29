#pragma once

#include <cstddef>
#include <type_traits>

#include "core/types.h"

namespace fm {

struct Level;

}  // namespace fm

namespace fm::types {

// Big fields first, small ones last, so there is no padding and it fits one cache line.
struct alignas(64) Order {
  Order* prev{nullptr};
  Order* next{nullptr};
  fm::Level* parent_level{nullptr};
  OrderId id{0};
  Price price{0};
  Timestamp timestamp{0};
  Quantity qty{0};
  Quantity original_qty{0};
  ParticipantId participant_id{0};
  Side side{Side::BUY};
  OrderType type{OrderType::LIMIT};
  OrderStatus status{OrderStatus::NEW};
};

static_assert(sizeof(Order) == 64, "Order should be exactly size of 1 cache line.");
static_assert(std::is_standard_layout_v<Order>);

}  // namespace fm::types
