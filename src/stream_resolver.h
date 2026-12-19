#pragma once

#include <string>

namespace cordsfm {

struct CordsLiveTrack {
    std::string url;
    std::string title;
    std::string artist;
    bool paused = false;
};

// Calls <origin>/api/live (for cordsfm.pages.dev or a local web-radio server).
// Returns true if a valid cords.fm /api/live JSON response was parsed.
bool FetchCordsFmLive(const std::string& baseUrl, CordsLiveTrack& outTrack);

// Generic stream resolver fallback (direct audio URL, .m3u/.pls, HTML/JSON).
std::string ResolveStreamUrl(const std::string& inputUrl);

} // namespace cordsfm
