/**
 * Copyright (c) 2020-2022 Paul-Louis Ageneau
 *
 * This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at https://mozilla.org/MPL/2.0/.
 */

#ifndef JUICE_H
#define JUICE_H

#ifdef __cplusplus
extern "C" {
#endif

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifndef JUICE_STATIC // dynamic library
#  ifdef _WIN32
#    ifdef JUICE_EXPORTS
#      define JUICE_EXPORT __declspec(dllexport) // building the library
#    else
#      define JUICE_EXPORT __declspec(dllimport) // using the library
#    endif
#  else // not WIN32
#    if defined(__has_attribute)
#      if __has_attribute(visibility)
#        define JUICE_EXPORT __attribute__((visibility("default")))
#      endif
#    endif
#  endif
#endif
#ifndef JUICE_EXPORT
#  define JUICE_EXPORT
#endif

#define JUICE_ERR_SUCCESS 0
#define JUICE_ERR_INVALID -1   // invalid argument
#define JUICE_ERR_FAILED -2    // runtime error
#define JUICE_ERR_NOT_AVAIL -3 // element not available
#define JUICE_ERR_IGNORED -4   // ignored
#define JUICE_ERR_AGAIN -5     // buffer full
#define JUICE_ERR_TOO_LARGE -6 // datagram too large

// ICE Agent

#define JUICE_MAX_ADDRESS_STRING_LEN 64
#define JUICE_MAX_CANDIDATE_SDP_STRING_LEN 256
#define JUICE_MAX_SDP_STRING_LEN 4096

typedef struct juice_agent juice_agent_t;

typedef enum juice_state {
	JUICE_STATE_DISCONNECTED = 0,
	JUICE_STATE_GATHERING,
	JUICE_STATE_CONNECTING,
	JUICE_STATE_CONNECTED,
	JUICE_STATE_COMPLETED,
	JUICE_STATE_FAILED
} juice_state_t;

typedef void (*juice_cb_state_changed_t)(juice_agent_t *agent, juice_state_t state, void *user_ptr);
typedef void (*juice_cb_candidate_t)(juice_agent_t *agent, const char *sdp, void *user_ptr);
typedef void (*juice_cb_gathering_done_t)(juice_agent_t *agent, void *user_ptr);
typedef void (*juice_cb_recv_t)(juice_agent_t *agent, const char *data, size_t size,
                                void *user_ptr);

// Called on the ICE thread whenever an authenticated STUN Binding request
// is accepted on a check entry, i.e. the peer is asserting ICE consent
// (RFC 7675 §5.2). NimRTC extension, see
// src/third_party/libjuice/patches/0005-binding-request-callback.patch.
typedef void (*juice_cb_binding_request_t)(juice_agent_t *agent, void *user_ptr);

typedef struct juice_mux_binding_request {
	const char *local_ufrag;
	const char *remote_ufrag;

	const char *address;
	uint16_t port;
} juice_mux_binding_request_t;

typedef void (*juice_cb_mux_incoming_t)(const juice_mux_binding_request_t *info, void *user_ptr);

// The transport a TURN server is reached over.
//
// RFC 8656 section 3 allows the TURN messages between the client and the
// server to be carried over UDP, TCP, TLS over TCP, or DTLS over UDP.
//
// Note that "TURN over TCP" here means the *control connection* to the
// TURN server is a TCP stream, while the relayed transport address
// allocated by the server remains a UDP transport towards the peer
// (RFC 8656 section 2).  This is different from RFC 6062, which
// describes TCP *allocations*.
typedef enum juice_turn_transport {
	JUICE_TURN_TRANSPORT_UDP = 0, // plain TURN over UDP (RFC 5766)
	JUICE_TURN_TRANSPORT_TCP,     // TURN over TCP (RFC 8656 section 12)
	JUICE_TURN_TRANSPORT_TLS      // TURN over TLS (RFC 8656 section 12)
} juice_turn_transport_t;

// The TLS transport seam (NimRTC extension, see
// src/third_party/libjuice/patches/0002-turn-tls-transport.patch).
//
// libjuice owns the TURN protocol but not a TLS stack: it would have to
// carry one in the vendored tree, and a vendored MPL-2.0 tree is the
// wrong place for it.  The host instead supplies the TLS client, and
// libjuice uses it for the *control connection* only.
//
// The contract is deliberately narrow:
//
//   - `connect` wraps an already-connected socket in a TLS session and
//     returns a session handle, or NULL on failure.  It must not block
//     indefinitely: the caller polls it.
//
//   - `handshake` advances the handshake.  It returns 1 when the
//     session is established, 0 when it still needs to make progress
//     (the caller should wait for readability and retry), and -1 on
//     failure.
//
//   - `read` / `write` transfer bytes.  They return the number of bytes
//     transferred, 0 when the operation would block, and -1 on failure.
//
// The implementation must be **stream oriented**: a `write` of N bytes
// may transfer fewer, and a `read` may return fewer bytes than
// requested.  libjuice's framing is self-delimiting (RFC 8656 sections
// 12.4 / 12.5), so partial messages are handled by the caller.
//
// The ops are only consulted for JUICE_TURN_TRANSPORT_TLS.  A NULL ops
// pointer, or a NULL `connect`, means "TLS is not available", and the
// TURN entry then fails to allocate rather than silently falling back
// to plain TCP -- a silent downgrade is the defect this seam exists to
// prevent.
typedef struct juice_turn_tls_ops {
	void *ctx;

	// Wrap an already-connected socket in a TLS session.
	//
	// `socket_fd` is a connected, non-blocking TCP socket.  The
	// implementation takes ownership of it: on success the session
	// owns the socket, and on failure the implementation must close it.
	//
	// `host` is the host name that was resolved (for diagnostics and
	// as the default certificate name), `port` the server port, and
	// `server_name` the name to present as SNI and to verify the
	// certificate against.  `server_name` may be empty, in which case
	// `host` is used.
	void *(*connect)(void *ctx, int socket_fd, const char *host, uint16_t port,
	                 const char *server_name);

	// Advance the handshake.  1 = established, 0 = pending, -1 = failed.
	int (*handshake)(void *session);

	// Read up to `size` bytes.  Returns the count, 0 if it would block,
	// or -1 on failure.
	int (*read)(void *session, char *buf, size_t size);

	// Write up to `size` bytes.  Returns the count, 0 if it would block,
	// or -1 on failure.
	int (*write)(void *session, const char *buf, size_t size);

	// Close and release the session.
	void (*close)(void *session);
} juice_turn_tls_ops_t;

typedef struct juice_turn_server {
	const char *host;
	const char *username;
	const char *password;
	uint16_t port;
	juice_turn_transport_t transport;

	// The name presented as SNI and verified against the server's
	// certificate when `transport` is JUICE_TURN_TRANSPORT_TLS.
	//
	// NULL means "use `host`", which is the right default when the
	// host name is also the name in the certificate.
	const char *server_name;
} juice_turn_server_t;

// Why the last TURN allocation failed (NimRTC extension, see
// src/third_party/libjuice/patches/0003-turn-allocation-failure-reason.patch).
//
// Upstream libjuice reports a failed allocation only through the log: the
// Allocate response's error code is consumed inside
// agent_process_turn_allocate() and the entry is simply marked FAILED.  A
// host that wants to tell "the server refused my credentials" from "the
// server is unreachable" from "the transport could not be opened" cannot
// do so, because all three look identical from the outside.
//
// The classification happens here, in the only place that knows the
// context: 401 is a credential problem, 438 is a stale nonce, and the
// agent_turn_state_t::failed flag is a transport problem.  The host gets
// the *category*, not the raw STUN error code -- the raw code table is
// libjuice's business, and a host-facing surface should not leak it.
typedef enum juice_turn_failure {
	JUICE_TURN_FAILURE_NONE = 0,      // no allocation has failed
	JUICE_TURN_FAILURE_UNAUTHORIZED,  // 401: the server refused the credentials
	JUICE_TURN_FAILURE_STALE_NONCE,   // 438: the nonce went stale
	JUICE_TURN_FAILURE_TRANSPORT,     // the transport could not be opened at all
	JUICE_TURN_FAILURE_ALLOCATE,      // any other Allocate error
} juice_turn_failure_t;

typedef enum juice_concurrency_mode {
	JUICE_CONCURRENCY_MODE_POLL = 0, // Connections share a single thread
	JUICE_CONCURRENCY_MODE_MUX,      // Connections are multiplexed on a single UDP socket
	JUICE_CONCURRENCY_MODE_THREAD,   // Each connection runs in its own thread
} juice_concurrency_mode_t;

typedef struct juice_config {
	juice_concurrency_mode_t concurrency_mode;

	const char *stun_server_host;
	uint16_t stun_server_port;

	juice_turn_server_t *turn_servers;
	int turn_servers_count;

	// The TLS client used for TURN-over-TLS control connections.
	// NULL (the default) means TURN-over-TLS is unavailable: a TURN
	// server configured with JUICE_TURN_TRANSPORT_TLS then fails to
	// allocate instead of silently downgrading to plain TCP.
	const juice_turn_tls_ops_t *turn_tls_ops;

	const char *bind_address;

	uint16_t local_port_range_begin;
	uint16_t local_port_range_end;

	juice_cb_state_changed_t cb_state_changed;
	juice_cb_candidate_t cb_candidate;
	juice_cb_gathering_done_t cb_gathering_done;
	juice_cb_recv_t cb_recv;

	// Optional RFC 7675 consent liveness notification (see
	// patches/0005-binding-request-callback.patch). NULL preserves
	// upstream behaviour.
	juice_cb_binding_request_t cb_binding_request;

	void *user_ptr;

} juice_config_t;

JUICE_EXPORT juice_agent_t *juice_create(const juice_config_t *config);
JUICE_EXPORT void juice_destroy(juice_agent_t *agent);

JUICE_EXPORT int juice_gather_candidates(juice_agent_t *agent);
JUICE_EXPORT int juice_get_local_description(juice_agent_t *agent, char *buffer, size_t size);
JUICE_EXPORT int juice_set_remote_description(juice_agent_t *agent, const char *sdp);
JUICE_EXPORT int juice_add_remote_candidate(juice_agent_t *agent, const char *sdp);
JUICE_EXPORT int juice_add_turn_server(juice_agent_t *agent, const juice_turn_server_t *turn_server);
JUICE_EXPORT int juice_set_remote_gathering_done(juice_agent_t *agent);
JUICE_EXPORT int juice_send(juice_agent_t *agent, const char *data, size_t size);
JUICE_EXPORT int juice_send_diffserv(juice_agent_t *agent, const char *data, size_t size, int ds);
JUICE_EXPORT juice_state_t juice_get_state(juice_agent_t *agent);
JUICE_EXPORT int juice_get_selected_candidates(juice_agent_t *agent, char *local, size_t local_size,
                                               char *remote, size_t remote_size);
JUICE_EXPORT int juice_get_selected_addresses(juice_agent_t *agent, char *local, size_t local_size,
                                              char *remote, size_t remote_size);

/** Does the live send path cross a TURN relay?
 *
 *  This is NOT the same question as "does the selected pair name a relay
 *  candidate at either end".  The pair is what the agent nominated; the
 *  path is where the bytes actually go.
 *
 *  They diverge when the peer sends its connectivity checks through its
 *  relay allocation: the checks arrive from the relay's transport
 *  address, and an agent that has not yet learned the peer's candidate
 *  list records that address as a peer-reflexive candidate.  A
 *  peer-reflexive candidate outranks a relay candidate (RFC 8445
 *  §5.1.2.1), so the agent may nominate a pair whose two ends are both
 *  typed "host" while the media still crosses the relay.
 *
 *  This function answers about the path: it reports whether the entry
 *  that carries the traffic goes out through a relay allocation.
 *
 *  @return 1 if the live path is relayed, 0 if it is direct, and a
 *          negative value on error. */
JUICE_EXPORT int juice_is_selected_path_relayed(juice_agent_t *agent);
JUICE_EXPORT int juice_set_local_ice_attributes(juice_agent_t *agent, const char *ufrag, const char *pwd);
JUICE_EXPORT const char *juice_state_to_string(juice_state_t state);
JUICE_EXPORT juice_turn_failure_t juice_get_turn_failure(juice_agent_t *agent);
JUICE_EXPORT int juice_mux_listen(const char *bind_address, int local_port, juice_cb_mux_incoming_t cb, void *user_ptr);

// ICE server

typedef struct juice_server juice_server_t;

typedef struct juice_server_credentials {
	const char *username;
	const char *password;
	int allocations_quota;
} juice_server_credentials_t;

typedef struct juice_server_config {
	juice_server_credentials_t *credentials;
	int credentials_count;

	int max_allocations;
	int max_peers;

	const char *bind_address;
	const char *external_address;
	uint16_t port;

	// Port for the TURN-over-TCP listener (RFC 8656 section 12).
	//
	// Zero means "no TCP listener".  When set, the server additionally
	// accepts TURN control connections over TCP on that port.
	uint16_t tcp_port;

	uint16_t relay_port_range_begin;
	uint16_t relay_port_range_end;

	const char *realm;

} juice_server_config_t;

JUICE_EXPORT juice_server_t *juice_server_create(const juice_server_config_t *config);
JUICE_EXPORT void juice_server_destroy(juice_server_t *server);

JUICE_EXPORT uint16_t juice_server_get_port(juice_server_t *server);
JUICE_EXPORT int juice_server_add_credentials(juice_server_t *server,
                                              const juice_server_credentials_t *credentials,
                                              unsigned long lifetime_ms);

// Logging

typedef enum juice_log_level {
	JUICE_LOG_LEVEL_VERBOSE = 0,
	JUICE_LOG_LEVEL_DEBUG,
	JUICE_LOG_LEVEL_INFO,
	JUICE_LOG_LEVEL_WARN,
	JUICE_LOG_LEVEL_ERROR,
	JUICE_LOG_LEVEL_FATAL,
	JUICE_LOG_LEVEL_NONE
} juice_log_level_t;

typedef void (*juice_log_cb_t)(juice_log_level_t level, const char *message);

JUICE_EXPORT void juice_set_log_level(juice_log_level_t level);
JUICE_EXPORT void juice_set_log_handler(juice_log_cb_t cb);

#ifdef __cplusplus
}
#endif

#endif
