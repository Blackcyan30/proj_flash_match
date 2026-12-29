# FlashMatch

A limit order matching engine in C++23, built to learn and practice low-latency design.

> **Status: work in progress.** I am currently working on a rewrite of the engine, and `main` holds
> it as it stands today, so expect changes. The previous version, with its tests and Docker setup,
> is at commit `2061ae8`.

## What it does

- Matches orders by price-time priority: best price first, then oldest order first.
- Handles add, cancel, and modify, with limit and market orders.
- Reports every change to the book as an event.

## How it is built

| Part | File | Idea |
| --- | --- | --- |
| Order book | `include/matching/order_book.h` | Fixed buffers with `std::pmr`, so matching does not go to the heap |
| Price level | `include/matching/level.h` | Intrusive linked list, so a cancel does not search the queue |
| Order | `include/matching/order.h` | Laid out to fit one 64-byte cache line |
| Memory pool | `include/core/intrusive_memory_pool.h` | Hands out and reuses order slots allocated up front |
| Queue | `include/ipc/atomic_queue.h` | Lock-free, single producer and single consumer, with 128-byte aligned indexes |
| Engine | `include/matching/matching_engine.h` | One book per symbol |

## Working on now

- [x] Move everything to the `fm` namespace and the new file names
- [ ] Bring back the tests
- [ ] Add a proper benchmark
- [ ] Lower the latency

## Build

Needs CMake 3.20+ and a recent GCC or Clang.

```bash
cmake -S . -B build
cmake --build build
./build/flashmatch
```

This sends random orders through the queue into the engine on another thread and prints the
latency.

## License

MIT, see [LICENSE](LICENSE).
