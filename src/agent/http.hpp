#pragma once

#include <expected>
#include <functional>
#include <string>
#include <vector>

#include "util/cancel.hpp"

namespace slop {

struct HttpRequest {
    std::string url;
    std::vector<std::string> headers;  // "Name: value"
    std::string body;
};

struct HttpResponse {
    long status = 0;
    std::string body;      // raw, for error reporting and the non-streaming fallback
    int sse_events = 0;    // 0 means the server ignored stream:true
};

struct HttpError {
    long status = 0;  // 0 means the request never got a response
    std::string message;
    bool cancelled = false;  // aborted by the CancelToken, not a real failure

    // Transport failures, 408, 429 and 5xx are worth another go; a 400 or 401
    // never is, and retrying one forever would hang headslop in CI with no
    // output at all.
    bool retryable() const {
        return status == 0 || status == 408 || status == 429 || status >= 500;
    }
};

using HttpResult = std::expected<HttpResponse, HttpError>;

// Receives each SSE `data:` payload with the prefix already stripped.
using SseCallback = std::function<void(std::string_view)>;

// Kept abstract so that phase-2.5 can drop in a record/replay transport and
// make the agent testable without a live endpoint.
struct HttpTransport {
    virtual ~HttpTransport() = default;
    virtual HttpResult post_sse(const HttpRequest& request, const SseCallback& on_event) = 0;
};

class CurlTransport : public HttpTransport {
public:
    // A non-null token aborts an in-flight transfer, which is the only way to
    // stop a streaming response: the stall timeout never fires while tokens are
    // still arriving, so without this a quit waits out the whole generation.
    explicit CurlTransport(const CancelToken* cancel = nullptr);
    ~CurlTransport() override;
    CurlTransport(const CurlTransport&) = delete;
    CurlTransport& operator=(const CurlTransport&) = delete;

    HttpResult post_sse(const HttpRequest& request, const SseCallback& on_event) override;

private:
    void* curl_ = nullptr;  // CURL*
    const CancelToken* cancel_ = nullptr;
};

}  // namespace slop
