#pragma once
#include <atomic>
#include <string>

// Minimal HTTPS GET (WinHTTP; works from the game's AppContainer). Blocking: worker threads only.
// Redirects are never followed (callers decide where a redirect may go).
namespace Http
{
    struct Response
    {
        unsigned long status = 0;
        std::string body;
        std::wstring location; // redirect target, if any
        unsigned long error = 0; // WinHTTP error (GetLastError) when the request failed
    };

    // false = no connection or the body exceeded maxBytes.
    // `cancel` (optional) aborts a running download as soon as it turns true.
    bool Get(const std::wstring& host, const std::wstring& path, const std::wstring& headers, Response& out,
             size_t maxBytes = 64u << 20, const std::atomic<bool>* cancel = nullptr);
}
