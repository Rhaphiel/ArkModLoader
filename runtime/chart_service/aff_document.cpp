#include "chart_service/aff_document.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <sstream>

namespace ark::runtime {

namespace {

constexpr size_t kMaxAffInputBytes = 16u * 1024u * 1024u;
constexpr size_t kMaxAffEvents = 250000u;
constexpr size_t kMaxAffTimingGroups = 4096u;
constexpr size_t kMaxAffArgsPerEvent = 128u;
constexpr size_t kMaxAffArctapsPerArc = 4096u;
constexpr float kMaxSafeAffFloat = 1.0e9f;

std::string_view trim_sv(std::string_view sv) noexcept {
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.front()))) sv.remove_prefix(1);
    while (!sv.empty() && std::isspace(static_cast<unsigned char>(sv.back()))) sv.remove_suffix(1);
    return sv;
}

int32_t saturating_add_i32(int32_t a, int32_t b) noexcept {
    const int64_t sum = static_cast<int64_t>(a) + static_cast<int64_t>(b);
    if (sum < std::numeric_limits<int32_t>::min()) return std::numeric_limits<int32_t>::min();
    if (sum > std::numeric_limits<int32_t>::max()) return std::numeric_limits<int32_t>::max();
    return static_cast<int32_t>(sum);
}

std::vector<std::string> split_csv(std::string_view sv, size_t max_parts = kMaxAffArgsPerEvent) {
    std::vector<std::string> parts;
    size_t start = 0;
    int depth = 0;
    for (size_t i = 0; i <= sv.size(); ++i) {
        if (i < sv.size()) {
            if (sv[i] == '(' || sv[i] == '[') ++depth;
            else if ((sv[i] == ')' || sv[i] == ']') && depth > 0) --depth;
        }
        if (i == sv.size() || (sv[i] == ',' && depth == 0)) {
            if (parts.size() >= max_parts) break;
            parts.emplace_back(trim_sv(sv.substr(start, i - start)));
            start = i + 1;
        }
    }
    if (parts.size() == 1 && parts[0].empty()) parts.clear();
    return parts;
}

int32_t parse_i32(std::string_view sv, bool* ok = nullptr) noexcept {
    const std::string_view trimmed = trim_sv(sv);
    if (trimmed.empty() || trimmed.size() > 64u) {
        if (ok) *ok = false;
        return 0;
    }
    std::string tmp(trimmed);
    char* end = nullptr;
    const long long v = std::strtoll(tmp.c_str(), &end, 10);
    if (ok) *ok = (end != tmp.c_str() && *end == '\0');
    if (v < std::numeric_limits<int32_t>::min()) return std::numeric_limits<int32_t>::min();
    if (v > std::numeric_limits<int32_t>::max()) return std::numeric_limits<int32_t>::max();
    return static_cast<int32_t>(v);
}

float parse_f32(std::string_view sv, bool* ok = nullptr) noexcept {
    const std::string_view trimmed = trim_sv(sv);
    if (trimmed.empty() || trimmed.size() > 64u) {
        if (ok) *ok = false;
        return 0.0f;
    }
    std::string tmp(trimmed);
    char* end = nullptr;
    const float v = std::strtof(tmp.c_str(), &end);
    const bool valid = (end != tmp.c_str() && *end == '\0' && std::isfinite(v));
    if (ok) *ok = valid;
    if (!valid) return 0.0f;
    return std::clamp(v, -kMaxSafeAffFloat, kMaxSafeAffFloat);
}

std::string format_f2(float v) {
    if (!std::isfinite(v)) return "0.00";
    const float clamped = std::clamp(v, -kMaxSafeAffFloat, kMaxSafeAffFloat);
    char buf[64]{};
    std::snprintf(buf, sizeof(buf), "%.2f", static_cast<double>(clamped == 0.0f ? 0.0f : clamped));
    for (char* p = buf; *p != '\0'; ++p) {
        if (*p == ',') *p = '.';
    }
    return std::string(buf);
}

std::string format_lane(float lane) {
    if (!std::isfinite(lane)) return "0";
    const float clamped = std::clamp(lane, -kMaxSafeAffFloat, kMaxSafeAffFloat);
    const float rounded = std::round(clamped);
    if (std::fabs(clamped - rounded) < 1e-4f &&
        rounded >= -kMaxSafeAffFloat && rounded <= kMaxSafeAffFloat) {
        return std::to_string(static_cast<int32_t>(rounded));
    }
    return format_f2(clamped);
}

