#pragma once

#include <cctype>
#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>

namespace Manager::CloudSavePath {
namespace detail {
inline int HexDigit(char c) {
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}
} // namespace detail

// Resolves a PROPFIND href beneath the exact backup directory being walked.
// The response is untrusted: decoded separators and dot segments must never
// escape the local restore root, including on a different host OS.
inline std::optional<std::filesystem::path> ResolveRestorePath(const std::string& localRoot, const std::string& href,
                                                               const std::string& remoteDir) {
    if (localRoot.empty())
        return std::nullopt;
    const size_t pathEnd = href.find_first_of("?#");
    const std::string hrefPath = href.substr(0, pathEnd);
    std::string remote = remoteDir;
    while (!remote.empty() && remote.back() == '/')
        remote.pop_back();
    while (!remote.empty() && remote.front() == '/')
        remote.erase(remote.begin());
    if (remote.empty())
        return std::nullopt;

    const std::string marker = remote + "/";
    const size_t markerPos = hrefPath.rfind(marker);
    if (markerPos == std::string::npos)
        return std::nullopt;
    const bool validBoundary =
        markerPos == 0 || hrefPath[markerPos - 1] == '/' || (hrefPath[markerPos - 1] == ':' && markerPos >= 2);
    if (!validBoundary)
        return std::nullopt;

    const std::string encoded = hrefPath.substr(markerPos + marker.size());
    std::string relative;
    relative.reserve(encoded.size() + 1);
    for (size_t i = 0; i < encoded.size(); ++i) {
        if (encoded[i] != '%') {
            relative.push_back(encoded[i]);
            continue;
        }
        if (i + 2 >= encoded.size())
            return std::nullopt;
        const int high = detail::HexDigit(encoded[i + 1]);
        const int low = detail::HexDigit(encoded[i + 2]);
        if (high < 0 || low < 0)
            return std::nullopt;
        relative.push_back(static_cast<char>((high << 4) | low));
        i += 2;
    }

    if (!relative.empty() && relative.back() == '/')
        relative.pop_back();
    if (relative.empty() || relative.front() == '/' || relative.front() == '\\' ||
        relative.find('\0') != std::string::npos || relative.find_first_of("\r\n") != std::string::npos)
        return std::nullopt;

    std::filesystem::path safeRelative;
    size_t segmentStart = 0;
    bool firstSegment = true;
    while (segmentStart <= relative.size()) {
        const size_t segmentEnd = relative.find_first_of("/\\", segmentStart);
        const std::string segment = relative.substr(segmentStart, segmentEnd - segmentStart);
        if (segment.empty() || segment == "." || segment == ".." ||
            (firstSegment && segment.find(':') != std::string::npos))
            return std::nullopt;
        safeRelative /= std::filesystem::path(std::u8string(segment.begin(), segment.end()));
        firstSegment = false;
        if (segmentEnd == std::string::npos)
            break;
        segmentStart = segmentEnd + 1;
    }

    const std::filesystem::path root = std::filesystem::path(std::u8string(localRoot.begin(), localRoot.end()));
    const std::filesystem::path candidate = (root / safeRelative).lexically_normal();
    const auto normalizedRoot = root.lexically_normal();
    auto rootPart = normalizedRoot.begin();
    const auto rootEnd = normalizedRoot.end();
    for (auto candidatePart = candidate.begin(); rootPart != rootEnd; ++rootPart, ++candidatePart) {
        if (candidatePart == candidate.end() || *candidatePart != *rootPart)
            return std::nullopt;
    }
    if (candidate == normalizedRoot)
        return std::nullopt;

    std::error_code ec;
    const auto canonicalRoot = std::filesystem::weakly_canonical(root, ec);
    if (ec || canonicalRoot.empty())
        return std::nullopt;
    const auto canonicalParent = std::filesystem::weakly_canonical(candidate.parent_path(), ec);
    if (ec || canonicalParent.empty())
        return std::nullopt;
    auto canonicalRootPart = canonicalRoot.begin();
    for (auto candidatePart = canonicalParent.begin(); canonicalRootPart != canonicalRoot.end();
         ++canonicalRootPart, ++candidatePart) {
        if (candidatePart == canonicalParent.end() || *candidatePart != *canonicalRootPart)
            return std::nullopt;
    }
    if (std::filesystem::is_symlink(candidate, ec))
        return std::nullopt;
    if (ec && ec != std::errc::no_such_file_or_directory)
        return std::nullopt;
    return candidate;
}
} // namespace Manager::CloudSavePath
