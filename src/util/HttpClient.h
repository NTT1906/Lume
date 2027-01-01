#pragma once

#include <atomic>
#include <cstdint>
#include <expected>
#include <string>
#include <utility>
#include <vector>

namespace http {
    struct Response {
        unsigned status = 0;
        std::vector<std::uint8_t> body;
    };

    using Headers = std::vector<std::pair<std::wstring, std::wstring>>;

    struct RequestOptions {
        int resolveTimeoutMs = 10000;
        int connectTimeoutMs = 10000;
        int sendTimeoutMs = 15000;
        int receiveTimeoutMs = 15000;
        // Polled between WinHTTP stages and body-read chunks. A blocked WinHTTP call is
        // interrupted by the timeout values above, so keep them short for cancellable requests.
        std::atomic<bool> const* cancelFlag = nullptr;
    };

    // Returns transport errors separately from HTTP status codes.
    std::expected<Response, std::string> request(std::wstring const& method, std::wstring const& url,
                                                 std::vector<std::uint8_t> const& body = {},
                                                 Headers const& headers = {},
                                                 RequestOptions const& options = {});

    std::string errorMessage(char const* operation, unsigned long error);
}
