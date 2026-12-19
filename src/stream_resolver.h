#pragma once

#include <string>

namespace cordsfm {

struct CordsLiveTrack {
    std::string url;
    std::string title;
    std::string artist;
    double offsetSec = 0.0;
    int index = 0;
    bool paused = false;
};

// Calls <origin>/api/live (for cordsfm.pages.dev or a local web-radio server).
// Reads live.index + live.offsetSec and picks queue[live.index] for true live sync.
bool FetchCordsFmLive(const std::string& baseUrl, CordsLiveTrack& outTrack);

// Generic stream resolver fallback (direct audio URL, .m3u/.pls, HTML/JSON).
std::string ResolveStreamUrl(const std::string& inputUrl);

} // namespace cordsfm
