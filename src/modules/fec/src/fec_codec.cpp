/**
 * @file src/modules/fec/src/fec_codec.cpp
 * @brief The `plugins::IRedundancyCodec` implementations for the two FEC
 *        schemes, registered under ids "ulpfec" (RFC 5109) and "flexfec"
 *        (RFC 8627).
 *
 * The seam (v1.4 R1) is the only way the engine reaches a redundancy
 * codec; R2 adds the FEC shape as *additive* methods — the codecs here
 * implement the FEC methods and answer the RED methods (`encode()` /
 * `decode()`) with `NotImplemented`, exactly as the "red" codec answers
 * the FEC methods with `NotImplemented`.
 */

#include <nimrtc/fec/fec.hpp>

#include <string_view>

#include <nimrtc/plugins/redundancy_codec.hpp>

namespace nimrtc::plugins {

namespace {

/** The RFC 5109 ULPFEC codec behind the seam.
 *
 *  Stateless: the FEC methods are pure functions of their inputs, so a
 *  single instance is shared by every engine that uses the seam. */
class UlpfecCodec : public IRedundancyCodec {
public:
    // IPlugin ----------------------------------------------------------
    const char* name() const noexcept override {
        return "NimRTC-ULPFEC-RFC5109";
    }
    plugins::Status open() noexcept override {
        // Stateless — there is nothing to allocate.
        return plugins::kOk;
    }
    void close() noexcept override {
        // Nothing to release.
    }

    // IRedundancyCodec -------------------------------------------------
    std::string_view scheme_id() const noexcept override {
        return nimrtc::fec::kUlpfecEncodingName;
    }

    // The RED shape is not this codec's scheme.
    core::Result<std::size_t>
    encode(core::MutableByteSpan, std::uint8_t, core::ByteSpan,
           std::span<const RedundancyBlock>) const noexcept override {
        return core::Result<std::size_t>::fail(
            core::ErrorCode::NotImplemented,
            "ulpfec: this scheme implements FEC repair, not RED framing");
    }
    core::Result<RedundancyDecodedPayload>
    decode(core::ByteSpan) const noexcept override {
        return core::Result<RedundancyDecodedPayload>::fail(
            core::ErrorCode::NotImplemented,
            "ulpfec: this scheme implements FEC repair, not RED framing");
    }

    core::Result<FecRepairPacket>
    encode_fec_repair(std::span<const FecMediaPacket> group) const noexcept override {
        return nimrtc::fec::build_ulpfec_repair(group);
    }
    core::Result<FecRecoveredPacket>
    decode_fec_repair(core::ByteSpan repair_payload,
                      std::span<const FecMediaPacket> group) const noexcept override {
        return nimrtc::fec::recover_ulpfec(repair_payload, group);
    }
};

/** The RFC 8627 FlexFEC codec behind the seam.  Stateless, like the
 *  ULPFEC codec. */
class FlexfecCodec : public IRedundancyCodec {
public:
    // IPlugin ----------------------------------------------------------
    const char* name() const noexcept override {
        return "NimRTC-FlexFEC-RFC8627";
    }
    plugins::Status open() noexcept override { return plugins::kOk; }
    void close() noexcept override {}

    // IRedundancyCodec -------------------------------------------------
    std::string_view scheme_id() const noexcept override {
        return nimrtc::fec::kFlexfecEncodingName;
    }

    core::Result<std::size_t>
    encode(core::MutableByteSpan, std::uint8_t, core::ByteSpan,
           std::span<const RedundancyBlock>) const noexcept override {
        return core::Result<std::size_t>::fail(
            core::ErrorCode::NotImplemented,
            "flexfec: this scheme implements FEC repair, not RED framing");
    }
    core::Result<RedundancyDecodedPayload>
    decode(core::ByteSpan) const noexcept override {
        return core::Result<RedundancyDecodedPayload>::fail(
            core::ErrorCode::NotImplemented,
            "flexfec: this scheme implements FEC repair, not RED framing");
    }

    core::Result<FecRepairPacket>
    encode_fec_repair(std::span<const FecMediaPacket> group) const noexcept override {
        return nimrtc::fec::build_flexfec_repair(group);
    }
    core::Result<FecRecoveredPacket>
    decode_fec_repair(core::ByteSpan repair_payload,
                      std::span<const FecMediaPacket> group) const noexcept override {
        return nimrtc::fec::recover_flexfec(repair_payload, group);
    }
};

/** The factories the engine resolves through `resolve_redundancy_codec()`.
 *  Each owns the one (stateless) codec instance and hands it out borrowed
 *  — the caller must not delete it. */
class UlpfecCodecFactory : public IRedundancyCodecFactory {
public:
    std::string_view id() const noexcept override { return "ulpfec"; }
    std::string_view display_name() const noexcept override {
        return "RFC 5109 ULPFEC";
    }
    ICodec* create(CodecConfig) const noexcept override { return nullptr; }
    IRedundancyCodec* create() const noexcept override { return &codec_; }

private:
    mutable UlpfecCodec codec_;
};

class FlexfecCodecFactory : public IRedundancyCodecFactory {
public:
    std::string_view id() const noexcept override { return "flexfec"; }
    std::string_view display_name() const noexcept override {
        return "RFC 8627 FlexFEC";
    }
    ICodec* create(CodecConfig) const noexcept override { return nullptr; }
    IRedundancyCodec* create() const noexcept override { return &codec_; }

private:
    mutable FlexfecCodec codec_;
};

UlpfecCodecFactory g_ulpfec_codec_factory;
FlexfecCodecFactory g_flexfec_codec_factory;

} // anonymous namespace

} // namespace nimrtc::plugins

// Registered through the plain codec registry slot (Q1-a), like "red":
// the factories implement `plugins::ICodecFactory` too (their
// `create(CodecConfig)` is nullptr — a redundancy codec has no
// `CodecConfig`), so `core::PluginRegistry::get_codec("ulpfec")` /
// `get_codec("flexfec")` resolve them and
// `plugins::resolve_redundancy_codec()` casts them back.
NIMRTC_REGISTER_CODEC(ulpfec, &nimrtc::plugins::g_ulpfec_codec_factory);
NIMRTC_REGISTER_CODEC(flexfec, &nimrtc::plugins::g_flexfec_codec_factory);

namespace nimrtc::fec {

void register_default_plugins() noexcept {
    // The two NIMRTC_REGISTER_CODEC static initialisers above do the
    // registration; this entry point exists only so a host / test that
    // references it forces fec_codec.o into the executable (Q1-a — the
    // module's format functions live in ulpfec.cpp / flexfec.cpp, so
    // referencing *them* alone would not drag the registrar TU along).
}

} // namespace nimrtc::fec
