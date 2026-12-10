#pragma once


// Stability classification: NIMRTC_API_STABLE (visual marker;
// see ADR-015 / docs/plan/v0.13-plan.md). Per-symbol sweep is
// a v0.13.x follow-up.
#include <nimrtc/core/api_version.hpp>
#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include <nimrtc/core/bytes.hpp>
#include <nimrtc/core/error.hpp>
#include <nimrtc/core/time.hpp>

// =============================================================================
// nimrtc::rtp
// -----------------------------------------------------------------------------
// RTP (RFC 3550) packet parse and build.
// RTCP SR/RR/NACK/REMB types are declared here but not implemented in P0.
// Implementation lands in P1 (Agent 1).
// =============================================================================
namespace nimrtc::rtp {

NIMRTC_API_STABLE inline constexpr std::uint8_t kVersion = 2;

// -----------------------------------------------------------------------------
// Extension element (RFC 5285)
// -----------------------------------------------------------------------------
// -----------------------------------------------------------------------------
// Extension element (RFC 5285). abs-send-time and transport-wide-CC
// (RFC 8888) are layered on top of this; see parse_*_extension below.
// -----------------------------------------------------------------------------
struct NIMRTC_API_STABLE Extension {
    std::uint16_t type = 0;          // 1..14 for one-byte form; 1..255 for two-byte
    core::ByteSpan data{};           // payload bytes (NOT including the type byte)
};

// -----------------------------------------------------------------------------
// RFC 5285 / RFC 8285 header-extension profiles
// -----------------------------------------------------------------------------

/** Profile id of the RFC 5285 §4.2 one-byte header extension
 *  (element id 1..14 packed into the high nibble of the element's first
 *  byte).  This is the profile Chrome / libwebrtc use for the
 *  abs-send-time extension. */
NIMRTC_API_STABLE inline constexpr std::uint16_t kExtProfileOneByte = 0xBEDE;

/** Profile id of the RFC 8285 two-byte header extension (element id
 *  0..255, one explicit length byte per element). */
NIMRTC_API_STABLE inline constexpr std::uint16_t kExtProfileTwoByte = 0x1000;

/** Highest element id that fits the RFC 5285 one-byte form. */
NIMRTC_API_STABLE inline constexpr std::uint16_t kExtProfileOneByteMaxId = 14;

/** The RTP Stream Identifier header extension URI (RFC 8852 §4.3).
 *
 *  This is the extension that binds a *rid* — the name the SDP gives a
 *  simulcast layer (`a=rid:<id> send`, RFC 8851) — to the RTP packets
 *  that carry that layer.  RFC 8853 §5.5 requires simulcast streams to
 *  be related on the RTP level through RtpStreamId (RFC 8852); without
 *  this extension the peer sees three named layers and cannot tell
 *  which packets belong to which one.
 *
 *  The payload is the ASCII rid itself, not null terminated (RFC 8852
 *  §3.3). */
NIMRTC_API_STABLE inline constexpr std::string_view kRtpStreamIdUri =
    "urn:ietf:params:rtp-hdrext:sdes:rtp-stream-id";

/** The extension id we advertise for the RTP Stream Identifier.
 *
 *  RFC 5285 §6 negotiates the id per direction, so this is only "the
 *  id *we* use".  Id 2 is the id Chrome has used for this extension on
 *  its video m-lines, and it does not collide with the other ids that
 *  share the same m-section: abs-send-time (4) and — on the audio
 *  m-line — ssrc-audio-level (1).  All three fit the RFC 8285 one-byte
 *  form, so a packet carrying both abs-send-time and the stream id
 *  stays a single 0xBEDE block (RFC 8285 §4.1.2 forbids mixing the
 *  one-byte and two-byte profiles in one packet). */
NIMRTC_API_STABLE inline constexpr std::uint16_t kRtpStreamIdDefaultLocalId = 2;

/** The longest rid an RTP Stream Identifier element may carry.
 *
 *  RFC 8851 §10 grammar: `1*(alpha-numeric / "-" / "_")` — no length
 *  cap in the grammar itself.  The element data limit is set by the
 *  header form: the one-byte form (RFC 8285 §4.2) carries at most 16
 *  bytes, the two-byte form (§4.3) at most 255.  255 is the storage
 *  bound; rids longer than 16 simply force the two-byte form. */
NIMRTC_API_STABLE inline constexpr std::size_t kRtpStreamIdMaxLen = 255;

/** Locate the RFC 5285 / RFC 8285 extension element carrying `id` inside a
 *  parsed RTP header-extension block.
 *
 *  @param ext_block  the extension *data* — i.e. `PacketView::extension->data`,
 *                    which excludes the 4-byte extension header.
 *  @param profile    the 16-bit profile id carried by that header —
 *                    i.e. `PacketView::extension->type`.
 *  @param id         the negotiated extension id to look for.
 *
 *  Returns the element payload (without the id / length prefix) or a
 *  failure (`NotFound` when the block simply does not carry `id`,
 *  `ProtocolError` when the block is malformed or the profile is
 *  unknown).
 *
 *  The extension id is *negotiated* per direction (RFC 5285 §6): the id a
 *  peer uses on the wire is the one it advertised in its own SDP, so the
 *  lookup is parameterised by id rather than hard-coding one.
 */
NIMRTC_API_STABLE core::Result<core::ByteSpan>
    find_extension_element(core::ByteSpan ext_block,
                           std::uint16_t profile,
                           std::uint16_t id);

// -----------------------------------------------------------------------------
// WebRTC abs-send-time (RFC 5285 one-byte form; the historical local id
// used throughout this module is 1).
// 24-bit absolute timestamp; the `24mhz` field name is the legacy name
// kept for ABI stability — the timeline seam interprets the same 24 bits
// at 65536 Hz (see nimrtc/rtp/timeline.hpp `kAbsSendTimeClockRateHz`).
// Wrapping is handled by the assignment operator (caller may store the
// 32-bit-aligned value here).
// -----------------------------------------------------------------------------
struct NIMRTC_API_STABLE AbsSendTime {
    std::uint32_t send_time_24mhz = 0;
};

// -----------------------------------------------------------------------------
// transport-wide CC feedback packet (PT = RTPFB, FMT = 15).
//
// Format: draft-holmer-rmcat-transport-wide-cc-extensions-01.  This is NOT
// RFC 8888 -- RFC 8888 is the Common Control Feedback Format (CCFB, FMT = 11),
// a different feedback format with a different reference-time encoding.
//
// Wire layout:
//
//   0                   1                   2                   3
//   0 1 2 3 4 5 6 7 8 9 0 1 2 3 4 5 6 7 8 9 0 1 2 3 4 5 6 7 8 9 0 1
//  +-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
//  |V=2|P|  FMT=15 |    PT=205     |           length              |
//  +-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
//  |                     SSRC of packet sender                     |
//  +-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
//  |                      SSRC of media source                     |
//  +-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
//  |      base sequence number     |      packet status count      |
//  +-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
//  |                 reference time                | fb pkt. count |
//  +-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
//  |          packet chunk         |         packet chunk          |
//  +-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
//  |          recv delta           |          recv delta           |
//  +-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
//  |          recv delta           |         zero padding          |
//  +-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
//
// Time units (normative; see ADR-018):
//   * the 24-bit reference time is in multiples of 64 ms;
//   * each receive delta is in multiples of 250 us.
//
// The reference time is an arbitrary sender-chosen base: only *differences*
// between reference times are meaningful, so the field is used to build a
// per-packet arrival-time *series* (a trend), never an absolute wall clock.
//
// The packet chunks come first and are followed by the whole receive-delta
// list; the deltas are ordered by the packets they belong to, and their
// width is determined by the packet's status symbol (8-bit for a small
// delta, 16-bit for a large/negative delta, absent for the two symbols that
// carry no delta).
//
// `packets` has length = packet_status_count; one element per RTP packet,
// in seq order starting at base_seq (modulo 2^16).
// -----------------------------------------------------------------------------
/// The status of one packet inside a transport-cc feedback message.
///
/// The value is the wire *symbol* of the packet's status
/// (draft-holmer-rmcat-transport-wide-cc-extensions-01 §3.1.1) and it fully
/// determines the width of the receive delta that follows:
///
///   * `NotReceived` (0) — the packet did not arrive; **no delta follows**.
///     (It may not have been lost — it may simply not have arrived yet.)
///   * `Received` (1) — the packet arrived; the receive delta is **8-bit
///     unsigned**, i.e. 0 .. 255 ticks of 250 µs (0 .. 63.75 ms).  This is
///     the wire's "received, small delta" symbol.
///   * `ReceivedSmall` (2) — the packet arrived; the receive delta is
///     **16-bit signed**, i.e. -32768 .. 32767 ticks of 250 µs
///     (-8192.0 .. 8191.75 ms).  This is the wire's "received, large or
///     negative delta" symbol.
///   * `ReceivedNoDelta` (3) — the packet arrived, but no receive delta is
///     reported for it.  **No delta follows.**
///
/// NOTE on the names: `ReceivedSmall` is the enumerator that carries the
/// *large* delta — the names predate the wire format being implemented
/// correctly and are kept as-is because this enum is NIMRTC_API_STABLE
/// (ADR-015) and renaming them would be a breaking change.  The enumerator
/// names are historical; the **numeric value** is the normative wire symbol,
/// and the value alone tells you the delta width (1 -> 1 byte, 2 -> 2 bytes,
/// 0 and 3 -> no delta).  A future MAJOR cycle may rename them.
enum class NIMRTC_API_STABLE PacketStatus : std::uint8_t {
    NotReceived   = 0,
    Received      = 1,
    ReceivedSmall = 2,
    ReceivedNoDelta = 3,
};
struct NIMRTC_API_STABLE TransportCcPacketStatus {
    /// The packet's status symbol (see `PacketStatus`).
    PacketStatus status    = PacketStatus::NotReceived;

