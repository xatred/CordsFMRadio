#include "stream_resolver.h"
#include "logger.h"

#include <windows.h>
#include <winhttp.h>
#include <algorithm>
#include <cctype>
#include <cstdlib>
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

std::string GetOrigin(const std::string& url) {
    auto schemeEnd = url.find("://");
    if (schemeEnd == std::string::npos) return url;
    auto pathStart = url.find('/', schemeEnd + 3);
    return (pathStart == std::string::npos) ? url : url.substr(0, pathStart);
}

std::string MakeAbsoluteUrl(const std::string& baseUrl, const std::string& maybeRel) {
    if (maybeRel.rfind("http://", 0) == 0 || maybeRel.rfind("https://", 0) == 0) {
        return maybeRel;
    }
    if (maybeRel.rfind("//", 0) == 0) {
        return "https:" + maybeRel;
    }
    std::string origin = GetOrigin(baseUrl);
    if (!maybeRel.empty() && maybeRel[0] == '/') {
        return origin + maybeRel;
    }
    auto schemeEnd = baseUrl.find("://");
    auto lastSlash = baseUrl.rfind('/');
    if (schemeEnd != std::string::npos && lastSlash != std::string::npos && lastSlash > schemeEnd + 2) {
        return baseUrl.substr(0, lastSlash + 1) + maybeRel;
    }
    return origin + "/" + maybeRel;
}

struct HttpResponse {
    bool ok = false;
    DWORD statusCode = 0;
    std::string contentType;
    std::string body;
};

HttpResponse HttpGet(const std::string& url, size_t maxBytes = 512 * 1024) {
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

    HINTERNET hSession = WinHttpOpen(L"CordsFMRadio/2.0",
        WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!hSession) return res;

    DWORD tlsProtocols = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
#ifdef WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3
    tlsProtocols |= WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3;
#endif
    WinHttpSetOption(hSession, WINHTTP_OPTION_SECURE_PROTOCOLS, &tlsProtocols, sizeof(tlsProtocols));
    WinHttpSetTimeouts(hSession, 4000, 4000, 4000, 6000);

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

        DWORD scSize = sizeof(res.statusCode);
        WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                            WINHTTP_HEADER_NAME_BY_INDEX, &res.statusCode, &scSize, WINHTTP_NO_HEADER_INDEX);
        LogInfo("HTTP " + std::to_string(res.statusCode) + " from " + url);

        wchar_t ctBuf[256]{};
        DWORD ctSize = sizeof(ctBuf);
        if (WinHttpQueryHeaders(hRequest, WINHTTP_QUERY_CONTENT_TYPE,
                                WINHTTP_HEADER_NAME_BY_INDEX, ctBuf, &ctSize, WINHTTP_NO_HEADER_INDEX)) {
            res.contentType = ToLower(WideToUtf8(ctBuf));
        }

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

std::string ExtractJsonString(const std::string& json, const char* key, size_t startPos = 0, size_t endPos = std::string::npos) {
    std::string needle = std::string("\"") + key + "\"";
    auto k = json.find(needle, startPos);
    if (k == std::string::npos || (endPos != std::string::npos && k >= endPos)) return {};
    auto colon = json.find(':', k + needle.size());
    if (colon == std::string::npos || (endPos != std::string::npos && colon >= endPos)) return {};
    auto q1 = json.find('"', colon + 1);
    if (q1 == std::string::npos || (endPos != std::string::npos && q1 >= endPos)) return {};
    std::string between = json.substr(colon + 1, q1 - (colon + 1));
    if (between.find("null") != std::string::npos || between.find(',') != std::string::npos) return {};
    auto q2 = json.find('"', q1 + 1);
    if (q2 == std::string::npos || (endPos != std::string::npos && q2 >= endPos)) return {};
    return json.substr(q1 + 1, q2 - q1 - 1);
}

double ExtractJsonNumber(const std::string& json, const char* key, size_t startPos = 0, size_t endPos = std::string::npos, double fallback = 0.0) {
    std::string needle = std::string("\"") + key + "\"";
    auto k = json.find(needle, startPos);
    if (k == std::string::npos || (endPos != std::string::npos && k >= endPos)) return fallback;
    auto colon = json.find(':', k + needle.size());
    if (colon == std::string::npos || (endPos != std::string::npos && colon >= endPos)) return fallback;
    size_t p = colon + 1;
    while (p < json.size() && std::isspace(static_cast<unsigned char>(json[p]))) ++p;
    if (p >= json.size()) return fallback;
    char* endPtr = nullptr;
    double val = std::strtod(json.c_str() + p, &endPtr);
    if (endPtr == json.c_str() + p) return fallback;
    return val;
}

// Finds the Nth top-level {...} object inside the "queue":[ ... ] array.
bool FindQueueObjectRange(const std::string& json, int targetIndex, size_t& outStart, size_t& outEnd) {
    size_t qKey = json.find("\"queue\"");
    if (qKey == std::string::npos) return false;
    size_t arrStart = json.find('[', qKey);
    if (arrStart == std::string::npos) return false;

    int depth = 0;
    int objIndex = -1;
    size_t objStart = std::string::npos;
    bool inString = false;
    bool escape = false;

    for (size_t i = arrStart + 1; i < json.size(); ++i) {
        char ch = json[i];
        if (inString) {
            if (escape) { escape = false; continue; }
            if (ch == '\\') { escape = true; continue; }
            if (ch == '"') inString = false;
            continue;
        }
        if (ch == '"') { inString = true; continue; }
        if (ch == '{') {
            if (depth == 0) {
                ++objIndex;
                objStart = i;
            }
            ++depth;
        } else if (ch == '}') {
            --depth;
            if (depth == 0 && objIndex == targetIndex && objStart != std::string::npos) {
                outStart = objStart;
                outEnd = i + 1;
                return true;
            }
        } else if (ch == ']' && depth == 0) {
            break;
        }
    }
    return false;
}

