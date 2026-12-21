// EXPECT: no matching function
// Decoding a code needs a SecretPass, not a flag.
#include "vc_map.h"
vcore::Status broken(const vcore::MapSetting &setting, vcore::ByteView raw, char *text) {
  return vcore::map_decode_setting(setting, raw, true, text, 8).status;
}
int main() { return 0; }
