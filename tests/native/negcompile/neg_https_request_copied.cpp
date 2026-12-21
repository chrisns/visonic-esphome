// EXPECT: deleted
// A request is moved to the adapter, never copied: two owners of one loan cannot be.
#include "vc_ports.h"
vcore::HttpsRequest broken(const vcore::HttpsRequest &request) { return request; }
int main() { return 0; }
