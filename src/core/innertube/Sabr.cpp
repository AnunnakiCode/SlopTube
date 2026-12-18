#include "core/innertube/Sabr.hpp"

#include <algorithm>
#include <array>
#include <bit>
#include <cstring>
#include <map>

namespace sloptube::innertube {
namespace {

class PbWriter {
public:
    void writeUint(int field, std::uint64_t value) {
        writeTag(field, 0);
        writeVarint(value);
    }

    void writeBytes(int field, std::string_view data) {
        writeTag(field, 2);
        writeVarint(static_cast<std::uint64_t>(data.size()));
        m_out.append(data);
    }

    void writeString(int field, std::string_view text) { writeBytes(field, text); }

    void writeFloat32(int field, float value) {
        writeTag(field, 5);
        const auto bits = std::bit_cast<std::uint32_t>(value);
        for (int i = 0; i < 4; ++i) {
            m_out.push_back(static_cast<char>((bits >> (i * 8)) & 0xFFu));
        }
    }

    void writeMessage(int field, const PbWriter& child) { writeBytes(field, child.view()); }

    [[nodiscard]] std::string_view view() const { return m_out; }

    [[nodiscard]] std::string take() { return std::move(m_out); }

private:
    void writeTag(int field, int wireType) {
        writeVarint((static_cast<std::uint64_t>(field) << 3) | static_cast<std::uint64_t>(wireType));
    }

    void writeVarint(std::uint64_t value) {
        while (value >= 0x80u) {
            m_out.push_back(static_cast<char>((value & 0x7Fu) | 0x80u));
            value >>= 7;
        }
        m_out.push_back(static_cast<char>(value));
    }