    /// The receive delta in 250 µs ticks.
    ///
    /// The delta is *relative to the previous received packet*; for the
    /// first received packet in a feedback message it is relative to the
    /// feedback message's reference time.  It is only meaningful when
    /// `status` is `Received` (small) or `ReceivedSmall` (large/negative) —
    /// both other symbols carry no delta, and the field is then 0.
    std::int16_t delta_250us = 0;
};
struct NIMRTC_API_STABLE TransportCcFeedback {
    std::uint32_t sender_ssrc = 0;
    std::uint32_t media_ssrc  = 0;
    std::uint16_t base_seq    = 0;
    std::uint16_t packet_status_count = 0;
    /// The 24-bit reference time, in multiples of 64 ms.
    ///
    /// NOTE: the field *name* predates the unit being pinned down and says
    /// "24mhz", which is wrong -- the unit is 64 ms, not 24 MHz.  The name is
    /// kept because the field is NIMRTC_API_STABLE (ADR-015) and renaming it
    /// would be a breaking change; the semantics are documented here and in
    /// ADR-018.  A future MAJOR cycle may rename it to `reference_time_64ms`.
    std::uint32_t reference_time_24mhz = 0;

    /// `reference_time_24mhz` converted to milliseconds (64 ms per tick).
    ///
    /// Provided so callers do not each re-derive the unit.  The value is
    /// only meaningful *relative* to another reference time: it is an
    /// arbitrary sender-chosen base, not a wall clock.
    std::uint64_t reference_time_ms = 0;

