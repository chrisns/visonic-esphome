// EXPECT: lambda
// A lambda coroutine: its captures live in the lambda object, not in the frame.
#include "vc_coro.h"
vcore::Task<unsigned> broken(unsigned count) {
  auto later = [count]() -> vcore::Task<unsigned> { co_return count; };
  vcore::Result<unsigned> got = co_await later();
  co_return got.value;
}
int main() { return 0; }