std::string serialize_event_line(const AffEvent& ev) {
    std::ostringstream os;
    switch (ev.type) {
        case AffEventType::Timing:
            os << "timing(" << ev.time_ms << "," << format_f2(ev.bpm) << "," << format_f2(ev.beats) << ");";
            break;
        case AffEventType::Tap:
            os << "(" << ev.time_ms << "," << format_lane(ev.lane) << ");";
            break;
        case AffEventType::Hold:
            os << "hold(" << ev.time_ms << "," << ev.end_time_ms << "," << format_lane(ev.lane) << ");";
            break;
        case AffEventType::Arc:
            os << "arc(" << ev.time_ms << "," << ev.end_time_ms << ","
               << format_f2(ev.x1) << "," << format_f2(ev.x2) << ","
               << (ev.easing.empty() ? "s" : ev.easing) << ","
               << format_f2(ev.y1) << "," << format_f2(ev.y2) << ","
               << ev.color << ","
               << (ev.fx.empty() ? "none" : ev.fx) << ","
               << (!ev.arctype.empty() ? ev.arctype : (ev.is_skyline ? "true" : "false")) << ")";
            if (!ev.arctaps.empty()) {
                os << "[";
                for (size_t i = 0; i < ev.arctaps.size(); ++i) {
                    if (i > 0) os << ",";
                    os << "arctap(" << ev.arctaps[i] << ")";
                }
                os << "]";
            }
            os << ";";
            break;
        case AffEventType::Camera:
            os << "camera(" << ev.time_ms << ","
               << format_f2(ev.cam_tx) << "," << format_f2(ev.cam_ty) << "," << format_f2(ev.cam_tz) << ","
               << format_f2(ev.cam_rx) << "," << format_f2(ev.cam_ry) << "," << format_f2(ev.cam_rz) << ","
               << (ev.cam_easing.empty() ? "l" : ev.cam_easing) << "," << ev.duration_ms << ");";
            break;
        case AffEventType::SceneControl:
            os << "scenecontrol(" << ev.time_ms << "," << ev.sc_type;
            for (const auto& p : ev.sc_params) {
                os << "," << p;
            }
            os << ");";
            break;
        case AffEventType::Custom:
            if (!ev.raw_line.empty()) {
                os << ev.raw_line;
            } else {
                os << ev.custom_keyword << "(";
                for (size_t i = 0; i < ev.custom_args.size(); ++i) {
                    if (i > 0) os << ",";
                    os << ev.custom_args[i];
                }
                os << ");";
            }
            break;
    }
    return os.str();
}

} // namespace