    /// The 8-bit feedback-packet counter that follows the reference time on
    /// the wire.  It is incremented by the sender for every feedback packet
    /// and is used to detect feedback-packet loss.
    std::uint8_t feedback_packet_count = 0;

    /// One element per reported packet, in sequence order starting at
    /// `base_seq` (modulo 2^16).
    std::vector<TransportCcPacketStatus> packets;
};


// -----------------------------------------------------------------------------
// PacketView — non-owning view into a parsed RTP packet.
// The caller must keep the underlying bytes alive for as long as the view is used.
// -----------------------------------------------------------------------------
struct NIMRTC_API_STABLE PacketView {
    core::ByteSpan raw{};            // entire packet including header
    core::ByteSpan payload{};        // bytes after header+CSRC+extension

    std::uint32_t ssrc            = 0;
    std::uint16_t seq             = 0;
    std::uint32_t timestamp       = 0;
    std::uint8_t  payload_type    = 0;
    bool          marker          = false;

    std::vector<std::uint32_t> csrc;          // contributing source IDs
    std::optional<Extension>   extension;     // RFC 5285 header extension (at most one)

    // Parsed extension elements (RFC 5285). Populated when at least one
    // extension URI has been declared via Parser::declare_extension_uri();
    // otherwise left empty and only `extension.data` carries raw bytes.
    //
    //   extmap_uri[id] -> the URI declared for that extension id, or "" if
    //   the id has no declared URI.
    std::map<std::uint16_t, std::string> extmap_uri;