std::string ExtractFromPlaylist(const std::string& baseUrl, const std::string& body) {
    std::istringstream iss(body);
    std::string line;
    while (std::getline(iss, line)) {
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

bool FetchCordsFmLive(const std::string& baseUrl, CordsLiveTrack& outTrack) {
    outTrack = {};
    if (baseUrl.empty() || HasAudioExtension(baseUrl)) return false;

    std::string apiUrl = baseUrl;
    if (ToLower(apiUrl).find("/api/live") == std::string::npos) {
        apiUrl = GetOrigin(baseUrl) + "/api/live";
    }

    LogInfo("Fetching cords.fm live API: " + apiUrl);
    HttpResponse res = HttpGet(apiUrl);
    if (!res.ok || res.statusCode != 200 || res.contentType.find("json") == std::string::npos) {
        return false;
    }

    const std::string& j = res.body;
    bool paused = (j.find("\"broadcastPaused\":true") != std::string::npos ||
                   j.find("\"broadcastPaused\": true") != std::string::npos);
    outTrack.paused = paused;

    if (paused) {
        std::string offAudio = ExtractJsonString(j, "offlineAudioUrl");
        if (!offAudio.empty()) {
            outTrack.url = MakeAbsoluteUrl(apiUrl, offAudio);
            outTrack.title = "Offline";
            outTrack.artist = "cordsFM";
            LogInfo("cords.fm broadcast is paused; using offlineAudioUrl -> " + outTrack.url);
            return true;
        }
    }

    // Parse live: { index, offsetSec, startedAtMs, endsAtMs }
    // Match "\"live\":{" explicitly so we don't hit "\"broadcastHealth\":\"live\""!
    int liveIndex = 0;
    double offsetSec = 0.0;
    size_t livePos = j.find("\"live\":{");
    if (livePos == std::string::npos) {
        livePos = j.find("\"live\": {");
    }
    if (livePos != std::string::npos) {
        size_t liveEnd = j.find('}', livePos);
        liveIndex = static_cast<int>(ExtractJsonNumber(j, "index", livePos, liveEnd, 0.0));
        if (liveIndex < 0) liveIndex = 0;
        offsetSec = ExtractJsonNumber(j, "offsetSec", livePos, liveEnd, 0.0);
        if (offsetSec < 0.0) offsetSec = 0.0;

        static bool s_loggedLive = false;
        if (!s_loggedLive) {
            s_loggedLive = true;
            LogInfo("Raw /api/live object: " + j.substr(livePos, std::min<size_t>(180, j.size() - livePos)));
        }
    } else {
        static bool s_loggedNoLive = false;
        if (!s_loggedNoLive) {
            s_loggedNoLive = true;
            LogWarn("No \"live\":{ object in /api/live response (bytes=" + std::to_string(j.size()) + ")");
        }
    }

    size_t itemStart = 0;
    size_t itemEnd = std::string::npos;
    bool queueOk = FindQueueObjectRange(j, liveIndex, itemStart, itemEnd);
    if (!queueOk) {
        static bool s_loggedOnce = false;
        if (!s_loggedOnce) {
            s_loggedOnce = true;
            LogWarn("FindQueueObjectRange failed for index=" + std::to_string(liveIndex) +
                    " | live snippet: " + (livePos != std::string::npos ? j.substr(livePos, 160) : "<no live key>"));
        }
        if (!FindQueueObjectRange(j, 0, itemStart, itemEnd)) {
            itemStart = 0;
            itemEnd = std::string::npos;
        }
        liveIndex = 0;
        offsetSec = 0.0;
    }

    std::string audioUrl = ExtractJsonString(j, "audioUrl", itemStart, itemEnd);
    if (audioUrl.empty()) {
        LogWarn("cords.fm /api/live JSON contained no audioUrl for queue[" + std::to_string(liveIndex) + "].");
        return false;
    }

    outTrack.url = MakeAbsoluteUrl(apiUrl, audioUrl);
    outTrack.title = ExtractJsonString(j, "title", itemStart, itemEnd);
    outTrack.artist = ExtractJsonString(j, "artist", itemStart, itemEnd);
    outTrack.index = liveIndex;
    outTrack.offsetSec = offsetSec;
    LogInfo("cords.fm live [" + std::to_string(liveIndex) + " @" +
            std::to_string(static_cast<int>(offsetSec)) + "s]: " +
            (outTrack.artist.empty() ? "" : outTrack.artist + " - ") +
            (outTrack.title.empty() ? outTrack.url : outTrack.title));
    return true;
}

std::string ResolveStreamUrl(const std::string& inputUrl) {
    if (inputUrl.empty()) return {};
    if (HasAudioExtension(inputUrl)) {
        return inputUrl;
    }

    LogInfo("Resolving stream endpoint: " + inputUrl);
    HttpResponse res = HttpGet(inputUrl);
    if (!res.ok) {
        LogWarn("Could not fetch metadata from " + inputUrl + "; aborting redundant retry.");
        return {};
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
    return {};
}

} // namespace cordsfm
