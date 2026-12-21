// EXPECT: StoreRecord|constraint|no matching function
// A record type that does not state its default.
#include "vc_store.h"
struct NoDefault {
  unsigned char value;
  static constexpr vcore::RecordSpec kSpec{vcore::RecordId::kSelfTest, 1, 1};
};
void broken(vcore::Store &store) { (void) vcore::load<NoDefault>(store); }
int main() { return 0; }
