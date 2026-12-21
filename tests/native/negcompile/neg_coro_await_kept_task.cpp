// EXPECT: co_await|await_ready|rvalue|operator co_await
// A Task kept in a variable could outlive the statement that made it.
#include "vc_coro.h"
vcore::Task<unsigned> child(unsigned value) { co_return value; }
vcore::Task<unsigned> broken(unsigned value) {
  vcore::Task<unsigned> kept = child(value);
  vcore::Result<unsigned> got = co_await kept;
  co_return got.value;
}
int main() { return 0; }
