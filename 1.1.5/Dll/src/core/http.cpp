// HTTPS GET helper (see http.h).
#include "http.h"
#include <windows.h>
#include <winhttp.h>

namespace Http
{
    bool Get(const std::wstring& host, const std::wstring& path, const std::wstring& headers, Response& out, size_t maxBytes,
             const std::atomic<bool>* cancel)
    {
        bool ok = false;
        HINTERNET session = WinHttpOpen(L"Clawz", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        if (!session) session = WinHttpOpen(L"Clawz", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
        HINTERNET connect = session ? WinHttpConnect(session, host.c_str(), INTERNET_DEFAULT_HTTPS_PORT, 0) : nullptr;
        HINTERNET request = connect ? WinHttpOpenRequest(connect, L"GET", path.c_str(), nullptr, WINHTTP_NO_REFERER,
                                                         WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE)
                                    : nullptr;
        if (request)
        {
            WinHttpSetTimeouts(request, 8000, 8000, 10000, 30000);
            DWORD policy = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
            WinHttpSetOption(request, WINHTTP_OPTION_REDIRECT_POLICY, &policy, sizeof policy);
            if (WinHttpSendRequest(request, headers.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : headers.c_str(), static_cast<DWORD>(-1L),
                                   WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
                WinHttpReceiveResponse(request, nullptr))
            {
                DWORD size = sizeof out.status;
                WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                                    &out.status, &size, WINHTTP_NO_HEADER_INDEX);
                wchar_t location[2048];
                size = sizeof location;
                if (WinHttpQueryHeaders(request, WINHTTP_QUERY_LOCATION, WINHTTP_HEADER_NAME_BY_INDEX, location, &size, WINHTTP_NO_HEADER_INDEX))
                    out.location = location;
                ok = true;
                for (DWORD avail = 0; WinHttpQueryDataAvailable(request, &avail) && avail;)
                {
                    const size_t at = out.body.size();
                    out.body.resize(at + avail);
                    DWORD read = 0;
                    if (!WinHttpReadData(request, out.body.data() + at, avail, &read)) { ok = false; break; }
                    out.body.resize(at + read);
                    if (out.body.size() > maxBytes || (cancel && *cancel)) { ok = false; break; }
                }
            }
        }
        if (!ok && !out.error) out.error = GetLastError();
        if (request) WinHttpCloseHandle(request);
        if (connect) WinHttpCloseHandle(connect);
        if (session) WinHttpCloseHandle(session);
        return ok;
    }
}