    // Capture-time / arrival-time metadata (set by caller; default unset).
    // §8.4 hook: arrival is the monotonic-clock time the packet was *received*
    // by the network thread, before any queueing.
    std::optional<core::TimePoint> arrival;
};

// -----------------------------------------------------------------------------
// Forward declarations for RTCP types — the full definitions appear below
// (after the Parser class). Doing it this way lets Parser methods reference
// SenderReport / ReceiverReport / NackPacket in their signatures without
// forcing the structs to come first.
// -----------------------------------------------------------------------------
struct SenderReport;
struct ReceiverReport;
struct NackPacket;

// -----------------------------------------------------------------------------
// Parser — parses a raw RTP packet or RTCP compound packet into the matching
// view/struct. Stateless; returns ProtocolError on malformed input.
// -----------------------------------------------------------------------------
class NIMRTC_API_STABLE Parser {
public:
    Parser();

    // Out-of-line destructor (pImpl idiom): must be where Impl is complete so
    // that ~unique_ptr<Impl> compiles in TUs that only see the header.
    ~Parser();

    // RTP packet parse (RFC 3550 + RFC 5285 extensions).
    // Sequence-number ordering / jitter validation lives in modules/jb.
    core::Result<PacketView> parse(core::ByteSpan raw) const;

    // Extension URI registry (RFC 5285).
    void declare_extension_uri(std::uint16_t type, std::string_view uri);
    void clear_extension_uris();
    std::size_t declared_extension_uri_count() const noexcept;
    std::optional<std::string_view>
        declared_extension_uri(std::uint16_t type) const noexcept;

    // RTCP parse methods (RFC 3550 §6).
    core::Result<SenderReport>   parse_sr  (core::ByteSpan raw) const;
    core::Result<ReceiverReport> parse_rr  (core::ByteSpan raw) const;
    core::Result<NackPacket>     parse_nack(core::ByteSpan raw) const;
    core::Result<TransportCcFeedback> parse_transport_cc(core::ByteSpan raw) const;
    core::Result<void> parse_abs_send_time_extension(core::ByteSpan ext_data, AbsSendTime& out) const;
    core::Result<std::size_t> build_abs_send_time_extension(AbsSendTime t, core::MutableByteSpan out) const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// -----------------------------------------------------------------------------
// PacketBuilder — builds raw RTP packets (one-shot, call reset() to reuse).
// -----------------------------------------------------------------------------
class NIMRTC_API_STABLE PacketBuilder {
public:
    PacketBuilder& set_ssrc(std::uint32_t v) noexcept;
    PacketBuilder& set_seq(std::uint16_t v) noexcept;
    PacketBuilder& set_timestamp(std::uint32_t v) noexcept;
    PacketBuilder& set_payload_type(std::uint8_t v) noexcept;
    PacketBuilder& set_marker(bool v) noexcept;
    PacketBuilder& add_csrc(std::uint32_t v);

    PacketBuilder& set_extension(std::uint16_t type, core::ByteSpan data);
    PacketBuilder& set_abs_send_time(AbsSendTime t) noexcept;

    /** Emit abs-send-time under a *negotiated* extension id.
     *
     *  RFC 5285 §6: the extension id is negotiated per direction — the id
     *  the peer expects on the wire is the one it advertised in its SDP.
     *  Ids 1..14 use the RFC 5285 one-byte form (profile 0xBEDE); ids
     *  15..255 use the RFC 8285 two-byte form (profile 0x1000).
     *
     *  `id == 0` is invalid and is treated as 1 (the historical default).
     */
    PacketBuilder& set_abs_send_time(AbsSendTime t, std::uint16_t id) noexcept;

