"""Verify the issuer's SPKI/P1363 signature over the original manifest with Windows CNG."""
import base64
import ctypes as c
import hashlib
import sys


def verify_signature(trust_pin: str, encoded: str, raw: bytes, signature: bytes) -> None:
    if sys.platform != "win32":
        raise ValueError("Windows CNG is required for this Windows receipt")
    key = base64.b64decode(encoded, validate=True)
    if not 0 < len(key) <= 384 or hashlib.sha256(key).hexdigest() != trust_pin:
        raise ValueError("unrecognized public key")
    if len(signature) != 64:
        raise ValueError("expected a P-256 signature")

    crypt = c.WinDLL("crypt32", winmode=0x800)  # LOAD_LIBRARY_SEARCH_SYSTEM32
    bcrypt = c.WinDLL("bcrypt", winmode=0x800)
    kernel = c.WinDLL("kernel32", winmode=0x800)
    ptr, word = c.c_void_p, c.c_uint32
    decode = crypt.CryptDecodeObjectEx
    decode.argtypes = [word, ptr, c.c_char_p, word, word, ptr, c.POINTER(ptr), c.POINTER(word)]
    acquire = crypt.CryptImportPublicKeyInfoEx2
    acquire.argtypes = [word, ptr, word, ptr, c.POINTER(ptr)]
    verify = bcrypt.BCryptVerifySignature
    verify.argtypes = [ptr, ptr, c.c_char_p, word, c.c_char_p, word, word]
    bcrypt.BCryptDestroyKey.argtypes = [ptr]
    kernel.LocalFree.argtypes, kernel.LocalFree.restype = [ptr], ptr

    # Crypt32 handles the DER algorithm and point decoding. Keep the decoder's allocation
    # alive through the import and always release it, including invalid public inputs.
    info, size, handle = ptr(), word(), ptr()
    x509, public_key_info, allocate = 1, 8, 0x8000
    if not decode(x509, public_key_info, key, len(key), allocate, None, c.byref(info), c.byref(size)):
        raise ValueError("invalid public key")
    try:
        if not acquire(x509, info, 0, None, c.byref(handle)):
            raise ValueError("public key import failed")
        try:
            digest = hashlib.sha256(raw).digest()
            if verify(handle, None, digest, len(digest), signature, len(signature), 0) != 0:
                raise ValueError("invalid manifest signature")
        finally:
            bcrypt.BCryptDestroyKey(handle)
    finally:
        kernel.LocalFree(info)
