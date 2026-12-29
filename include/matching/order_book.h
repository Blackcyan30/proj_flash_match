#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <memory_resource>
#include <optional>
#include <span>
#include <type_traits>
#include <unordered_map>

#include "core/intrusive_memory_pool.h"
#include "core/types.h"
#include "matching/events.h"
#include "matching/level.h"

namespace fm::matching {

struct OrderRecord {
  fm::types::Order* order{nullptr};
  fm::types::OrderStatus last_status{fm::types::OrderStatus::NEW};
};

static_assert(std::is_trivially_copyable_v<OrderRecord>);

struct PriceLevelView {
  fm::types::Price price{0};
  fm::types::Quantity qty{0};
};

static_assert(std::is_trivially_copyable_v<PriceLevelView>);

class OwnedMonotonicBuffer {
 public:
  explicit OwnedMonotonicBuffer(std::size_t bytes)
      : storage_(std::make_unique<std::byte[]>(bytes)),
        resource_(storage_.get(), bytes, std::pmr::null_memory_resource()) {}

  OwnedMonotonicBuffer(const OwnedMonotonicBuffer&) = delete;
  OwnedMonotonicBuffer& operator=(const OwnedMonotonicBuffer&) = delete;
  OwnedMonotonicBuffer(OwnedMonotonicBuffer&&) = delete;
  OwnedMonotonicBuffer& operator=(OwnedMonotonicBuffer&&) = delete;

  [[nodiscard]] std::pmr::memory_resource* resource() noexcept { return &pool_; }

 private:
  std::unique_ptr<std::byte[]> storage_;
  std::pmr::monotonic_buffer_resource resource_;
  // monotonic never reuses freed memory, so a pool on top recycles the map nodes.
  std::pmr::unsynchronized_pool_resource pool_{&resource_};
};

template <std::size_t OrderCapacity = 1'000'000,
          std::size_t LevelCapacity = 10'000,
          std::size_t EventCapacity = 262'144>
class OrderBook {
  using BidMap = std::pmr::map<fm::types::Price, Level*, std::greater<fm::types::Price>>;
  using AskMap = std::pmr::map<fm::types::Price, Level*, std::less<fm::types::Price>>;
  using OrderMap = std::pmr::unordered_map<fm::types::OrderId, OrderRecord>;

  static constexpr std::size_t ORDER_INDEX_BYTES = (OrderCapacity * 128U) + (OrderCapacity * 16U);
  static constexpr std::size_t LEVEL_INDEX_BYTES = LevelCapacity * 128U;

 public:
  explicit OrderBook(fm::types::Symbol symbol)
      : symbol_(symbol),
        order_index_buffer_(ORDER_INDEX_BYTES),
        bid_index_buffer_(LEVEL_INDEX_BYTES),
        ask_index_buffer_(LEVEL_INDEX_BYTES),
        bids_(std::greater<fm::types::Price>{}, bid_index_buffer_.resource()),
        asks_(std::less<fm::types::Price>{}, ask_index_buffer_.resource()),
        orders_(order_index_buffer_.resource()),
        event_storage_(std::make_unique<Event[]>(EventCapacity)) {
    orders_.reserve(OrderCapacity);
  }

  OrderBook(const OrderBook&) = delete;
  OrderBook& operator=(const OrderBook&) = delete;
  OrderBook(OrderBook&&) = delete;
  OrderBook& operator=(OrderBook&&) = delete;

  std::span<const Event> add_order(fm::types::OrderId order_id,
                                   fm::types::Side side,
                                   fm::types::Price price,
                                   fm::types::Quantity qty,
                                   fm::types::OrderType order_type,
                                   fm::types::Timestamp timestamp,
                                   fm::types::ParticipantId participant_id) {
    reset_events();

    if (const auto reason = validate_new_order(order_id, side, price, qty, order_type)) {
      emit_rejected(timestamp, order_id, *reason);
      return events();
    }

    Order* order = order_pool_.allocate();
    if (order == nullptr) [[unlikely]] {
      emit_rejected(timestamp, order_id, ReasonCode::ORDER_POOL_EXHAUSTED);
      return events();
    }

    order = std::construct_at(order,
                              Order{
                                .id = order_id,
                                .price = price,
                                .timestamp = timestamp,
                                .qty = qty,
                                .original_qty = qty,
                                .participant_id = participant_id,
                                .side = side,
                                .type = order_type,
                                .status = fm::types::OrderStatus::NEW,
                              });

    orders_.insert_or_assign(
      order_id, OrderRecord{.order = order, .last_status = fm::types::OrderStatus::NEW});

    execute_inbound_order(*order, timestamp);
    return events();
  }