    /** The extension id the abs-send-time element will be emitted under. */
    std::uint16_t abs_send_time_ext_id() const noexcept { return abs_send_time_id_; }

    /** Emit the RTP Stream Identifier under a *negotiated* extension id.
     *
     *  RFC 8852 §3.3 defines the element: the payload is the rid itself,
     *  ASCII encoded and **not** null terminated.  RFC 8853 §5.5 requires
     *  simulcast streams to be related on the RTP level through this
     *  identifier, so a packet that carries a simulcast layer must carry
     *  the layer's rid — without it the peer sees the layer names in the
     *  SDP and cannot tell which packets belong to which layer.
     *
     *  The element is composed with the abs-send-time element into a
     *  *single* extension block when both are present: RFC 8285 §4.1.2
     *  forbids mixing the one-byte and the two-byte header form in one
     *  packet, so the two elements have to share a profile.  The block
     *  uses the one-byte form (profile 0xBEDE) when every element fits
     *  it, and the two-byte form (profile 0x1000) otherwise.
     *
     *  @param rid  The layer's rid (RFC 8851 §10: alphanumeric, "-" or
     *              "_").  An empty rid clears the element.
     *  @param id   The negotiated extension id.  `id == 0` clears it.
     *
     *  The rid is copied into the builder's own inline storage, so the
     *  caller's string need not outlive the call and the build path
     *  performs no heap allocation.
     */
    PacketBuilder& set_rtp_stream_id(std::string_view rid,
                                     std::uint16_t id) noexcept;

    /** The extension id the stream-id element will be emitted under
     *  (0 when no stream id is set). */
    std::uint16_t rtp_stream_id_ext_id() const noexcept { return rid_id_; }

    /** The rid that will be emitted (empty when no stream id is set). */
    std::string_view rtp_stream_id() const noexcept {
        return std::string_view{rid_.data(), rid_len_};
    }

    PacketBuilder& clear_extension() noexcept;
    PacketBuilder& set_payload(core::ByteSpan data);
    PacketBuilder& set_padding(std::size_t bytes);

    // Serialise into a fresh buffer. Internal state is preserved; call
    // reset() explicitly if you want to discard.
    core::ByteBuffer build() const;

    /// Serialise into a caller-provided buffer — the allocation-free
    /// form of `build()`.
    ///
    /// The caller owns the storage and keeps it alive for as long as the
    /// serialised packet is used; that is what makes the hot send path
    /// allocation-free (the engine keeps a per-session scratch buffer and
    /// reuses it for every packet).
    ///
    /// @param out     Destination buffer (may be null only if @p capacity
    ///                 is 0, in which case nothing is written).
    /// @param capacity Bytes available in @p out.
    /// @return The number of bytes written, or 0 when the buffer is too
    ///         small (or null). A 0-byte packet is not representable, so
    ///         0 unambiguously means "nothing was written".
    std::size_t build_into(std::uint8_t* out, std::size_t capacity) const noexcept;

    /// Compute serialised size without actually building. Useful for sizing
    /// output buffers in tight paths.
    std::size_t compute_size() const noexcept;

    void reset() noexcept;

private:
    std::uint32_t ssrc_            = 0;
    std::uint16_t seq_             = 0;
    std::uint32_t timestamp_       = 0;
    std::uint8_t  payload_type_    = 0;
    bool          marker_          = false;
    std::vector<std::uint32_t> csrc_;
    std::optional<Extension> extension_;
    std::optional<AbsSendTime> abs_send_time_;
    std::uint16_t abs_send_time_id_ = 1;   // negotiated extension id (RFC 5285 §6)

    // ---- The RTP Stream Identifier element (RFC 8852 §3.3) -------------
    //
    // The rid is held in *inline* storage rather than in a std::string:
    // the element is stamped on every outbound packet of a simulcast
    // layer, and a heap allocation per packet is exactly what the
    // zero-allocation hot path exists to avoid.  RFC 8285 §4.2 caps the
    // one-byte form's element data at 16 bytes, which is also the RFC
    // 8851 §10 grammar's own limit for a conforming rid-id.
    //
    // `rid_len_` is 0 when no stream id is set — the element is then
    // absent, and the builder emits only the abs-send-time element (or
    // the raw extension the caller set).
    std::array<char, kRtpStreamIdMaxLen> rid_{};
    std::size_t  rid_len_ = 0;
    std::uint16_t rid_id_  = 0;   // negotiated extension id (RFC 5285 §6)

