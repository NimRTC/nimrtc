# third_party/wolfssl/CMakeLists.txt
# wolfSSL - TLS/DTLS library for WebRTC DTLS-SRTP keying
# =============================================================================

set(_src_dir "${CMAKE_CURRENT_SOURCE_DIR}/src")

# 设置 wolfSSL 官方 CMake 选项
set(WOLFSSL_DTLS "yes" CACHE BOOL "Enable DTLS")
# Note: WOLFSSL_DTLS13 (RFC 9147) is intentionally LEFT OFF in wolfSSL 5.9.2.
# The 1.3 server in 5.9.2 has a known incompatibility with the 1.3 client
# in the same version: when the server receives a 1.2-style ClientHello from
# a 1.3-capable client (the very first flight, before any hello_retry
# round-trip), it requires a `key_share` extension up front and emits
# `missing_extension` instead of issuing the hello_retry_request that
# RFC 8446 §4.1.2 prescribes.  The in-tree unit tests
# (tests/test_dtls_*.cpp) are exactly that "NimRTC <-> NimRTC over UDP
# loopback" topology, so they all fail with `-313 received alert fatal
# error description=109 (ME)` once WOLFSSL_DTLS13 is turned on — see PR
# fix/windows-dll-boundary run 38051757830.
#
# Chrome / BoringSSL does not hit this because BoringSSL's 1.3 client
# sends the 1.3 ClientHello (with `supported_versions` and `key_share`)
# in its very first flight, so the 5.9.2 server's broken short-circuit
# never triggers.  Until we either patch wolfSSL upstream or upgrade
# past 5.9.2, we ship DTLS 1.2 only, which is still RFC 5764 / 8261
# compliant and accepted by every WebRTC implementation.
set(WOLFSSL_TLS13 "yes" CACHE BOOL "Enable TLS 1.3")
set(WOLFSSL_ECC "yes" CACHE BOOL "Enable ECC")
set(WOLFSSL_AESGCM "yes" CACHE BOOL "Enable AES-GCM")
set(WOLFSSL_AESCBC "yes" CACHE BOOL "Enable AES-CBC")
set(WOLFSSL_SHA256 "yes" CACHE BOOL "Enable SHA-256")
set(WOLFSSL_SHA384 "yes" CACHE BOOL "Enable SHA-384")
set(WOLFSSL_HKDF "yes" CACHE BOOL "Enable HKDF")
set(WOLFSSL_CHACHA "yes" CACHE BOOL "Enable ChaCha20")
set(WOLFSSL_POLY1305 "yes" CACHE BOOL "Enable Poly1305")
set(WOLFSSL_ERROR_STRINGS "yes" CACHE BOOL "Enable error strings")
set(WOLFSSL_SINGLE_THREADED "yes" CACHE BOOL "Single threaded")
set(WOLFSSL_RNG "yes" CACHE BOOL "Enable RNG")
set(WOLFSSL_SRTP "yes" CACHE BOOL "Enable SRTP")