  std::span<const Event> cancel_order(fm::types::OrderId order_id,
                                      fm::types::Timestamp timestamp = 0) {
    reset_events();

    auto* order = find_active_order(order_id);
    if (order == nullptr) {
      emit_rejected(timestamp, order_id, lookup_reject_reason(order_id));
      return events();
    }

    const fm::types::Quantity canceled_qty = order->qty;
    order->status = fm::types::OrderStatus::CANCELED;
    emit_canceled(timestamp, order_id, canceled_qty);
    retire_order(*order);
    return events();
  }

  std::span<const Event> modify_order(fm::types::OrderId order_id,
                                      fm::types::Quantity new_qty,
                                      fm::types::Price new_price,
                                      fm::types::Timestamp timestamp = 0) {
    reset_events();

    Order* order = find_active_order(order_id);
    if (order == nullptr) {
      emit_rejected(timestamp, order_id, lookup_reject_reason(order_id));
      return events();
    }

    if (new_qty == 0) {
      emit_rejected(timestamp, order_id, ReasonCode::ZERO_QUANTITY);
      return events();
    }

    if (new_price < 0) {
      emit_rejected(timestamp, order_id, ReasonCode::NEGATIVE_PRICE);
      return events();
    }

    if (new_price == order->price && new_qty < order->qty) {
      reduce_order_quantity(*order, new_qty, timestamp);
      return events();
    }

    if (new_price == order->price && new_qty == order->qty) {
      return events();
    }

    const fm::types::Side side = order->side;
    const fm::types::OrderType type = order->type;
    const fm::types::ParticipantId participant_id = order->participant_id;

    emit_canceled(timestamp, order_id, order->qty);
    retire_order(*order);

    Order* replacement = order_pool_.allocate();
    if (replacement == nullptr) [[unlikely]] {
      emit_rejected(timestamp, order_id, ReasonCode::ORDER_POOL_EXHAUSTED);
      return events();
    }

    replacement = std::construct_at(replacement,
                                    Order{
                                      .id = order_id,
                                      .price = new_price,
                                      .timestamp = timestamp,
                                      .qty = new_qty,
                                      .original_qty = new_qty,
                                      .participant_id = participant_id,
                                      .side = side,
                                      .type = type,
                                      .status = fm::types::OrderStatus::NEW,
                                    });

    orders_[order_id] =
      OrderRecord{.order = replacement, .last_status = fm::types::OrderStatus::NEW};

    execute_inbound_order(*replacement, timestamp);
    return events();
  }

 private:
  void reset_events() noexcept { event_count_ = 0; }

  [[nodiscard]] std::span<const Event> events() const {
    return std::span<const Event>(event_storage_.get(), event_count_);
  }

  [[nodiscard]] const Level* opposite_best_level(fm::types::Side side) const noexcept {
    return side == fm::types::Side::BUY ? best_ask_ : best_bid_;
  }

  [[nodiscard]] static bool allows_resting(fm::types::OrderType type) noexcept {
    return type == fm::types::OrderType::LIMIT;
  }

  [[nodiscard]] Order* find_active_order(fm::types::OrderId order_id) noexcept {
    const auto it = orders_.find(order_id);
    if (it == orders_.end()) {
      return nullptr;
    }
    return it->second.order;
  }

  [[nodiscard]] ReasonCode lookup_reject_reason(fm::types::OrderId order_id) const noexcept {
    const auto it = orders_.find(order_id);
    if (it == orders_.end()) {
      return ReasonCode::ORDER_NOT_FOUND;
    }
    return ReasonCode::ORDER_NOT_ACTIVE;
  }

