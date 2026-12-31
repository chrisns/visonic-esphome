// The cryptography of components/visonic_home with C names, for test_crypto.py.
#include <cstring>
#include "hm_canvas.h"
#include "hm_crypto.h"
#include "hm_srp.h"
#include "hm_pairing.h"
#include "hm_tlv.h"
using namespace vhome;
static Srp *s;
extern "C" {
void srp_start(const char *pw,const uint8_t *salt,const uint8_t *sec,uint8_t *pub){delete s;s=new Srp();s->start(pw,salt,sec);std::memcpy(pub,s->public_key(),384);}
int srp_finish(const uint8_t *a,size_t n,const uint8_t *m,uint8_t *proof,uint8_t *key){if(!s->finish(a,n,m,proof))return 0;std::memcpy(key,s->session_key(),64);return 1;}
void seal(const uint8_t*k,const uint8_t*n,const uint8_t*a,size_t al,uint8_t*d,size_t l,uint8_t*t){chacha_seal(k,n,a,al,d,l,t);}
int openc(const uint8_t*k,const uint8_t*n,const uint8_t*a,size_t al,uint8_t*d,size_t l,const uint8_t*t){return chacha_open(k,n,a,al,d,l,t);}
void hkdf(const uint8_t*i,size_t l,const char*s_,const char*f,uint8_t*o){hkdf_sha512(i,l,s_,f,o);}
void uri(const char*c,uint8_t cat,const char*id,char*o){setup_uri(c,cat,id,o);}
int code_ok(const char*c){return setup_code_ok(c);}
size_t b64e(const uint8_t*d,size_t l,char*o,size_t c){return base64_encode(d,l,o,c);}
void stamp(int64_t at,char*o,size_t c){stamp_text(at,o,c);}
void caption(const char*t,uint8_t*f){Canvas c(f);(void)c.begin(0,0);c.caption(t);}
int b64d(const char*t,uint8_t*o,size_t c){return base64_decode(t,o,c);}
}