# 禁用不需要的功能
#
# RSA is ENABLED (it was disabled before v1.4 N1).  The reason: the
# TURN-over-TLS client (RFC 6062) has to verify the certificate a real
# TURN server presents, and RSA is by far the most common certificate
# signature algorithm in the field — coturn's own default material, and
# what `examples/turn-server/gen-certs.sh` produces.  With RSA off,
# wolfSSL could not verify such a certificate at all, which would make
# the TLS transport unusable against anything but an ECDSA server.
#
# The DTLS backend does not use RSA for the key exchange, so this does
# not change the DTLS cipher suites; it only widens the set of
# certificates the *verifier* accepts.
#
# FORCE matters here, and not as a style choice.  A plain
# `set(... CACHE BOOL ...)` only seeds the cache the FIRST time it is
# read; an existing build tree keeps whatever value it already had.
# The tree this was flipped in was configured while the option still
# said "no", so its cache kept `WOLFSSL_RSA=no` through every later
# reconfigure -- and the TURN/TLS client silently failed to verify the
# reference relay's RSA certificate:
#
#   TURN/TLS: failed to load the CA file .../secrets/ca/ca.pem
#   ice: the TURN/TLS client is unusable (...); the TURN allocation will fail
#
# The failure looks like a certificate problem, not a build-configuration
# problem, and it is invisible until a host actually points the engine at
# a TURN server: the CA is a valid PEM file, the file exists, and the
# error names the file rather than the cause.  Under wolfSSL 5.9.2 the
# symptom is `ASN_UNKNOWN_OID_E (-148)` out of
# `wolfSSL_CTX_load_verify_locations`, because the RSA signature
# algorithm's OID has no sum-id when RSA is compiled out.
#
# FORCE makes the option authoritative: no stale cache can silently
# disable it.  The same reasoning applies to WOLFSSL_IP_ALT_NAME below,
# which is already forced on for the same class of reason.
set(WOLFSSL_RSA "yes" CACHE BOOL "Enable RSA" FORCE)
set(WOLFSSL_DSA "no" CACHE BOOL "Disable DSA")
set(WOLFSSL_PSK "no" CACHE BOOL "Disable PSK")
set(WOLFSSL_ANON "no" CACHE BOOL "Disable Anonymous DH")
set(WOLFSSL_MD5 "no" CACHE BOOL "Disable MD5")
set(WOLFSSL_OLD_TLS "no" CACHE BOOL "Disable old TLS")
set(WOLFSSL_SRP "no" CACHE BOOL "Disable SRP")
set(WOLFSSL_SSH "no" CACHE BOOL "Disable SSH")
set(WOLFSSL_SFTP "no" CACHE BOOL "Disable SFTP")
# We need the X509 DER export + WOLFSSL_X509_STORE_CTX compat symbols
# (wolfSSL_X509_STORE_CTX_get_current_cert / wolfSSL_X509_get_der) so
# NimRTC can hash the peer's SPKI inside the verify callback.
set(WOLFSSL_OPENSSLEXTRA "yes" CACHE BOOL "Enable OpenSSL compatibility API")
set(WOLFSSL_OPENSSLALL "no" CACHE BOOL "Disable OpenSSL all")
# Disable wolfcrypt bench/test binaries — their source contains UTF-8
# literals that MSVC reads as CP1252 and fails to compile.
set(WOLFSSL_CRYPT_TESTS "no" CACHE BOOL "Disable wolfcrypt benchmark/test" FORCE)
set(WOLFSSL_CERTGEN "no" CACHE BOOL "Disable cert gen")
set(WOLFSSL_CERTREQ "no" CACHE BOOL "Disable cert req")
set(WOLFSSL_CERTEXT "no" CACHE BOOL "Disable cert ext")
set(WOLFSSL_KEYGEN "no" CACHE BOOL "Disable key gen")
set(WOLFSSL_QT "no" CACHE BOOL "Disable Qt")
set(WOLFSSL_HAPROXY "no" CACHE BOOL "Disable HAProxy")
set(WOLFSSL_APACHE_HTTPD "no" CACHE BOOL "Disable Apache HTTPD")
set(WOLFSSL_ERROR_QUEUE "no" CACHE BOOL "Disable error queue")
set(WOLFSSL_ASM "no" CACHE BOOL "Disable ASM")
set(WOLFSSL_DEBUG "no" CACHE BOOL "Disable debug")
set(WOLFSSL_WOLFSSH "no" CACHE BOOL "Disable wolfSSH")
set(WOLFSSL_OCSP "no" CACHE BOOL "Disable OCSP")
set(WOLFSSL_CRL "no" CACHE BOOL "Disable CRL")
set(WOLFSSL_CRL_MONITOR "no" CACHE BOOL "Disable CRL monitor")
set(WOLFSSL_OCSP_STAPLING "no" CACHE BOOL "Disable OCSP stapling")
set(WOLFSSL_SESSION_CERTS "no" CACHE BOOL "Disable session certs")
set(WOLFSSL_VERIFY_CALLBACK "no" CACHE BOOL "Disable verify callback")
set(WOLFSSL_CHECK_PRIVATE_KEY "no" CACHE BOOL "Disable check private key")
# Enable IP alternative names (RFC 6125 §6.4.4).
#
# The TURN-over-TLS client (RFC 6062) verifies the certificate the TURN
# server presents.  A TURN server is very often reached *by address*
# ("127.0.0.1", "::1"), and RFC 6125 §6.4.4 requires the reference
# identity to be matched against the certificate's `iPAddress` SAN in
# that case -- a `dNSName` match is not a substitute, and matching the
# CN is forbidden.
#
# wolfSSL only parses `iPAddress` SAN entries into a comparable form when
# WOLFSSL_IP_ALT_NAME is on; with it off the iPAddress entries are
# skipped during the alt-name walk and an IP reference identity can
# never match anything.  The TURN client therefore cannot verify a
# server addressed by IP without this option.
set(WOLFSSL_IP_ALT_NAME "yes" CACHE BOOL "Enable IP alternative names (RFC 6125)" FORCE)

