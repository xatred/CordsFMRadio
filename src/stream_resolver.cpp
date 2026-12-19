#include "stream_resolver.h"
#include "logger.h"

#include <windows.h>
#include <winhttp.h>
#include <algorithm>
#include <cctype>
#include <regex>
#include <sstream>
#include <string>

namespace cordsfm {

namespace {

std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return {};
    int len = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    if (len <= 0) return {};
    std::wstring out(static_cast<size_t>(len - 1), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, out.data(), len);
    return out;
}

std::string WideToUtf8(const std::wstring& s) {
    if (s.empty()) return {};
    int len = WideCharToMultiByte(CP_UTF8, 0, s.c_str(), -1, nullptr, 0, nullptr, nullptr);
    if (len <= 0) return {};
    std::string out(static_cast<size_t>(len - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.c_str(), -1, out.data(), len, nullptr, nullptr);
    return out;
}

std::string ToLower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

bool HasAudioExtension(const std::string& url) {
    std::string lower = ToLower(url);
    auto q = lower.find('?');
    if (q != std::string::npos) lower.resize(q);
    return lower.ends_with(".mp3") || lower.ends_with(".aac") ||
           lower.ends_with(".ogg") || lower.ends_with(".flac") ||
           lower.ends_with(".m4a") || lower.ends_with(".wav") ||
           lower.ends_with(".m3u8");
}

std::string MakeAbsoluteUrl(const std::string& baseUrl, const std::string& maybeRel) {
    if (maybeRel.rfind("http://", 0) == 0 || maybeRel.rfind("https://", 0) == 0) {
        return maybeRel;
    }
    if (maybeRel.rfind("//", 0) == 0) {
        return "https:" + maybeRel;
    }
    auto schemeEnd = baseUrl.find("://");
    if (schemeEnd == std::string::npos) return maybeRel;
    auto pathStart = baseUrl.find('/', schemeEnd + 3);
    std::string origin = (pathStart == std::string::npos) ? baseUrl : baseUrl.substr(0, pathStart);
    if (!maybeRel.empty() && maybeRel[0] == '/') {
        return origin + maybeRel;
    }
    auto lastSlash = baseUrl.rfind('/');
    if (lastSlash != std::string::npos && lastSlash > schemeEnd + 2) {
        return baseUrl.substr(0, lastSlash + 1) + maybeRel;
    }
    return origin + "/" + maybeRel;
}

struct HttpResponse {
    bool ok = false;
    std::string contentType;
    std::string body;
};

HttpResponse HttpGet(const std::string& url, size_t maxBytes = 256 * 1024) {
    HttpResponse res;
    std::wstring wurl = Utf8ToWide(url);

    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t host[256]{};
    wchar_t path[1024]{};
    uc.lpszHostName = host;
    uc.dwHostNameLength = 256;
    uc.lpszUrlPath = path;
    uc.dwUrlPathLength = 1024;

    if (!WinHttpCrackUrl(wurl.c_str(), static_cast<DWORD>(wurl.size()), 0, &uc)) {
        return res;
    }

    HINTERNET hSession = WinHttpOpen(L"CordsFMRadio/1.0",
        WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession) return res;

    WinHttpSetTimeouts(hSession, 5000, 5000, 5000, 8000);

    HINTERNET hConnect = WinHttpConnect(hSession, host, uc.nPort, 0);
    if (!hConnect) {
        WinHttpCloseHandle(hSession);
        return res;
    }

    DWORD flags = (uc.nScheme == INTERNET_SCHEME_HTTPS) ? WINHTTP_FLAG_SECURE : 0;
    HINTERNET hRequest = WinHttpOpenRequest(hConnect, L"GET", path, nullptr,
        WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
    if (!hRequest) {
        WinHttpCloseHandle(hConnect);
        WinHttpCloseHandle(hSession);
        return res;
    }

    if (WinHttpSendRequest(hRequest, WINHTTP_NO_ADDITIONAL_HEADERS, 0,
                           WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
        WinHttpReceiveResponse(hRequest, nullptr)) {

        DWORD statusCode = 0;
        DWORD scSize = sizeof(statusCode);
        WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &statusCode, &scSize, WINHTTP_NO_HEADER_INDEX);
        LogInfo("HTTP " + std::to_string(statusCode) + " from " + url);

        wchar_t ctBuf[256]{};
        DWORD ctSize = sizeof(ctBuf);
        if (WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_CONTENT_TYPE,
                                WINHTTP_HEADER_NAME_BY_INDEX, ctBuf, &ctSize, WINHTTP_NO_HEADER_INDEX)) {
            res.contentType = ToLower(WideToUtf8(ctBuf));
        }

        // If it's already a live audio stream, don't drain the body.
        if (res.contentType.find("audio/") != std::string::npos ||
            res.contentType.find("application/ogg") != std::string::npos ||
            res.contentType.find("application/vnd.apple.mpegurl") != std::string::npos) {
            res.ok = true;
        } else {
            DWORD avail = 0;
            while (res.body.size() < maxBytes &&
                   WinHttpQueryDataAvailable(hRequest, &avail) && avail > 0) {
                size_t toRead = std::min<size_t>(avail, maxBytes - res.body.size());
                std::string chunk(toRead, '\0');
                DWORD read = 0;
                if (!WinHttpReadData(hRequest, chunk.data(), static_cast<DWORD>(toRead), &read) || read == 0) {
                    break;
                }
                chunk.resize(read);
                res.body += chunk;
            }
            res.ok = true;
        }
    } else {
        DWORD err = GetLastError();
        LogError("WinHTTP request failed for " + url + " (GetLastError=" + std::to_string(err) + ").");
    }

    WinHttpCloseHandle(hRequest);
    WinHttpCloseHandle(hConnect);
    WinHttpCloseHandle(hSession);
    return res;
}

std::string ExtractFromPlaylist(const std::string& baseUrl, const std::string& body) {
    std::istringstream iss(body);
    std::string line;
    while (std::getline(iss, line)) {
        // Trim whitespace
        while (!line.empty() && std::isspace(static_cast<unsigned char>(line.back()))) line.pop_back();
        size_t start = 0;
        while (start < line.size() && std::isspace(static_cast<unsigned char>(line[start]))) ++start;
        line = line.substr(start);

        if (line.empty() || line[0] == '#') continue;
        if (ToLower(line).rfind("file", 0) == 0) {
            auto eq = line.find('=');
            if (eq != std::string::npos) {
                return MakeAbsoluteUrl(baseUrl, line.substr(eq + 1));
            }
        }
        if (line.rfind("http://", 0) == 0 || line.rfind("https://", 0) == 0) {
            return line;
        }
    }
    return {};
}

std::string ExtractFromHtmlOrJson(const std::string& baseUrl, const std::string& body) {
    static const std::regex kAudioSrc(R"re(<(?:audio|source)[^>]+src=["']([^"']+)["'])re", std::regex::icase);
    static const std::regex kJsonUrl(R"re("(?:stream|streamUrl|audio|audioUrl|mp3|src|url)"\s*:\s*"([^"]+\.(?:mp3|aac|ogg|m3u8|flac|m4a)(?:\?[^"]*)?)")re", std::regex::icase);
    static const std::regex kAnyAudioUrl(R"re((https?://[^\s"'<>]+\.(?:mp3|aac|ogg|m3u8|flac|m4a)(?:\?[^\s"'<>]*)?))re", std::regex::icase);

    std::smatch m;
    if (std::regex_search(body, m, kAudioSrc)) {
        return MakeAbsoluteUrl(baseUrl, m[1].str());
    }
    if (std::regex_search(body, m, kJsonUrl)) {
        return MakeAbsoluteUrl(baseUrl, m[1].str());
    }
    if (std::regex_search(body, m, kAnyAudioUrl)) {
        return m[1].str();
    }
    return {};
}

} // namespace

