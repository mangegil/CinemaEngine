#include "PosePresetFile.h"
#include <Windows.h>
#include <algorithm>
#include <cmath>
#include <fstream>
#include <iomanip>
#include <iterator>
#include <locale>
#include <sstream>
#include <utility>

namespace Cinema::Control {
namespace {
constexpr std::string_view kMagic = "CINEMA_POSE_PRESET_V1";
constexpr std::uint32_t kMaxCount = 1024U;
constexpr std::uintmax_t kMaxBytes = 512U * 1024U;
bool GoodName(const std::string& s) noexcept {
    if (s.empty() || s.size() > 192) return false;
    for (const unsigned char ch : s)
        if (ch < 0x20U || ch == 0x7FU) return false;
    return true;
}
bool DeltaValid(const PosePresetDelta& v) noexcept {
    if (!GoodName(v.bone)) return false;
    for (std::size_t i = 0; i < v.channels.size(); ++i) {
        const float f = v.channels[i];
        if (!std::isfinite(f)) return false;
        if (i < 3 && std::abs(f) > 100000.0F) return false;
        if (i >= 3 && i < 6 && std::abs(f) > 50.0F) return false;
    }
    return v.channels[6] > 0.0001F && v.channels[6] <= 20.0F;
}
bool SemanticValid(const PosePresetSemantic& v) noexcept {
    if (!GoodName(v.bone)) return false;
    for (float f : v.channels)
        if (!std::isfinite(f) || std::abs(f) > 50.0F) return false;
    return true;
}
template <class T, class Validator>
bool CheckRows(const std::vector<T>& rows, Validator validate) noexcept {
    if (rows.size() > kMaxCount) return false;
    // No allocation inside Validate() noexcept. Each file is capped at
    // 1024 rows, so checking repeated names directly is inexpensive.
    for (std::size_t i = 0; i < rows.size(); ++i) {
        if (!validate(rows[i])) return false;
        for (std::size_t j = 0; j < i; ++j)
            if (rows[i].bone == rows[j].bone) return false;
    }
    return true;
}
void PrintDeltas(std::ostringstream& s,
    std::string_view tag, std::vector<PosePresetDelta> rows) {
    std::sort(rows.begin(), rows.end(),
        [](const auto& a, const auto& b) {return a.bone < b.bone;});
    s << tag << ' ' << rows.size() << '\n';
    for (const auto& v : rows) {
        s << std::quoted(v.bone);
        for (float f : v.channels) s << ' ' << f;
        s << '\n';
    }
}
void PrintSemantics(std::ostringstream& s,
    std::vector<PosePresetSemantic> rows) {
    std::sort(rows.begin(), rows.end(),
        [](const auto& a, const auto& b) {return a.bone < b.bone;});
    s << "SEMANTIC " << rows.size() << '\n';
    for (const auto& v : rows) {
        s << std::quoted(v.bone);
        for (float f : v.channels) s << ' ' << f;
        s << '\n';
    }
}
std::string Encode(const PosePresetData& data) {
    std::ostringstream s;
    s.imbue(std::locale::classic());
    s << std::setprecision(9) << kMagic << '\n';
    s << "BASE_MODE " << data.baseMode << '\n';
    PrintDeltas(s, "BONES", data.bones);
    PrintDeltas(s, "BREAST", data.breast);
    PrintSemantics(s, data.semantic);
    return s.str();
}
bool ReadDeltaRows(std::istringstream& in, std::string_view tag,
    std::vector<PosePresetDelta>& out) {
    std::string current;
    std::uint32_t count{};
    if (!(in >> current >> count) || current != tag || count > kMaxCount) return false;
    out.reserve(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        PosePresetDelta row{};
        if (!(in >> std::quoted(row.bone))) return false;
        for (float& v : row.channels)
            if (!(in >> v)) return false;
        out.emplace_back(std::move(row));
    }
    return true;
}
bool ReadSemantics(std::istringstream& in,
    std::vector<PosePresetSemantic>& out) {
    std::string tag;
    std::uint32_t count{};
    if (!(in >> tag >> count) || tag != "SEMANTIC" || count > kMaxCount) return false;
    out.reserve(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        PosePresetSemantic row{};
        if (!(in >> std::quoted(row.bone))) return false;
        for (float& v : row.channels)
            if (!(in >> v)) return false;
        out.emplace_back(std::move(row));
    }
    return true;
}
bool Decode(const std::string& payload, PosePresetData& out) {
    std::istringstream in(payload);
    in.imbue(std::locale::classic());
    std::string magic, tag;
    PosePresetData candidate{};
    if (!(in >> magic) || magic != kMagic ||
        !(in >> tag >> candidate.baseMode) || tag != "BASE_MODE" ||
        !ReadDeltaRows(in, "BONES", candidate.bones) ||
        !ReadDeltaRows(in, "BREAST", candidate.breast) ||
        !ReadSemantics(in, candidate.semantic)) return false;
    in >> std::ws;
    if (!in.eof() || !PosePresetFile::Validate(candidate)) return false;
    out = std::move(candidate);
    return true;
}
}
std::filesystem::path PosePresetFile::SlotPath(std::uint32_t slot) {
    if (slot < 1U || slot > 8U) return {};
    const auto name = std::wstring(L"PoseSlot0") +
        std::to_wstring(slot) + L".cpose";
    return std::filesystem::path(L"Data")/L"SKSE"/L"Plugins"/
        L"Cinema"/L"Poses"/name;
}
std::uint64_t PosePresetFile::HashPayload(const std::string& text) noexcept {
    std::uint64_t hash = 14695981039346656037ULL;
    for (const unsigned char ch : text) {hash ^= ch; hash *= 1099511628211ULL;}
    return hash;
}
bool PosePresetFile::Validate(const PosePresetData& data) noexcept {
    return data.baseMode <= 1U &&
        CheckRows(data.bones, DeltaValid) &&
        CheckRows(data.breast, DeltaValid) &&
        CheckRows(data.semantic, SemanticValid);
}
bool PosePresetFile::Save(const std::filesystem::path& path,
    const PosePresetData& data, std::string& error) noexcept {
    try {
        if (path.empty() || !Validate(data)) {error="POSE_INVALID_DATA";return false;}
        const auto payload = Encode(data);
        if (payload.size() > kMaxBytes - 100U) {error="POSE_TOO_LARGE";return false;}
        std::ostringstream trailer;
        trailer << "CHECKSUM " << std::hex << std::uppercase
            << HashPayload(payload) << '\n';
        std::error_code ec;
        std::filesystem::create_directories(path.parent_path(), ec);
        if (ec) {error="POSE_DIRECTORY_FAILED";return false;}
        auto temp=path; temp+=L".tmp";
        auto backup=path; backup+=L".bak";
        {
            std::ofstream stream(temp,std::ios::binary|std::ios::trunc);
            if (!stream) {error="POSE_OPEN_FAILED";return false;}
            stream << payload << trailer.str();
            stream.flush();
            if (!stream) {error="POSE_WRITE_FAILED";return false;}
            stream.close();
            if (!stream) {error="POSE_CLOSE_FAILED";return false;}
        }
        if (std::filesystem::is_regular_file(path, ec) && !ec &&
            !::CopyFileW(path.c_str(),backup.c_str(),FALSE)) {
            std::filesystem::remove(temp,ec);
            error="POSE_BACKUP_FAILED";return false;
        }
        if (!::MoveFileExW(temp.c_str(),path.c_str(),
            MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            std::filesystem::remove(temp,ec);
            error="POSE_ATOMIC_REPLACE_FAILED";return false;
        }
        error="POSE_SAVED";return true;
    } catch (...) {error="POSE_IO_EXCEPTION";return false;}
}
bool PosePresetFile::Load(const std::filesystem::path& path,
    PosePresetData& data, std::string& error) noexcept {
    try {
        std::error_code ec;
        if (path.empty() || !std::filesystem::is_regular_file(path,ec) || ec) {
            error="POSE_FILE_NOT_FOUND";return false;
        }
        const auto bytes=std::filesystem::file_size(path,ec);
        if (ec || bytes < 50U || bytes > kMaxBytes) {
            error="POSE_FILE_SIZE_INVALID";return false;
        }
        std::ifstream stream(path,std::ios::binary);
        if (!stream) {error="POSE_OPEN_FAILED";return false;}
        const std::string body((std::istreambuf_iterator<char>(stream)),
            std::istreambuf_iterator<char>());
        const auto pos=body.rfind("CHECKSUM ");
        if (pos == std::string::npos) {error="POSE_CHECKSUM_MISSING";return false;}
        const auto payload=body.substr(0,pos);
        if (payload.empty() || payload.back()!='\n') {
            error="POSE_FORMAT_INVALID";return false;
        }
        std::istringstream tail(body.substr(pos));
        tail.imbue(std::locale::classic());
        std::string tag;
        std::uint64_t stored{};
        if (!(tail >> tag >> std::hex >> stored) || tag!="CHECKSUM") {
            error="POSE_CHECKSUM_INVALID";return false;
        }
        tail >> std::ws;
        if (!tail.eof() || stored!=HashPayload(payload)) {
            error="POSE_INTEGRITY_FAILED";return false;
        }
        PosePresetData candidate{};
        if (!Decode(payload,candidate)) {error="POSE_FORMAT_INVALID";return false;}
        data=std::move(candidate);
        error="POSE_LOADED";return true;
    } catch (...) {error="POSE_IO_EXCEPTION";return false;}
}
}