# Enable Extended Master Secret (RFC 7627).  Required for DTLS-SRTP per
# RFC 5764 §5 ("the use of the Extended Master Secret extension is
# REQUIRED").  Chrome has enforced EMS since M76 — without this option
# wolfSSL silently drops the EMS extension and Chrome rejects the
# handshake with "EMS_REQUIRED".  The flag is force-exported via
# PUBLIC compile-definitions below so every consumer TU that includes
# <wolfssl/ssl.h> sees `HAVE_EXTENDED_MASTER_SECRET` defined.
set(WOLFSSL_EXTENDED_MASTER_SECRET "yes" CACHE BOOL "Enable EMS (RFC 7627)" FORCE)

# Enable HAVE_SECRET_CALLBACK — pulls in wolfSSL_CTX_set_keylog_callback()
# so NimRTC's dtls_wolfssl_session.cpp can register a NSS-format keylog
# callback via wolfSSL_CTX_set_keylog_callback().  Without this,
# wolfSSL doesn't expose the master_secret to us, which means we can't
# dump CLIENT_RANDOM lines for Wireshark to decrypt the DTLS stream.
# It's only active when NIMRTC_DTLS_KEYLOG is set (the C++ code gates
# the callback registration on the env var), so production builds pay
# a single function-pointer write cost and otherwise zero overhead.
# WOLFSSL_KEYLOG_EXPORT enables HAVE_SECRET_CALLBACK + SHOW_SECRETS +
# WOLFSSL_SSLKEYLOGFILE internally (see wolfSSL CMakeLists.txt:2685).
# We also export HAVE_SECRET_CALLBACK publicly so our dtls TU that
# gates the callback registration on the #ifdef sees the macro.
set(WOLFSSL_KEYLOG_EXPORT "yes" CACHE BOOL "Enable NSS keylog export (Chrome interop debug)" FORCE)

# Enable KEEP_PEER_CERT so we can call wolfSSL_get_peer_certificate() after
# a successful handshake to extract and SPKI-pin the peer cert fingerprint.
# This is required by WebRTC's SDP "a=fingerprint" semantics (RFC 8122).
# wolfSSL adds -DKEEP_PEER_CERT to CMAKE_C_FLAGS when this is set.
set(WOLFSSL_KEEP_PEER_CERT "yes" CACHE BOOL "Keep peer certificate after handshake")

# Don't build wolfssl's example servers / tests (server.c, echoclient.c,
# test.h, etc.).  Those source files contain hard-coded UTF-8 byte
# sequences (emoji / Chinese sample log strings) which MSVC reads as
# CP1252 by default and fails with:
#   error C2001: newline in constant
# at every example compile.  We only need libwolfssl for DTLS.
set(WOLFSSL_EXAMPLES "no" CACHE BOOL "Disable wolfssl examples" FORCE)
set(WOLFSSL_TEST_SUBMIT "no" CACHE BOOL "Disable wolfssl tests" FORCE)

# NIMRTC CI NOTE: wolfSSL upstream (tested with 5.9.2) contains
# old-style C casts and other warnings that trigger -Wold-style-cast
# and related flags under NIMRTC_WARNINGS_AS_ERRORS=ON on Apple Clang 15.
# We suppress -Werror for the wolfSSL build tree only; NimRTC targets
# outside this block are unaffected and still get -Werror from
# nimrtc_apply_options().
set(_nimrtc_werror_backup ${NIMRTC_WARNINGS_AS_ERRORS})
set(NIMRTC_WARNINGS_AS_ERRORS OFF)

