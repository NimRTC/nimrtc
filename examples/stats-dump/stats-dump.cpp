/**
 * @file examples/stats-dump/stats-dump.cpp
 * @brief stats-dump — write named stats snapshots as JSONL (slice c1-stats-inspector).
 *
 * ## What this is
 *
 * The engine's observability surface (v1.2 Track S) exposes
 * `stats_snapshot()` as a named view: a sequence number, a timestamp and
 * every declared entry as (group, name, value).  Nothing in the tree
 * consumed it as a *stream* yet.  This example is the producer half of
 * C1 (docs/plan/v1.4x-base-capabilities-plan.md §1): it runs two engines
 * over loopback, and every 200 ms appends one snapshot of the offerer as
 * a single JSON line to a file.
 *
 * Each line is one JSON object:
 *
 *   {"side":"offerer","seq":3,"time_us":123456,"entries":{"video_frames_sent":0,...}}
 *
 * Entries are keyed by name (the engine-global group ""; a non-empty
 * group is written as "<group>/<name>").  A viewer replays the file; it
 * needs no knowledge of the field order or of the engine.  Only the
 * offerer is dumped so that `seq` is strictly increasing across lines —
 * two engines interleaved would be two independent sequences in one file.
 *
 * ## Usage
 *
 *   stats-dump [seconds] [output-path]
 *   stats-dump 3 build/stats-dump.jsonl
 *
 * Defaults: 3 seconds, build/stats-dump.jsonl.
 *
 * Exit code:
 *   0  the session ran and the file was written
 *   1  an engine failed to open, the SDP exchange failed, or the file
 *      could not be written
 */

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <thread>

#include <nimrtc/engine/engine.hpp>

namespace {

using clk = std::chrono::steady_clock;

std::string extract_ice_block(const std::string& sdp) {
    std::string block;
    std::istringstream iss{sdp};
    std::string line;
    while (std::getline(iss, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.rfind("a=ice-ufrag:", 0) == 0 ||
            line.rfind("a=ice-pwd:", 0) == 0 ||
            line.rfind("a=candidate:", 0) == 0) {
            block += line + "\n";
        }
    }
    return block;
}

// JSON string escaping: entry names are ASCII identifiers today, but a
// name is arbitrary text and a viewer that chokes on one quote is a
// viewer that lies about where the failure is.
void write_json_string(std::ostream& os, const std::string& s) {
    os << '"';
    for (const char c : s) {
        switch (c) {
        case '"': os << "\\\""; break;
        case '\\': os << "\\\\"; break;
        case '\n': os << "\\n"; break;
        case '\r': os << "\\r"; break;
        case '\t': os << "\\t"; break;
        default:
            if (static_cast<unsigned char>(c) < 0x20) {
                char buf[8];
                std::snprintf(buf, sizeof(buf), "\\u%04x",
                              static_cast<unsigned>(c));
                os << buf;
            } else {
                os << c;
            }
        }
    }
    os << '"';
}

void write_line(std::ostream& os, const nimrtc::core::StatSnapshot& snap) {
    os << "{\"side\":\"offerer\",\"seq\":" << snap.seq()
       << ",\"time_us\":" << snap.time_us() << ",\"entries\":{";
    bool first = true;
    for (const auto& e : snap.entries()) {
        if (!first) os << ',';
        first = false;
        const std::string key = e.group.empty() ? e.name : e.group + "/" + e.name;
        write_json_string(os, key);
        os << ':' << e.value;
    }
    os << "}}\n";
}

int run(double seconds, const std::string& out_path) {
    nimrtc::engine::EngineConfig cfg;
    cfg.local_bind_address = "127.0.0.1";
    cfg.pcm_sample_rate_hz = 48000;
    cfg.pcm_channels = 1;

    nimrtc::engine::NimRTCEngine a(cfg);
    if (a.pre_open() != 0 || a.open() != 0) {
        std::fprintf(stderr, "[stats-dump] engine A failed to open\n");
        return 1;
    }
    const auto offer = a.create_offer();
    if (offer.empty()) {
        std::fprintf(stderr, "[stats-dump] create_offer failed\n");
        return 1;
    }

    nimrtc::engine::NimRTCEngine b(cfg);
    if (b.pre_open() != 0) {
        std::fprintf(stderr, "[stats-dump] engine B pre_open failed\n");
        return 1;
    }
    const auto ice_block = extract_ice_block(offer);
    if (!ice_block.empty() && !b.set_remote_ice(ice_block)) {
        std::fprintf(stderr, "[stats-dump] set_remote_ice failed\n");
        return 1;
    }
    if (b.open() != 0) {
        std::fprintf(stderr, "[stats-dump] engine B open failed\n");
        return 1;
    }
    const auto answer = b.process_remote_sdp(offer);
    if (!answer || !a.process_remote_sdp(*answer)) {
        std::fprintf(stderr, "[stats-dump] SDP exchange failed\n");
        return 1;
    }

    std::ofstream out(out_path, std::ios::binary | std::ios::trunc);
    if (!out) {
        std::fprintf(stderr, "[stats-dump] cannot open %s for writing\n",
                     out_path.c_str());
        return 1;
    }

    const auto deadline = clk::now() + std::chrono::milliseconds(
                                           static_cast<long long>(seconds * 1000.0));
    auto next_dump = clk::now();
    long long lines = 0;
    while (clk::now() < deadline) {
        a.tick();
        b.tick();
        if (clk::now() >= next_dump) {
            write_line(out, a.stats_snapshot());
            ++lines;
            next_dump += std::chrono::milliseconds(200);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    out.flush();

    a.close();
    b.close();
    std::fprintf(stderr, "[stats-dump] lines=%lld path=%s\n", lines,
                 out_path.c_str());
    return 0;
}

} // namespace

int main(int argc, char** argv) {
    double seconds = 3.0;
    std::string out_path = "build/stats-dump.jsonl";
    if (argc >= 2) seconds = std::atof(argv[1]);
    if (argc >= 3) out_path = argv[2];
    return run(seconds, out_path);
}