std::string ResolveStreamUrl(const std::string& inputUrl) {
    if (inputUrl.empty()) return {};
    if (HasAudioExtension(inputUrl)) {
        return inputUrl;
    }

    LogInfo("Resolving stream endpoint: " + inputUrl);
    HttpResponse res = HttpGet(inputUrl);
    if (!res.ok) {
        LogWarn("Could not fetch metadata from " + inputUrl + "; trying URL directly.");
        return inputUrl;
    }

    if (res.contentType.find("audio/") != std::string::npos ||
        res.contentType.find("application/ogg") != std::string::npos ||
        res.contentType.find("mpegurl") != std::string::npos) {
        LogInfo("Direct audio stream detected (" + res.contentType + ").");
        return inputUrl;
    }

    std::string lowerUrl = ToLower(inputUrl);
    if (lowerUrl.ends_with(".m3u") || lowerUrl.ends_with(".pls") ||
        res.contentType.find("x-mpegurl") != std::string::npos ||
        res.contentType.find("scpls") != std::string::npos) {
        std::string found = ExtractFromPlaylist(inputUrl, res.body);
        if (!found.empty()) {
            LogInfo("Resolved playlist URL -> " + found);
            return found;
        }
    }

    std::string found = ExtractFromHtmlOrJson(inputUrl, res.body);
    if (!found.empty()) {
        LogInfo("Resolved page/JSON audio URL -> " + found);
        return found;
    }

    LogWarn("No direct <audio>/MP3 URL found on page; set StreamUrl directly in CordsFMRadio.ini.");
    return inputUrl;
}

} // namespace cordsfm