  [[nodiscard]] std::optional<ReasonCode> validate_new_order(
    fm::types::OrderId order_id,
    fm::types::Side side,
    fm::types::Price price,
    fm::types::Quantity qty,
    fm::types::OrderType order_type) const noexcept {
    if (qty == 0) {
      return ReasonCode::ZERO_QUANTITY;
    }

    if (orders_.contains(order_id)) {
      return ReasonCode::DUPLICATE_ORDER_ID;
    }

    if (order_type == fm::types::OrderType::LIMIT && price <= 0) {
      return ReasonCode::NEGATIVE_PRICE;
    }

    if (order_type == fm::types::OrderType::MARKET && opposite_best_level(side) == nullptr) {
      return ReasonCode::BOOK_EMPTY;
    }

    return std::nullopt;
  }

  // Filling the last order frees the level, so stop on the quantity left here and
  // never touch `level` again after that.
  void match_fifo_at_level(Order& aggressor,
                           Level& level,
                           fm::types::Timestamp event_timestamp,
                           fm::types::Price& last_fill_price) {
    fm::types::Quantity level_qty = level.total_qty;
    while (aggressor.qty > 0 && level_qty > 0) {
      Order* passive = level.front();
      const fm::types::Quantity trade_qty = std::min(aggressor.qty, passive->qty);
      level_qty -= trade_qty;
      execute_trade_slice(aggressor, *passive, trade_qty, event_timestamp, last_fill_price);
    }
  }

  void refresh_best_level(fm::types::Side side) noexcept {
    if (side == fm::types::Side::BUY) {
      best_bid_ = first_active_level(bids_);
    } else {
      best_ask_ = first_active_level(asks_);
    }
  }

  template <typename LevelMap>
  [[nodiscard]] static Level* first_active_level(const LevelMap& levels) noexcept {
    return levels.empty() ? nullptr : levels.begin()->second;
  }

  void insert_order(Order* order) {
    Level* level = find_or_create_level(order->side, order->price);
    if (level == nullptr) [[unlikely]] {
      std::abort();
    }

    level->add_order(order);
    if (order->side == fm::types::Side::BUY) {
      if (best_bid_ == nullptr || level->price > best_bid_->price) {
        best_bid_ = level;
      }
    } else if (best_ask_ == nullptr || level->price < best_ask_->price) {
      best_ask_ = level;
    }
  }

  [[nodiscard]] Level* find_or_create_level(fm::types::Side side, fm::types::Price price) {
    if (side == fm::types::Side::BUY) {
      return find_or_create_level_impl(bids_, price);
    }
    return find_or_create_level_impl(asks_, price);
  }

  template <typename LevelMap>
  [[nodiscard]] Level* find_or_create_level_impl(LevelMap& levels, fm::types::Price price) {
    const auto level_it = levels.find(price);
    if (level_it != levels.end()) {
      return level_it->second;
    }

    Level* level = allocate_level(price);
    if (level == nullptr) {
      return nullptr;
    }

    levels.emplace(price, level);
    return level;
  }

  [[nodiscard]] Level* allocate_level(fm::types::Price price) noexcept {
    Level* level = level_pool_.allocate();
    if (level == nullptr) {
      return nullptr;
    }

    return std::construct_at(level,
                             Level{
                               .price = price,
                               .total_qty = 0,
                               .order_count = 0,
                               .head = nullptr,
                               .tail = nullptr,
                             });
  }

  void retire_order(Order& order, bool refresh_best = true) {
    const fm::types::Side side = order.side;  // read before the order is freed below
    bool removed_best_level = false;

    if (order.parent_level != nullptr) {
      Level* level = order.parent_level;
      level->remove_order(&order);
      if (level->is_empty()) {
        removed_best_level =
          order.side == fm::types::Side::BUY ? best_bid_ == level : best_ask_ == level;
        deactivate_level(order.side, level->price, level);
      }
    }

    orders_.erase(order.id);  // forget it, or the index grows forever

    order_pool_.deallocate(&order);
    if (refresh_best && removed_best_level) {
      refresh_best_level(side);
    }
  }

  void deactivate_level(fm::types::Side side, fm::types::Price price, Level* level) noexcept {
    if (side == fm::types::Side::BUY) {
      bids_.erase(price);
    } else {
      asks_.erase(price);
    }
    level_pool_.deallocate(level);
  }

