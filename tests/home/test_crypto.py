"""SRP, ChaCha20-Poly1305, HKDF, base64 and the setup link of components/visonic_home against
other implementations: Python's integers, cryptography and aiohomekit.

  test_crypto.py <the library made of crypto_shim.cpp>
"""

import ctypes,os,sys,hashlib,base64
from datetime import datetime,timezone
from cryptography.hazmat.primitives.ciphers.aead import ChaCha20Poly1305
from cryptography.hazmat.primitives.kdf.hkdf import HKDF
from cryptography.hazmat.primitives import hashes
from aiohomekit.crypto.srp import MODULUS_VALUE as N, HASH_MOD, HASH_GEN
from dummies import SETUP_CODE
L=ctypes.CDLL(os.path.abspath(sys.argv[1])); L.b64e.restype=ctypes.c_size_t
B=ctypes.create_string_buffer; sz=ctypes.c_size_t
H=lambda *a: hashlib.sha512(b''.join(a)).digest(); I=lambda b:int.from_bytes(b,'big'); P=lambda i:i.to_bytes(384,'big')
def srp(pw,wrong=False,short=False):
    salt,sec=os.urandom(16),os.urandom(32); pub=B(384)
    L.srp_start(pw.encode(),salt,sec,pub)
    x=I(H(salt,H(b'Pair-Setup:'+pw.encode()))); k=I(H(P(N),P(5))); v=pow(5,x,N)
    assert pub.raw==P((k*v+pow(5,I(sec),N))%N),'B'
    a=I(os.urandom(32)); A=pow(5,a,N)
    if short:
        while P(A)[0]: a+=1; A=A*5%N
    u=I(H(P(A),pub.raw)); S=pow(I(pub.raw)-k*v,a+u*x,N); K=H(P(S))
    g=bytes(p^q for p,q in zip(HASH_MOD,HASH_GEN)); M=H(g,H(b'Pair-Setup'),salt,P(A),pub.raw,K)
    if wrong: M=bytes([M[0]^1])+M[1:]
    ab=P(A).lstrip(b'\0') if short else P(A)
    pr,key=B(64),B(64); ok=L.srp_finish(ab,sz(len(ab)),M,pr,key)
    if wrong: assert ok==0; return
    assert ok==1 and key.raw==K and pr.raw==H(P(A),M,K)
for _ in range(20): srp(SETUP_CODE)
srp(SETUP_CODE,wrong=True); srp(SETUP_CODE,short=True)
for bad in (P(0),P(N),b'\xff'*384): assert L.srp_finish(bad,sz(384),bytes(64),B(64),B(64))==0
for n in list(range(0,70))+[1024]:
    for al in (0,2,16,17):
        k,no,a,d=os.urandom(32),os.urandom(12),os.urandom(al),os.urandom(n)
        b,t=B(d,n+1),B(16); L.seal(k,no,a,sz(al),b,sz(n),t)
        assert b.raw[:n]+t.raw==ChaCha20Poly1305(k).encrypt(no,d,a)
        assert L.openc(k,no,a,sz(al),b,sz(n),t)==1 and b.raw[:n]==d
        assert L.openc(k,no,a,sz(al),b,sz(n),bytes([t.raw[0]^1])+t.raw[1:])==0
ik=os.urandom(64);o=B(32);L.hkdf(ik,sz(64),b'Control-Salt',b'Info',o)
assert o.raw==HKDF(hashes.SHA512(),32,b'Control-Salt',b'Info').derive(ik)
for n in range(0,40):
    d=os.urandom(n);o=B(100);L.b64e(d,sz(n),o,sz(100));assert o.value==base64.b64encode(d)
    r=B(100);assert L.b64d(o.value,r,sz(100))==n and r.raw[:n]==d
u=B(21);L.uri(SETUP_CODE.encode(),2,b'ABCD',u);t=u.value.decode();p=int(t[7:16],36)
assert t[16:]=='ABCD' and p&(2**27-1)==3145154 and p>>27&15==2 and p>>31&255==2
assert [L.code_ok(c) for c in (SETUP_CODE.encode(),b'111-11-111',b'123-45-678',b'03145154')]==[1,0,0,0]
# What is written on a picture: the time in UTC, whole, every letter of it drawn, inside the frame.
for at in (0,951782400,1798715030,4102444799):
    o=B(24);L.stamp(ctypes.c_int64(at),o,sz(24));want=datetime.fromtimestamp(at,timezone.utc).strftime('%Y-%m-%d %H:%M:%S UTC')
    assert o.value.decode()==want,(o.value,want)
    f=B(320*240*3//2);L.caption(o.value,f)
    rows=[f.raw[y*320:y*320+320] for y in range(240)]
    assert 4+len(want)*12<=320 and all(set(r)=={40} for r in rows[:218])
    for i,c in enumerate(want): assert (c==' ')==(not any(235 in r[4+i*12:16+i*12] for r in rows[218:])),(c,want)
print('crypto: ok')
