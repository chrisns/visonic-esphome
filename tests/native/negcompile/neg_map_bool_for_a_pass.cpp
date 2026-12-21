// EXPECT: no matching function
// "true" is not leave to reach a secret. The old form, a bool that allowed it, is gone.
#include "vc_map.h"
vcore::Status broken(const vcore::MapSetting &setting) { return vcore::map_access(setting, true).status; }
int main() { return 0; }