AffDocument AffDocument::parse(std::string_view aff_text, std::vector<std::string>* out_warnings,
                               AffSourceMap* source) {
    AffDocument doc;
    if (source) {
        *source = {};
        source->timing_groups.emplace_back(); // implicit root
    }
    doc.timing_groups.push_back(AffTimingGroup{0, ""});
    if (aff_text.size() > kMaxAffInputBytes) {
        if (out_warnings) {
            out_warnings->push_back("AFF input exceeds maximum allowed byte size");
        }
        return doc;
    }

    bool in_body = false;
    int32_t current_group = 0;
    int32_t next_group_id = 1;
    size_t line_no = 0;

    auto warn = [&](std::string_view message) {
        if (!out_warnings) return;
        constexpr size_t max_warnings = 128;
        if (out_warnings->size() < max_warnings) {
            out_warnings->push_back("Line " + std::to_string(line_no) + ": " + std::string(message));
        } else if (out_warnings->size() == max_warnings) {
            out_warnings->emplace_back("Further AFF warnings omitted");
        }
    };

    size_t pos = 0;
    while (pos <= aff_text.size()) {
        size_t nl = aff_text.find('\n', pos);
        if (nl == std::string_view::npos) nl = aff_text.size();
        std::string_view raw = aff_text.substr(pos, nl - pos);
        pos = nl + 1;
        ++line_no;

        if (!raw.empty() && raw.back() == '\r') raw.remove_suffix(1);
        // Strip UTF-8 BOM on line 1
        if (line_no == 1 && raw.size() >= 3 &&
            static_cast<unsigned char>(raw[0]) == 0xEF &&
            static_cast<unsigned char>(raw[1]) == 0xBB &&
            static_cast<unsigned char>(raw[2]) == 0xBF) {
            raw.remove_prefix(3);
        }

        std::string_view line = trim_sv(raw);
        if (line.empty() || line.starts_with("//")) continue;

        const auto range = [&]() {
            const auto start = static_cast<int32_t>(line.data() - aff_text.data());
            return AffSourceRange{static_cast<int32_t>(line_no), start + 1, start + static_cast<int32_t>(line.size())};
        };

        if (!in_body) {
            if (line == "-") {
                in_body = true;
                continue;
            }
            const size_t colon = line.find(':');
            if (colon != std::string_view::npos) {
                const std::string_view k = trim_sv(line.substr(0, colon));
                const std::string_view v = trim_sv(line.substr(colon + 1));
                if (k == "AudioOffset") {
                    if (source) source->audio_offset = range();
                    doc.audio_offset = parse_i32(v);
                } else if (k == "TimingPointDensityFactor") {
                    if (source) source->density_factor = range();
                    doc.timing_point_density_factor = parse_f32(v);
                    doc.has_density_factor = true;
                } else {
                    if (source) source->extra_headers.push_back(range());
                    doc.extra_headers.emplace_back(std::string(k), std::string(v));
                }
            }
            continue;
        }

        // Body parsing
        if (line == "};" || line == "}") {
            if (!current_group) warn("unexpected timing group end");
            current_group = 0;
            continue;
        }

        if (line.rfind("timinggroup(", 0) == 0) {
            if (current_group) warn("nested timing group");
            if (doc.timing_groups.size() >= kMaxAffTimingGroups) {
                warn("timing group limit exceeded");
                continue;
            }
            const size_t open = line.find('(');
            const size_t close = line.find(')', open);
            std::string attrs;
            if (open != std::string_view::npos && close != std::string_view::npos && close > open) {
                attrs = std::string(trim_sv(line.substr(open + 1, close - open - 1)));
            }
            if (close == std::string_view::npos) warn("missing timing group closing parenthesis");
            current_group = next_group_id++;
            if (source) source->timing_groups.push_back(range());
            doc.timing_groups.push_back(AffTimingGroup{current_group, std::move(attrs)});
            continue;
        }

        if (doc.events.size() >= kMaxAffEvents) {
            warn("event count limit exceeded");
            break;
        }

        // Keep trailing comments outside the statement range without interpreting
        // embedded slashes in custom arguments or header values.
        if (const auto semicolon = line.rfind(';'); semicolon != std::string_view::npos &&
            trim_sv(line.substr(semicolon + 1)).starts_with("//")) {
            line = line.substr(0, semicolon + 1);
        }

        // Strip trailing semicolon for parsing
        std::string_view stmt = line;
        if (!stmt.empty() && stmt.back() == ';') {
            stmt.remove_suffix(1);
            stmt = trim_sv(stmt);
        }

        AffEvent ev;
        ev.timing_group = current_group;
        ev.source_line = static_cast<int32_t>(line_no); // bounded by kMaxAffInputBytes

        // Ground Tap: (time, lane)
        if (!stmt.empty() && stmt.front() == '(' && stmt.back() == ')') {
            const auto args = split_csv(stmt.substr(1, stmt.size() - 2));
            if (args.size() >= 2) {
                ev.type = AffEventType::Tap;
                ev.time_ms = parse_i32(args[0]);
                ev.end_time_ms = ev.time_ms;
                ev.lane = parse_f32(args[1]);
                if (source) source->events.push_back(range());
                doc.events.push_back(std::move(ev));
            } else {
                warn("malformed tap");
            }
            continue;
        }

        const size_t lparen = stmt.find('(');
        if (lparen == std::string_view::npos) {
            warn("unrecognized statement");
            continue;
        }
        const std::string_view kw = trim_sv(stmt.substr(0, lparen));
        const size_t rparen = stmt.find(')', lparen);
        if (rparen == std::string_view::npos) {
            warn("missing ')'");
            continue;
        }
        const auto args = split_csv(stmt.substr(lparen + 1, rparen - lparen - 1));

        if (kw == "timing" && args.size() >= 3) {
            ev.type = AffEventType::Timing;
            ev.time_ms = parse_i32(args[0]);
            ev.bpm = parse_f32(args[1]);
            ev.beats = parse_f32(args[2]);
        } else if (kw == "hold" && args.size() >= 3) {
            ev.type = AffEventType::Hold;
            ev.time_ms = parse_i32(args[0]);
            ev.end_time_ms = parse_i32(args[1]);
            ev.lane = parse_f32(args[2]);
        } else if (kw == "arc" && args.size() >= 10) {
            ev.type = AffEventType::Arc;
            ev.time_ms = parse_i32(args[0]);
            ev.end_time_ms = parse_i32(args[1]);
            ev.x1 = parse_f32(args[2]);
            ev.x2 = parse_f32(args[3]);
            ev.easing = args[4];
            ev.y1 = parse_f32(args[5]);
            ev.y2 = parse_f32(args[6]);
            ev.color = parse_i32(args[7]);
            ev.fx = args[8];
            ev.arctype = args[9];
            ev.is_skyline = (args[9] == "true" || args[9] == "1");

            // Optional trailing [arctap(t1),arctap(t2),...]
            const size_t lbrack = stmt.find('[', rparen);
            const size_t rbrack = stmt.rfind(']');
            if (lbrack != std::string_view::npos && rbrack != std::string_view::npos && rbrack > lbrack) {
                const auto taps = split_csv(stmt.substr(lbrack + 1, rbrack - lbrack - 1), kMaxAffArctapsPerArc);
                for (const auto& tstr : taps) {
                    const size_t ap = tstr.find('(');
                    const size_t bp = tstr.find(')', ap);
                    if (ap != std::string::npos && bp != std::string::npos && bp > ap) {
                        ev.arctaps.push_back(parse_i32(std::string_view(tstr).substr(ap + 1, bp - ap - 1)));
                    }
                }
            }
        } else if (kw == "camera" && args.size() >= 9) {
            ev.type = AffEventType::Camera;
            ev.time_ms = parse_i32(args[0]);
            ev.cam_tx = parse_f32(args[1]);
            ev.cam_ty = parse_f32(args[2]);
            ev.cam_tz = parse_f32(args[3]);
            ev.cam_rx = parse_f32(args[4]);
            ev.cam_ry = parse_f32(args[5]);
            ev.cam_rz = parse_f32(args[6]);
            ev.cam_easing = args[7];
            ev.duration_ms = parse_i32(args[8]);
            ev.end_time_ms = saturating_add_i32(ev.time_ms, ev.duration_ms);
        } else if (kw == "scenecontrol" && args.size() >= 2) {
            ev.type = AffEventType::SceneControl;
            ev.time_ms = parse_i32(args[0]);
            ev.sc_type = args[1];
            for (size_t i = 2; i < args.size(); ++i) {
                ev.sc_params.push_back(args[i]);
            }
        } else {
            if (kw == "timing" || kw == "hold" || kw == "arc" || kw == "camera" || kw == "scenecontrol") {
                warn("too few event arguments");
            }
            ev.type = AffEventType::Custom;
            ev.custom_keyword = std::string(kw);
            ev.custom_args = args;
            ev.raw_line = std::string(line);
            if (!args.empty()) {
                bool ok = false;
                const int32_t t = parse_i32(args[0], &ok);
                if (ok) ev.time_ms = t;
            }
        }
        if (source) source->events.push_back(range());
        doc.events.push_back(std::move(ev));
    }
    if (!in_body) warn("missing header separator");
    if (current_group) warn("unterminated timing group");
    return doc;
}