    core::ByteSpan payload_{};
    std::size_t    padding_bytes_  = 0;
};

// -----------------------------------------------------------------------------
// RTCP — types and minimal types declared here; full implementation in P1.
// -----------------------------------------------------------------------------
enum class NIMRTC_API_STABLE RtcpType : std::uint8_t {
    SR     = 200,
    RR     = 201,
    SDES   = 202,
    BYE    = 203,
    APP    = 204,
    RTPFB  = 205,    // generic NACK, PLI, FIR, etc. (RFC 4585)
    PSFB   = 206,    // REMB, AFB (RFC 4585)
    XR     = 207,    // extended reports (RFC 3611)
};

// FCI (feedback control information) kinds for RTPFB:
//   NACK (1), TMMBR/TMMBN (3), TSTR (4), TSTN (5), PLI (6), SLI (7), FIR (8).
enum class NIMRTC_API_STABLE RtcpFbKind : std::uint8_t {
    GenericNACK = 1,
    PLI         = 6,
    SLI         = 7,
    FIR         = 8,
};

// FCI kinds for PSFB:
//   PLI, SLI, FIR (same as above), REMB (15).
enum class NIMRTC_API_STABLE RtcpPsFbKind : std::uint8_t {
    REMB = 15,
};

// -----------------------------------------------------------------------------
// Helpers — small wrappers used by NACK/REMB code (P1).
// -----------------------------------------------------------------------------
NIMRTC_API_STABLE std::optional<std::uint16_t> seq_distance(std::uint16_t a, std::uint16_t b) noexcept;
NIMRTC_API_STABLE bool seq_is_newer(std::uint16_t seq, std::uint16_t prev) noexcept;

// =============================================================================
// RTCP — Sender Report / Receiver Report / Generic NACK
// =============================================================================
// All RTCP compound packets share the same fixed 4-byte header (RFC 3550 §6.1):
//
//   0                   1                   2                   3
//   0 1 2 3 4 5 6 7 8 9 0 1 2 3 4 5 6 7 8 9 0 1 2 3 4 5 6 7 8 9 0 1
//  +-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
//  |V=2|P|    RC   |       PT      |             length            |
//  +-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
//
//   V=2   version
//   P     padding flag (byte-stuffed, last byte = count)
//   RC    report count for SR/RR; FMT for RTPFB/PSFB; 0 otherwise
//   PT    payload type (200 SR, 201 RR, 205 RTPFB, 206 PSFB)
//   length packet length in 32-bit words, MINUS ONE (i.e. header only → 1)

NIMRTC_API_STABLE inline constexpr std::size_t kRtcpHeaderSize    = 4;
NIMRTC_API_STABLE inline constexpr std::size_t kReportBlockSize   = 24;
NIMRTC_API_STABLE inline constexpr std::size_t kNackFciSize       = 4;

// -----------------------------------------------------------------------------
// Report block (RFC 3550 §6.4.3) — appears 0..31 times in SR and RR bodies.
// -----------------------------------------------------------------------------
struct NIMRTC_API_STABLE ReportBlock {
    std::uint32_t ssrc                   = 0;    // SSRC of source this report describes
    std::uint8_t  fraction_lost          = 0;    // 0..255; uint8 since RFC stores 8 bits
    std::int32_t  cumulative_packets_lost = 0;   // 24-bit signed, sign-extended
    std::uint32_t extended_highest_seq   = 0;    // low 16 bits = highest seq; high 16 = cycles
    std::uint32_t interarrival_jitter    = 0;
    std::uint32_t last_sr_ntp            = 0;    // middle 32 bits of last SR's NTP timestamp
    std::uint32_t delay_since_last_sr    = 0;    // 1/65536-second units
};

// -----------------------------------------------------------------------------
// Sender Report (RFC 3550 §6.4.1, PT=200).
// Header + 20B sender-info + RC * 24B report-blocks.
// -----------------------------------------------------------------------------
struct NIMRTC_API_STABLE SenderReport {
    std::uint32_t              ssrc                = 0;
    std::uint64_t              ntp_timestamp       = 0;     // full 64-bit NTP timestamp
    std::uint32_t              rtp_timestamp       = 0;
    std::uint32_t              sender_packet_count = 0;
    std::uint32_t              sender_octet_count  = 0;
    std::vector<ReportBlock>   report_blocks;
};

// -----------------------------------------------------------------------------
// Receiver Report (RFC 3550 §6.4.2, PT=201).
// Header + 4B SSRC + RC * 24B report-blocks.
// -----------------------------------------------------------------------------
struct NIMRTC_API_STABLE ReceiverReport {
    std::uint32_t              ssrc        = 0;
    std::vector<ReportBlock>   report_blocks;
};

// -----------------------------------------------------------------------------
// Generic NACK (RFC 4585 §6.2.1, FMT=1, PT=205).
// Header (with FMT=1) + 4B sender-SSRC + 4B media-SSRC + N * 4B FCI.
//
// Each FCI entry:
//   +-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
//   |            PID                |             BLP                |
//   +-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
//   PID = seq of a lost packet.
//   BLP = bitmask of the next 16 packets (bit 0 = PID+1, bit 15 = PID+16).
// -----------------------------------------------------------------------------
struct NIMRTC_API_STABLE NackEntry {
    std::uint16_t packet_id = 0;
    std::uint16_t blp       = 0;
};

struct NIMRTC_API_STABLE NackPacket {
    std::uint32_t          sender_ssrc = 0;     // SSRC of the feedback sender
    std::uint32_t          media_ssrc  = 0;     // SSRC of the media source being ack'd
    std::vector<NackEntry> entries;
};

// -----------------------------------------------------------------------------
// Builders — one-shot. Chain setters, then call build() to serialise.
// Header-only SR (RC=0) is legal; builder enforces RC ≤ 31.
// -----------------------------------------------------------------------------
class NIMRTC_API_STABLE SrBuilder {
public:
    SrBuilder& set_ssrc(std::uint32_t v) noexcept;
    SrBuilder& set_ntp_timestamp(std::uint64_t v) noexcept;
    SrBuilder& set_rtp_timestamp(std::uint32_t v) noexcept;
    SrBuilder& set_sender_packet_count(std::uint32_t v) noexcept;
    SrBuilder& set_sender_octet_count(std::uint32_t v) noexcept;
    SrBuilder& add_report_block(ReportBlock rb);