  void execute_trade_slice(Order& aggressor,
                           Order& passive,
                           fm::types::Quantity trade_qty,
                           fm::types::Timestamp event_timestamp,
                           fm::types::Price& last_fill_price) {
    const fm::types::Price trade_price = passive.price;
    last_fill_price = trade_price;

    aggressor.qty -= trade_qty;
    passive.qty -= trade_qty;
    passive.parent_level->total_qty -= trade_qty;

    emit_trade(event_timestamp, aggressor, passive, trade_price, trade_qty);
    emit_passive_fill_state(event_timestamp, passive, trade_qty, trade_price);

    if (passive.qty == 0) {
      retire_order(passive, false);
    } else {
      passive.status = fm::types::OrderStatus::PARTIALLY_FILLED;
      orders_[passive.id].last_status = passive.status;
    }
  }

  [[nodiscard]] static bool is_marketable(const Order& aggressor,
                                          fm::types::Price resting_price) noexcept {
    if (aggressor.type == fm::types::OrderType::MARKET) {
      return true;
    }

    if (aggressor.side == fm::types::Side::BUY) {
      return aggressor.price >= resting_price;
    }
    return aggressor.price <= resting_price;
  }

  template <typename LevelMap>
  void match_against_levels(Order& aggressor,
                            LevelMap& levels,
                            fm::types::Side resting_side,
                            fm::types::Timestamp event_timestamp,
                            fm::types::Price& last_fill_price) {
    // A level that fills completely is erased, so the best one is always begin().
    while (aggressor.qty > 0 && !levels.empty()) {
      Level* level = levels.begin()->second;
      if (!is_marketable(aggressor, level->price)) {
        break;
      }

      match_fifo_at_level(aggressor, *level, event_timestamp, last_fill_price);
    }

    refresh_best_level(resting_side);
  }

  void match(Order& aggressor,
             fm::types::Timestamp event_timestamp,
             fm::types::Price& last_fill_price) {
    const Level* best_opposite = opposite_best_level(aggressor.side);
    if (best_opposite == nullptr || !is_marketable(aggressor, best_opposite->price)) {
      return;
    }

    if (aggressor.side == fm::types::Side::BUY) {
      match_against_levels(
        aggressor, asks_, fm::types::Side::SELL, event_timestamp, last_fill_price);
    } else {
      match_against_levels(
        aggressor, bids_, fm::types::Side::BUY, event_timestamp, last_fill_price);
    }
  }

  void execute_inbound_order(Order& order, fm::types::Timestamp event_timestamp) {
    order.status = fm::types::OrderStatus::ACCEPTED;
    emit_accepted(event_timestamp, order);

    const fm::types::Quantity original_qty = order.qty;
    fm::types::Price last_fill_price = 0;
    match(order, event_timestamp, last_fill_price);

    const fm::types::Quantity total_filled = original_qty - order.qty;
    if (total_filled > 0) {
      emit_aggressor_fill_state(event_timestamp, order, total_filled, last_fill_price);
    }

    if (order.qty == 0) {
      retire_order(order);
      return;
    }

    if (allows_resting(order.type)) {
      insert_order(&order);
      emit_rested(event_timestamp, order);
      order.status = total_filled > 0 ? fm::types::OrderStatus::PARTIALLY_FILLED
                                      : fm::types::OrderStatus::ACCEPTED;
      orders_[order.id].last_status = order.status;
      return;
    }

    emit_canceled(event_timestamp, order.id, order.qty);
    retire_order(order);
  }

  void reduce_order_quantity(Order& order,
                             fm::types::Quantity new_qty,
                             fm::types::Timestamp event_timestamp) {
    order.parent_level->total_qty -= order.qty - new_qty;
    order.qty = new_qty;
    orders_[order.id].last_status = fm::types::OrderStatus::ACCEPTED;
    emit_reduced(event_timestamp, order.id, order.qty);
  }

  void push_event(const Event& event) noexcept {
    if (event_count_ >= EventCapacity) [[unlikely]] {
      std::abort();
    }
    event_storage_[event_count_++] = event;
  }

  void emit_reduced(fm::types::Timestamp timestamp,
                    fm::types::OrderId order_id,
                    fm::types::Quantity new_qty) {
    push_event(Event::make(OrderReduced{
      .timestamp = timestamp,
      .order_id = order_id,
      .new_qty = new_qty,
    }));
  }