    std::string m_out;
};

struct PbField {
    int number = 0;
    int wireType = 0;
    std::uint64_t uintVal = 0;
    std::string_view bytesVal;
};

bool readVarint(std::string_view data, std::size_t& pos, std::uint64_t& out) {
    std::uint64_t result = 0;
    int shift = 0;
    while (pos < data.size()) {
        const auto byte = static_cast<std::uint8_t>(data[pos++]);
        if (shift >= 64) {
            return false;
        }
        result |= static_cast<std::uint64_t>(byte & 0x7Fu) << shift;
        if ((byte & 0x80u) == 0) {
            out = result;
            return true;
        }
        shift += 7;
    }
    return false;
}

std::vector<PbField> parsePbFields(std::string_view data) {
    std::vector<PbField> fields;
    std::size_t pos = 0;
    while (pos < data.size()) {
        std::uint64_t tag = 0;
        if (!readVarint(data, pos, tag)) {
            break;
        }
        const int number = static_cast<int>(tag >> 3);
        const int wire = static_cast<int>(tag & 0x07u);
        if (number == 0) {
            break;
        }
        PbField field{};
        field.number = number;
        field.wireType = wire;
        if (wire == 0) {
            if (!readVarint(data, pos, field.uintVal)) {
                break;
            }
        } else if (wire == 1) {
            if (pos + 8 > data.size()) {
                break;
            }
            for (int i = 0; i < 8; ++i) {
                field.uintVal |= static_cast<std::uint64_t>(static_cast<std::uint8_t>(data[pos + i]))
                                 << (i * 8);
            }
            pos += 8;
        } else if (wire == 2) {
            std::uint64_t len = 0;
            if (!readVarint(data, pos, len) || len > data.size() - pos) {
                break;
            }
            field.bytesVal = data.substr(pos, static_cast<std::size_t>(len));
            pos += static_cast<std::size_t>(len);
        } else if (wire == 5) {
            if (pos + 4 > data.size()) {
                break;
            }
            for (int i = 0; i < 4; ++i) {
                field.uintVal |= static_cast<std::uint64_t>(static_cast<std::uint8_t>(data[pos + i]))
                                 << (i * 8);
            }
            pos += 4;
        } else {
            break;
        }
        fields.push_back(field);
    }
    return fields;
}

std::vector<std::uint64_t> parsePackedUints(std::string_view data) {
    std::vector<std::uint64_t> out;
    std::size_t pos = 0;
    while (pos < data.size()) {
        std::uint64_t val = 0;
        if (!readVarint(data, pos, val)) {
            break;
        }
        out.push_back(val);
    }
    return out;
}

// YouTube UMP compressed integer (not protobuf varint).
std::optional<std::uint64_t> readUmpInt(std::string_view data, std::size_t& pos) {
    if (pos >= data.size()) {
        return std::nullopt;
    }
    const auto b0 = static_cast<std::uint64_t>(static_cast<std::uint8_t>(data[pos++]));
    if (b0 < 0x80u) {
        return b0;
    }
    if (b0 < 0xC0u) {
        if (pos + 1 > data.size()) {
            return std::nullopt;
        }
        const auto b1 = static_cast<std::uint64_t>(static_cast<std::uint8_t>(data[pos++]));
        return (b0 & 0x3Fu) + 64u * b1;
    }
    if (b0 < 0xE0u) {
        if (pos + 2 > data.size()) {
            return std::nullopt;
        }
        const auto b1 = static_cast<std::uint64_t>(static_cast<std::uint8_t>(data[pos++]));
        const auto b2 = static_cast<std::uint64_t>(static_cast<std::uint8_t>(data[pos++]));
        return (b0 & 0x1Fu) + 32u * (b1 + 256u * b2);
    }
    if (b0 < 0xF0u) {
        if (pos + 3 > data.size()) {
            return std::nullopt;
        }
        const auto b1 = static_cast<std::uint64_t>(static_cast<std::uint8_t>(data[pos++]));
        const auto b2 = static_cast<std::uint64_t>(static_cast<std::uint8_t>(data[pos++]));
        const auto b3 = static_cast<std::uint64_t>(static_cast<std::uint8_t>(data[pos++]));
        return (b0 & 0x0Fu) + 16u * (b1 + 256u * (b2 + 256u * b3));
    }
    if (pos + 4 > data.size()) {
        return std::nullopt;
    }
    const auto b1 = static_cast<std::uint64_t>(static_cast<std::uint8_t>(data[pos++]));
    const auto b2 = static_cast<std::uint64_t>(static_cast<std::uint8_t>(data[pos++]));
    const auto b3 = static_cast<std::uint64_t>(static_cast<std::uint8_t>(data[pos++]));
    const auto b4 = static_cast<std::uint64_t>(static_cast<std::uint8_t>(data[pos++]));
    return b1 + 256u * (b2 + 256u * (b3 + 256u * b4));
}

PbWriter buildFormatId(const SabrFormatSpec& fmt) {
    PbWriter pb;
    pb.writeUint(1, static_cast<std::uint64_t>(fmt.itag));
    if (fmt.lastModified > 0) {
        pb.writeUint(2, static_cast<std::uint64_t>(fmt.lastModified));
    }
    if (!fmt.xtags.empty()) {
        pb.writeString(3, fmt.xtags);
    }
    return pb;
}

struct OpenSegment {
    int itag = 0;
    std::int64_t sequenceNumber = 0;
    std::int64_t startMs = 0;
    std::int64_t durationMs = 0;
    std::int64_t contentLength = -1;
    bool initSegment = false;
    std::string data;
};

} // namespace

std::string decodeBase64(std::string_view input) {
    static constexpr std::array<int, 256> kTable = [] {
        std::array<int, 256> t{};
        t.fill(-1);
        for (int i = 0; i < 26; ++i) {
            t[static_cast<std::size_t>('A' + i)] = i;
            t[static_cast<std::size_t>('a' + i)] = i + 26;
        }
        for (int i = 0; i < 10; ++i) {
            t[static_cast<std::size_t>('0' + i)] = i + 52;
        }
        t[static_cast<std::size_t>('+')] = 62;
        t[static_cast<std::size_t>('-')] = 62;
        t[static_cast<std::size_t>('/')] = 63;
        t[static_cast<std::size_t>('_')] = 63;
        return t;
    }();

    std::string out;
    out.reserve((input.size() * 3) / 4);
    std::uint32_t acc = 0;
    int bits = 0;
    for (const char ch : input) {
        if (ch == '=') {
            break;
        }
        const int val = kTable[static_cast<std::uint8_t>(ch)];
        if (val < 0) {
            continue;
        }
        acc = (acc << 6) | static_cast<std::uint32_t>(val);
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<char>((acc >> bits) & 0xFFu));
        }
    }
    return out;
}