    core::ByteBuffer build() const;
    std::size_t     compute_size() const noexcept;
    void            reset() noexcept;

private:
    std::uint32_t              ssrc_                = 0;
    std::uint64_t              ntp_timestamp_       = 0;
    std::uint32_t              rtp_timestamp_       = 0;
    std::uint32_t              sender_packet_count_ = 0;
    std::uint32_t              sender_octet_count_  = 0;
    std::vector<ReportBlock>   report_blocks_;
};

class NIMRTC_API_STABLE RrBuilder {
public:
    RrBuilder& set_ssrc(std::uint32_t v) noexcept;
    RrBuilder& add_report_block(ReportBlock rb);

    core::ByteBuffer build() const;
    std::size_t     compute_size() const noexcept;
    void            reset() noexcept;

private:
    std::uint32_t              ssrc_ = 0;
    std::vector<ReportBlock>   report_blocks_;
};

class NIMRTC_API_STABLE NackBuilder {
public:
    NackBuilder& set_sender_ssrc(std::uint32_t v) noexcept;
    NackBuilder& set_media_ssrc(std::uint32_t v) noexcept;
    NackBuilder& add_entry(std::uint16_t pid, std::uint16_t blp);

    core::ByteBuffer build() const;
    std::size_t     compute_size() const noexcept;
    void            reset() noexcept;

private:
    std::uint32_t          sender_ssrc_ = 0;
    std::uint32_t          media_ssrc_  = 0;
    std::vector<NackEntry> entries_;
};

} // namespace nimrtc::rtp