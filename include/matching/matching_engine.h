#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <span>
#include <type_traits>

#include "core/types.h"
#include "matching/order_book.h"

namespace fm::matching {

enum class RequestAction : std::uint8_t {
  ADD,
  CANCEL,
  MODIFY,
};

struct InboundOrder {
  RequestAction action{RequestAction::ADD};
  fm::types::Symbol symbol{};
  fm::types::OrderId order_id{0};
  fm::types::Side side{fm::types::Side::BUY};
  fm::types::Price price{0};
  fm::types::Quantity qty{0};
  fm::types::OrderType order_type{fm::types::OrderType::LIMIT};
  fm::types::Timestamp timestamp{0};
  fm::types::ParticipantId participant_id{0};
};

static_assert(std::is_trivially_copyable_v<RequestAction>);
static_assert(std::is_trivially_copyable_v<InboundOrder>);

template <std::size_t OrderCapacity = 1'000'000,
          std::size_t LevelCapacity = 10'000,
          std::size_t EventCapacity = 262'144>
class MatchingEngine {
  using Book = OrderBook<OrderCapacity, LevelCapacity, EventCapacity>;

 public:
  void prepare_symbols(std::span<const fm::types::Symbol> symbols) {
    for (const fm::types::Symbol& symbol : symbols) {
      (void)book_for(symbol);
    }
  }

  std::span<const Event> process_order(const InboundOrder& order) {
    Book& book = book_for(order.symbol);
    switch (order.action) {
      case RequestAction::ADD:
        return book.add_order(order.order_id,
                              order.side,
                              order.price,
                              order.qty,
                              order.order_type,
                              order.timestamp,
                              order.participant_id);
      case RequestAction::CANCEL:
        return book.cancel_order(order.order_id, order.timestamp);
      case RequestAction::MODIFY:
        return book.modify_order(order.order_id, order.qty, order.price, order.timestamp);
    }

    return {};
  }

  [[nodiscard]] const Book* find_book(const fm::types::Symbol& symbol) const noexcept {
    const auto book_it = books_.find(symbol);
    if (book_it == books_.end()) {
      return nullptr;
    }
    return book_it->second.get();
  }

 private:
  Book& book_for(const fm::types::Symbol& symbol) {
    auto [book_it, inserted] = books_.try_emplace(symbol, nullptr);
    if (inserted) {
      book_it->second = std::make_unique<Book>(symbol);
    }
    return *book_it->second;
  }

  std::map<fm::types::Symbol, std::unique_ptr<Book>, fm::types::SymbolLess> books_;
};

}  // namespace fm::matching
