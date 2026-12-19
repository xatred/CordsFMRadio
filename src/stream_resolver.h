#pragma once

#include <string>

namespace cordsfm {

// Resolves a user-configured StreamUrl (e.g. https://cordsfm.pages.dev/)
// into a directly playable audio stream or MP3 URL:
//   - Direct audio URL (audio/* content-type or .mp3/.aac/.ogg/.m3u8 extension)
//   - .m3u / .pls playlist
//   - JSON response with stream/url/src/audio fields
//   - HTML page with <audio src="..."> or <source src="..."> or direct audio URL
std::string ResolveStreamUrl(const std::string& inputUrl);

} // namespace cordsfm
