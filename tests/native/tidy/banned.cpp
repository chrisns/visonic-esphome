// Two coroutine patterns the rules ban, written with a throwaway coroutine type so that
// they compile. (With vcore::Task they do not compile at all: see negcompile.) clang-tidy
// must find both. That shows the two checks are alive in this toolchain, for the day
// someone adds a coroutine type that lacks the compile-time rule.
// This file is never built into anything.
#include <coroutine>
#include <cstdlib>

namespace {

struct Loose {
  struct promise_type {
    Loose get_return_object() noexcept { return {}; }
    std::suspend_never initial_suspend() const noexcept { return {}; }
    std::suspend_never final_suspend() const noexcept { return {}; }
    void return_void() const noexcept {}
    void unhandled_exception() const noexcept { std::abort(); }
  };
};

struct Big {
  unsigned char bytes[64];
};

// Banned: a reference parameter.
Loose by_reference(const Big &big) {
  co_await std::suspend_always{};
  (void) big.bytes[0];
}

// Banned: a lambda coroutine with a capture.
Loose with_capturing_lambda(unsigned count) {
  auto later = [count]() -> Loose {
    co_await std::suspend_always{};
    (void) count;
  };
  (void) later;
  co_return;
}

}  // namespace

int main() {
  Big big{};
  (void) by_reference(big);
  (void) with_capturing_lambda(1);
  return 0;
}
