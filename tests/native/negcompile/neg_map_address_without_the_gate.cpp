// EXPECT: private
// A setting does not say where it is. The address comes from map_access, through the gate.
#include "vc_map.h"
unsigned broken(const vcore::MapSetting &setting) { return setting.addr_; }
int main() { return 0; }