std::string buildSabrPlaybackRequest(const SabrRequestParams& params) {
    PbWriter state;
    if (!params.format.isAudio) {
        const auto targetH = static_cast<std::uint64_t>(std::max(params.format.height, 360));
        state.writeUint(16, targetH);
        state.writeUint(18, static_cast<std::uint64_t>(std::max(params.format.width, 640)));
        state.writeUint(19, targetH);
        state.writeUint(21, targetH);
        state.writeUint(22, 0); // client_viewport_is_flexible = false
        state.writeUint(26, 2);
        const std::int64_t est = params.bandwidthEstimate > 0 ? params.bandwidthEstimate
                                                              : params.format.bitrate * 2;
        if (est > 0) {
            state.writeUint(23, static_cast<std::uint64_t>(est));
        }
    } else if (params.bandwidthEstimate > 0) {
        state.writeUint(23, static_cast<std::uint64_t>(params.bandwidthEstimate));
    }
    const auto elapsedU = static_cast<std::uint64_t>(std::max<std::int64_t>(params.elapsedMs, 0));
    state.writeUint(28, static_cast<std::uint64_t>(std::max<std::int64_t>(params.playerTimeMs, 0)));
    state.writeUint(34, 2);
    state.writeFloat32(35, params.playbackRate > 0.0f ? params.playbackRate : 1.0f);
    if (elapsedU > 0) {
        state.writeUint(36, elapsedU);
    }
    state.writeUint(40, params.format.isAudio ? 1u : 2u);
    if (params.format.isAudio && params.format.isDrc) {
        state.writeUint(46, 1);
    }
    if (params.format.isAudio && !params.format.audioTrackId.empty()) {
        state.writeString(69, params.format.audioTrackId);
    }

    const PbWriter fmtId = buildFormatId(params.format);

    PbWriter req;
    req.writeMessage(1, state);
    if (params.hasInitSegment) {
        req.writeMessage(2, fmtId);
    }
    if (params.hasBufferedRange && params.bufferedEndSeq > 0 && params.bufferedDurationMs > 0) {
        PbWriter rng;
        rng.writeMessage(1, fmtId);
        rng.writeUint(2, static_cast<std::uint64_t>(std::max<std::int64_t>(params.bufferedStartMs, 0)));
        rng.writeUint(3, static_cast<std::uint64_t>(params.bufferedDurationMs));
        rng.writeUint(4, static_cast<std::uint64_t>(std::max<std::int64_t>(params.bufferedStartSeq, 1)));
        rng.writeUint(5, static_cast<std::uint64_t>(params.bufferedEndSeq));
        PbWriter tr;
        tr.writeUint(1, static_cast<std::uint64_t>(std::max<std::int64_t>(params.bufferedStartMs, 0)));
        tr.writeUint(2, static_cast<std::uint64_t>(params.bufferedDurationMs));
        tr.writeUint(3, 1000);
        rng.writeMessage(6, tr);
        req.writeMessage(3, rng);
    }
    if (!params.ustreamerConfigBytes.empty()) {
        req.writeBytes(5, params.ustreamerConfigBytes);
    }
    req.writeMessage(params.format.isAudio ? 16 : 17, fmtId);

    PbWriter ci;
    ci.writeString(1, "en");
    ci.writeUint(16, static_cast<std::uint64_t>(params.clientId));
    ci.writeString(17, params.clientVersion);
    const bool isWebClient = (params.clientId == 1 || params.clientId == 2 || params.clientId == 56);
    if (!isWebClient) {
        ci.writeString(18, "Android");
        ci.writeString(19, "15");
    }

    PbWriter ctx;
    ctx.writeMessage(1, ci);
    if (!params.poTokenBytes.empty()) {
        ctx.writeBytes(2, params.poTokenBytes);
    }
    if (!params.playbackCookie.empty()) {
        ctx.writeBytes(3, params.playbackCookie);
    }
    for (const auto& [ctxType, ctxValue] : params.sabrContexts) {
        PbWriter sc;
        sc.writeUint(1, static_cast<std::uint64_t>(ctxType));
        sc.writeBytes(2, ctxValue);
        ctx.writeMessage(5, sc);
    }
    for (const int unsentType : params.unsentSabrContexts) {
        ctx.writeUint(6, static_cast<std::uint64_t>(unsentType));
    }
    req.writeMessage(19, ctx);
    return req.take();
}