std::string AffDocument::serialize() const {
    std::ostringstream os;
    os << "AudioOffset:" << audio_offset << "\n";
    if (has_density_factor) {
        os << "TimingPointDensityFactor:" << format_f2(timing_point_density_factor) << "\n";
    }
    for (const auto& [k, v] : extra_headers) {
        os << k << ":" << v << "\n";
    }
    os << "-\n";

    // Emit root timing group (id == 0) first
    for (const auto& ev : events) {
        if (ev.timing_group == 0) {
            os << serialize_event_line(ev) << "\n";
        }
    }

    // Emit each explicit timinggroup(attrs){ ... };
    for (const auto& tg : timing_groups) {
        if (tg.id == 0) continue;
        os << "timinggroup(" << tg.attributes << "){\n";
        for (const auto& ev : events) {
            if (ev.timing_group == tg.id) {
                os << "  " << serialize_event_line(ev) << "\n";
            }
        }
        os << "};\n";
    }
    return os.str();
}

AffStats AffDocument::compute_stats() const {
    AffStats st{};
    st.timing_group_count = std::max<size_t>(1, timing_groups.size());
    for (const auto& ev : events) {
        st.max_time_ms = std::max(st.max_time_ms, std::max(ev.time_ms, ev.end_time_ms));
        switch (ev.type) {
            case AffEventType::Timing: ++st.timing_count; break;
            case AffEventType::Tap: ++st.tap_count; break;
            case AffEventType::Hold: ++st.hold_count; break;
            case AffEventType::Arc:
                if (ev.is_skyline) ++st.skyline_count;
                else ++st.arc_count;
                st.arctap_count += ev.arctaps.size();
                for (int32_t at : ev.arctaps) st.max_time_ms = std::max(st.max_time_ms, at);
                break;
            case AffEventType::Camera: ++st.camera_count; break;
            case AffEventType::SceneControl: ++st.scenecontrol_count; break;
            case AffEventType::Custom: ++st.custom_count; break;
        }
    }
    return st;
}

} // namespace ark::runtime