  void emit_rested(fm::types::Timestamp timestamp, const Order& order) {
    push_event(Event::make(OrderRested{
      .timestamp = timestamp,
      .order_id = order.id,
      .symbol = symbol_,
      .side = order.side,
      .price = order.price,
      .qty = order.qty,
    }));
  }

  void emit_trade(fm::types::Timestamp timestamp,
                  const Order& aggressor,
                  const Order& passive,
                  fm::types::Price price,
                  fm::types::Quantity qty) {
    const fm::types::OrderId buy_order_id =
      aggressor.side == fm::types::Side::BUY ? aggressor.id : passive.id;
    const fm::types::OrderId sell_order_id =
      aggressor.side == fm::types::Side::SELL ? aggressor.id : passive.id;

    push_event(Event::make(Trade{
      .timestamp = timestamp,
      .match_id = next_match_id_++,
      .symbol = symbol_,
      .buy_order_id = buy_order_id,
      .sell_order_id = sell_order_id,
      .price = price,
      .qty = qty,
    }));
  }

  void emit_passive_fill_state(fm::types::Timestamp timestamp,
                               const Order& passive,
                               fm::types::Quantity filled_qty,
                               fm::types::Price price) {
    if (passive.qty == 0) {
      push_event(Event::make(OrderFilled{
        .timestamp = timestamp,
        .order_id = passive.id,
        .filled_qty = filled_qty,
        .price = price,
      }));
      return;
    }

    push_event(Event::make(OrderPartiallyFilled{
      .timestamp = timestamp,
      .order_id = passive.id,
      .filled_qty = filled_qty,
      .remaining_qty = passive.qty,
      .price = price,
    }));
  }

  void emit_canceled(fm::types::Timestamp timestamp,
                     fm::types::OrderId order_id,
                     fm::types::Quantity canceled_qty) {
    push_event(Event::make(OrderCanceled{
      .timestamp = timestamp,
      .order_id = order_id,
      .canceled_qty = canceled_qty,
    }));
  }

  void emit_accepted(fm::types::Timestamp timestamp, const Order& order) {
    push_event(Event::make(OrderAccepted{
      .timestamp = timestamp,
      .order_id = order.id,
      .symbol = symbol_,
      .side = order.side,
      .price = order.price,
      .qty = order.qty,
      .order_type = order.type,
    }));
  }

  void emit_aggressor_fill_state(fm::types::Timestamp timestamp,
                                 const Order& aggressor,
                                 fm::types::Quantity total_filled,
                                 fm::types::Price last_fill_price) {
    if (aggressor.qty == 0) {
      push_event(Event::make(OrderFilled{
        .timestamp = timestamp,
        .order_id = aggressor.id,
        .filled_qty = total_filled,
        .price = last_fill_price,
      }));
      return;
    }

    push_event(Event::make(OrderPartiallyFilled{
      .timestamp = timestamp,
      .order_id = aggressor.id,
      .filled_qty = total_filled,
      .remaining_qty = aggressor.qty,
      .price = last_fill_price,
    }));
  }

  void emit_rejected(fm::types::Timestamp timestamp,
                     fm::types::OrderId order_id,
                     ReasonCode reason) {
    push_event(Event::make(OrderRejected{
      .timestamp = timestamp,
      .order_id = order_id,
      .reason_code = reason,
    }));
  }

  fm::types::Symbol symbol_{};

  OwnedMonotonicBuffer order_index_buffer_;
  OwnedMonotonicBuffer bid_index_buffer_;
  OwnedMonotonicBuffer ask_index_buffer_;

  BidMap bids_;
  AskMap asks_;
  OrderMap orders_;

  Level* best_bid_{nullptr};
  Level* best_ask_{nullptr};

  fm::custom_memory_pool::IntrusiveMemoryPool<Order, OrderCapacity> order_pool_{};
  fm::custom_memory_pool::IntrusiveMemoryPool<Level, LevelCapacity> level_pool_{};

  std::unique_ptr<Event[]> event_storage_;
  std::size_t event_count_{0};

  fm::types::MatchId next_match_id_{1};
};

}  // namespace fm::matching
