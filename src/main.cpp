// gateway thread --queue--> matching thread (main)
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <functional>
#include <memory>
#include <random>
#include <thread>
#include <vector>

#include "ipc/atomic_queue.h"
#include "matching/matching_engine.h"

using namespace fm;
using Clock = std::chrono::steady_clock;
using OrderQueue = ipc::AtomicQueue<matching::InboundOrder, 1024>;

constexpr std::size_t ORDER_COUNT = 2'000'000;
const types::Symbol SYMBOL = types::make_symbol("AAPL");

// One random order: 25% market, 75% limit priced from 950 to 1050.
matching::InboundOrder random_order(types::OrderId id, std::mt19937_64& random) {
  matching::InboundOrder order;
  order.symbol = SYMBOL;
  order.order_id = id;
  order.side = random() % 2 == 0 ? types::Side::BUY : types::Side::SELL;
  order.qty = 1 + random() % 100;

  if (random() % 4 == 0) {
    order.order_type = types::OrderType::MARKET;
  } else {
    order.order_type = types::OrderType::LIMIT;
    order.price = 950 + random() % 101;
  }
  return order;
}

// Producer: the only thread that pushes.
void run_gateway(OrderQueue& queue) {
  std::mt19937_64 random(42);
  for (types::OrderId id = 1; id <= ORDER_COUNT; ++id) {
    const auto order = random_order(id, random);
    while (!queue.push(order)) {
      // Queue is full, try again.
    }
  }
}

void print_latency(std::vector<long>& nanos) {
  std::sort(nanos.begin(), nanos.end());
  std::printf("p50 %ld ns, p99 %ld ns, p99.9 %ld ns\n",
              nanos[nanos.size() / 2],
              nanos[nanos.size() * 99 / 100],
              nanos[nanos.size() * 999 / 1000]);
}

int main() {
  // On the heap, because they are too big for the stack.
  auto engine = std::make_unique<matching::MatchingEngine<>>();
  auto queue = std::make_unique<OrderQueue>();
  engine->prepare_symbols({&SYMBOL, 1});  // allocate the book before trading starts

  std::vector<long> nanos;
  nanos.reserve(ORDER_COUNT);

  std::jthread gateway(run_gateway, std::ref(*queue));

  // Consumer: the only thread that pops, and the only one that touches the book.
  while (nanos.size() < ORDER_COUNT) {
    matching::InboundOrder order;
    if (!queue->pop(order)) {
      continue;  // Queue is empty, try again.
    }

    const auto start = Clock::now();
    engine->process_order(order);
    const auto end = Clock::now();
    nanos.push_back(std::chrono::nanoseconds(end - start).count());
  }

  print_latency(nanos);
}