SabrResponse parseSabrUmpResponse(std::string_view body) {
    SabrResponse resp;
    std::map<int, OpenSegment> openSegs;
    std::optional<int> lastOpenHid;
    std::size_t pos = 0;

    while (pos < body.size()) {
        const auto ptypeOpt = readUmpInt(body, pos);
        if (!ptypeOpt) {
            break;
        }
        const auto sizeOpt = readUmpInt(body, pos);
        if (!sizeOpt || *sizeOpt > body.size() - pos) {
            break;
        }
        const int ptype = static_cast<int>(*ptypeOpt);
        const std::size_t size = static_cast<std::size_t>(*sizeOpt);
        const std::string_view payload = body.substr(pos, size);
        pos += size;

        if (ptype == 20) { // MEDIA_HEADER
            int hid = 0;
            OpenSegment seg;
            std::optional<std::int64_t> startMs;
            std::optional<std::int64_t> durMs;
            std::string_view timeRangeBytes;
            for (const auto& f : parsePbFields(payload)) {
                if (f.number == 1 && f.wireType == 0) {
                    hid = static_cast<int>(f.uintVal);
                } else if (f.number == 3 && f.wireType == 0) {
                    seg.itag = static_cast<int>(f.uintVal);
                } else if (f.number == 8 && f.wireType == 0) {
                    seg.initSegment = (f.uintVal != 0);
                } else if (f.number == 9 && f.wireType == 0) {
                    seg.sequenceNumber = static_cast<std::int64_t>(f.uintVal);
                } else if (f.number == 11 && f.wireType == 0) {
                    startMs = static_cast<std::int64_t>(f.uintVal);
                } else if (f.number == 12 && f.wireType == 0) {
                    durMs = static_cast<std::int64_t>(f.uintVal);
                } else if (f.number == 14 && f.wireType == 0) {
                    seg.contentLength = static_cast<std::int64_t>(f.uintVal);
                } else if (f.number == 15 && f.wireType == 2) {
                    timeRangeBytes = f.bytesVal;
                }
            }
            if ((!startMs || !durMs) && !timeRangeBytes.empty()) {
                std::int64_t trStart = 0;
                std::int64_t trDur = 0;
                std::int64_t trScale = 0;
                for (const auto& f : parsePbFields(timeRangeBytes)) {
                    if (f.number == 1 && f.wireType == 0) {
                        trStart = static_cast<std::int64_t>(f.uintVal);
                    } else if (f.number == 2 && f.wireType == 0) {
                        trDur = static_cast<std::int64_t>(f.uintVal);
                    } else if (f.number == 3 && f.wireType == 0) {
                        trScale = static_cast<std::int64_t>(f.uintVal);
                    }
                }
                if (trScale > 0) {
                    if (!startMs) {
                        startMs = (trStart * 1000) / trScale;
                    }
                    if (!durMs) {
                        durMs = (trDur * 1000) / trScale;
                    }
                }
            }
            seg.startMs = startMs.value_or(0);
            seg.durationMs = durMs.value_or(0);
            if (seg.contentLength > 0 && seg.contentLength < 32 * 1024 * 1024) {
                seg.data.reserve(static_cast<std::size_t>(seg.contentLength));
            }
            openSegs[hid] = std::move(seg);
            lastOpenHid = hid;
        } else if (ptype == 21) { // MEDIA
            if (payload.empty()) {
                continue;
            }
            const int hid = static_cast<int>(static_cast<std::uint8_t>(payload[0]));
            if (const auto it = openSegs.find(hid); it != openSegs.end()) {
                it->second.data.append(payload.substr(1));
            }
        } else if (ptype == 22) { // MEDIA_END
            int hid = 0;
            bool hasHid = false;
            for (const auto& f : parsePbFields(payload)) {
                if (f.number == 1 && f.wireType == 0) {
                    hid = static_cast<int>(f.uintVal);
                    hasHid = true;
                }
            }
            if ((!hasHid || !openSegs.contains(hid)) && lastOpenHid && openSegs.contains(*lastOpenHid)) {
                hid = *lastOpenHid;
            }
            if (const auto it = openSegs.find(hid); it != openSegs.end()) {
                OpenSegment seg = std::move(it->second);
                openSegs.erase(it);
                if (openSegs.empty()) {
                    lastOpenHid.reset();
                } else {
                    lastOpenHid = openSegs.rbegin()->first;
                }
                const bool lengthOk =
                    seg.contentLength <= 0 ||
                    static_cast<std::int64_t>(seg.data.size()) == seg.contentLength;
                if (lengthOk && !seg.data.empty()) {
                    resp.segments.push_back(SabrMediaSegment{
                        .itag = seg.itag,
                        .sequenceNumber = seg.sequenceNumber,
                        .startMs = seg.startMs,
                        .durationMs = seg.durationMs,
                        .initSegment = seg.initSegment,
                        .data = std::move(seg.data),
                    });
                }
            }
        } else if (ptype == 35) { // NEXT_REQUEST_POLICY
            for (const auto& f : parsePbFields(payload)) {
                if (f.number == 4 && f.wireType == 0) {
                    resp.backoffMs = static_cast<std::int64_t>(f.uintVal);
                } else if (f.number == 7 && f.wireType == 2) {
                    resp.playbackCookie = std::string(f.bytesVal);
                }
            }
        } else if (ptype == 43) { // SABR_REDIRECT
            for (const auto& f : parsePbFields(payload)) {
                if (f.number == 1 && f.wireType == 2) {
                    resp.redirectUrl = std::string(f.bytesVal);
                }
            }
        } else if (ptype == 44) { // SABR_ERROR
            resp.hasError = true;
            for (const auto& f : parsePbFields(payload)) {
                if (f.number == 1 && f.wireType == 2) {
                    resp.errorType = std::string(f.bytesVal);
                } else if (f.number == 2 && f.wireType == 0) {
                    resp.errorCode = static_cast<std::int64_t>(f.uintVal);
                }
            }
        } else if (ptype == 46) { // RELOAD_PLAYER_RESPONSE
            resp.reloadRequested = true;
            for (const auto& f : parsePbFields(payload)) {
                if (f.number == 1 && f.wireType == 2) {
                    for (const auto& inner : parsePbFields(f.bytesVal)) {
                        if (inner.number == 1 && inner.wireType == 2) {
                            resp.reloadToken = std::string(inner.bytesVal);
                        }
                    }
                }
            }
        } else if (ptype == 57) { // SABR_CONTEXT_UPDATE
            SabrContextUpdate upd;
            for (const auto& f : parsePbFields(payload)) {
                if (f.number == 1 && f.wireType == 0) {
                    upd.type = static_cast<int>(f.uintVal);
                } else if (f.number == 2 && f.wireType == 0) {
                    upd.scope = static_cast<int>(f.uintVal);
                } else if (f.number == 3 && f.wireType == 2) {
                    upd.value = std::string(f.bytesVal);
                } else if (f.number == 4 && f.wireType == 0) {
                    upd.sendByDefault = (f.uintVal != 0);
                } else if (f.number == 5 && f.wireType == 0) {
                    upd.writePolicy = static_cast<int>(f.uintVal);
                }
            }
            if (upd.type != 0 && !upd.value.empty()) {
                resp.contextUpdates.push_back(std::move(upd));
            }
        } else if (ptype == 58) { // STREAM_PROTECTION_STATUS
            for (const auto& f : parsePbFields(payload)) {
                if (f.number == 1 && f.wireType == 0) {
                    resp.protectionStatus = static_cast<int>(f.uintVal);
                }
            }
        } else if (ptype == 59) { // SABR_CONTEXT_SENDING_POLICY
            for (const auto& f : parsePbFields(payload)) {
                auto addValues = [&](std::vector<int>& target) {
                    if (f.wireType == 0) {
                        target.push_back(static_cast<int>(f.uintVal));
                    } else if (f.wireType == 2) {
                        for (const auto v : parsePackedUints(f.bytesVal)) {
                            target.push_back(static_cast<int>(v));
                        }
                    }
                };
                if (f.number == 1) {
                    addValues(resp.startSendingContexts);
                } else if (f.number == 2) {
                    addValues(resp.stopSendingContexts);
                } else if (f.number == 3) {
                    addValues(resp.discardContexts);
                }
            }
        } else if (ptype == 62) { // END_OF_TRACK
            resp.endOfTrack = true;
        }
    }

    return resp;
}

} // namespace sloptube::innertube
