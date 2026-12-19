#pragma once

#include <string>

namespace cordsfm {

void LogInit(const std::wstring& modDir);
void LogShutdown();
void LogInfo(const std::string& msg);
void LogWarn(const std::string& msg);
void LogError(const std::string& msg);

} // namespace cordsfm