# 添加 wolfSSL 官方构建
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
add_subdirectory(${_src_dir} wolfssl_build)

set(NIMRTC_WARNINGS_AS_ERRORS ${_nimrtc_werror_backup})
unset(_nimrtc_werror_backup)

# 强制启用 KEEP_PEER_CERT，使 wolfSSL 在握手完成后保留 peer X509 证书。
# 这是 WebRTC SDP fingerprint 校验的必要条件：握手后调
# wolfSSL_get_peer_certificate() + wc_GetSubjectPubKeyInfoDerFromCert() 来
# 计算 RFC 8122 规定的 SPKI SHA-256，再与应用层存储的 expected fingerprint 对比。
#
# 重要：必须用 PUBLIC，否则在多目标 MSVC 工程中只有 wolfssl 自己看得到这个宏，
# 其他 include <wolfssl/ssl.h> 的 .cpp（如 nimrtc_dtls）仍按未定义编译，
# 就会找不到 wolfSSL_get_peer_certificate/wolfSSL_X509_free/wolfSSL_X509_get_der。
target_compile_definitions(wolfssl PUBLIC KEEP_PEER_CERT)

# The NSS keylog must not land in the repository root.
#
# wolfSSL's `WOLFSSL_SSLKEYLOGFILE_OUTPUT` defaults to the RELATIVE path
# "sslkeylog.log" (see wolfssl/internal.h), and it is resolved against the
# PROCESS's working directory.  Every tool that runs from the top of the
# tree -- tools/run_soak_impaired.py, scripts/run-soak-daily.ps1, the e2e
# harnesses -- has the repository root as its CWD, so the keylog lands
# there.  The release freeze checklist treats a keylog at the root as a
# forbidden artifact (scripts/check-release-freeze.sh, the `root` check), so
# the file has to be directed at the build tree instead.
#
# The path is ABSOLUTE (CMAKE_BINARY_DIR) rather than relative on purpose:
# a relative "build/sslkeylog.log" would still resolve against whatever
# CWD the binary happens to inherit, which is exactly the fragility that
# put the file at the root in the first place.
#
# This is a PRIVATE definition on purpose.  The macro is consumed by
# wolfSSL's own translation units (src/ssl.c, src/tls13.c) and must not
# leak into NimRTC's consumers, which have their own keylog writer
# (NIMRTC_DTLS_KEYLOG -> diag::write_keylog_line in
# src/modules/dtls/backends/wolfssl/src/dtls_wolfssl_session.cpp).
target_compile_definitions(wolfssl PRIVATE
    "WOLFSSL_SSLKEYLOGFILE_OUTPUT=\"${CMAKE_BINARY_DIR}/sslkeylog.log\"")

# Public re-export of HAVE_SECRET_CALLBACK so NimRTC's dtls TU sees the
# same macro as wolfSSL itself and can gate its keylog-callback
# registration block on `#ifdef HAVE_SECRET_CALLBACK`.  This is only
# active when the WOLFSSL_KEYLOG_EXPORT option above is "yes" (set via
# this CMakeLists.txt).  We deliberately don't also re-export
# SHOW_SECRETS — that one prints plaintext secrets to stderr from
# inside wolfSSL and we don't want it leaking into normal builds.
target_compile_definitions(wolfssl PUBLIC HAVE_SECRET_CALLBACK)

# 创建项目规范的目标名
if(NOT TARGET nimrtc_vendor_wolfssl)
    add_library(nimrtc_vendor_wolfssl ALIAS wolfssl)
endif()
if(NOT TARGET nimrtc::vendor::wolfssl)
    add_library(nimrtc::vendor::wolfssl ALIAS wolfssl)
endif()

# Force synchronous PDB writes to fix MSB6003 / C1041 PDB contention errors
# when multiple CL.exe processes try to write to the same .pdb during parallel builds.
if(MSVC)
    target_compile_options(wolfssl PRIVATE /FS)
endif()
