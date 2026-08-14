#include "agent/http.hpp"

#include <curl/curl.h>

#include <string_view>

namespace slop {
namespace {

// Streaming state for one request. Server-sent events are line oriented: any
// number of `data:` lines accumulate into one event, terminated by a blank line.
struct SseSink {
    const SseCallback* on_event = nullptr;
    HttpResponse* response = nullptr;
    CURL* curl = nullptr;
    std::string pending_line;   // partial line across write callbacks
    std::string pending_event;  // accumulated data lines of the current event

    void flush_event() {
        if (pending_event.empty()) return;
        ++response->sse_events;
        (*on_event)(pending_event);
        pending_event.clear();
    }

    void take_line(std::string_view line) {
        if (!line.empty() && line.back() == '\r') line.remove_suffix(1);

        if (line.empty()) {  // blank line: dispatch
            flush_event();
            return;
        }
        if (line.starts_with(':')) return;  // comment / keepalive

        if (line.starts_with("data:")) {
            auto value = line.substr(5);
            if (value.starts_with(' ')) value.remove_prefix(1);
            if (!pending_event.empty()) pending_event += '\n';
            pending_event += value;
        }
        // Other SSE fields (event:, id:, retry:) are not used by this protocol.
    }

    void feed(std::string_view chunk) {
        pending_line += chunk;
        size_t at = 0;
        for (;;) {
            const auto newline = pending_line.find('\n', at);
            if (newline == std::string::npos) break;
            take_line(std::string_view(pending_line).substr(at, newline - at));
            at = newline + 1;
        }
        pending_line.erase(0, at);
    }

    void finish() {
        if (!pending_line.empty()) {
            take_line(pending_line);
            pending_line.clear();
        }
        flush_event();
    }
};

size_t write_callback(char* data, size_t size, size_t count, void* user) {
    const size_t total = size * count;
    auto* sink = static_cast<SseSink*>(user);
    sink->response->body.append(data, total);

    // The status is already known by the time any body arrives, so ask for it
    // now: an error response is a JSON document, not an event stream, and must
    // not be fed to the SSE parser.
    long status = 0;
    curl_easy_getinfo(sink->curl, CURLINFO_RESPONSE_CODE, &status);
    if (status < 400) sink->feed(std::string_view(data, total));
    return total;
}

// Called by libcurl at least once a second for the life of the transfer, which
// makes it the only place that can interrupt a response that is still flowing.
// Any non-zero return aborts with CURLE_ABORTED_BY_CALLBACK.
int progress_callback(void* user, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
    const auto* cancel = static_cast<const CancelToken*>(user);
    return (cancel != nullptr && cancel->cancelled()) ? 1 : 0;
}

}  // namespace

CurlTransport::CurlTransport(const CancelToken* cancel) : cancel_(cancel) {
    curl_global_init(CURL_GLOBAL_DEFAULT);
    curl_ = curl_easy_init();
}

CurlTransport::~CurlTransport() {
    if (curl_ != nullptr) curl_easy_cleanup(static_cast<CURL*>(curl_));
    curl_global_cleanup();
}

HttpResult CurlTransport::post_sse(const HttpRequest& request, const SseCallback& on_event) {
    auto* curl = static_cast<CURL*>(curl_);
    if (curl == nullptr) return std::unexpected(HttpError{0, "curl failed to initialise"});

    HttpResponse response;
    SseSink sink{&on_event, &response, curl, {}, {}};

    curl_slist* headers = nullptr;
    for (const auto& header : request.headers) headers = curl_slist_append(headers, header.c_str());

    curl_easy_reset(curl);
    curl_easy_setopt(curl, CURLOPT_URL, request.url.c_str());
    curl_easy_setopt(curl, CURLOPT_POST, 1L);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, request.body.c_str());
    curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, static_cast<long>(request.body.size()));
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_callback);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &sink);
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_ACCEPT_ENCODING, "");
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 10L);
    // No total timeout: a long generation is normal. What must not happen is a
    // silent stall, so give up after 10s without a single byte.
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 1L);
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, 10L);
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, progress_callback);
    curl_easy_setopt(curl, CURLOPT_XFERINFODATA, cancel_);

    const CURLcode code = curl_easy_perform(curl);
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &response.status);
    curl_slist_free_all(headers);

    if (code == CURLE_ABORTED_BY_CALLBACK)
        return std::unexpected(HttpError{0, "cancelled", true});
    if (code != CURLE_OK)
        return std::unexpected(HttpError{0, curl_easy_strerror(code), false});

    sink.finish();

    if (response.status >= 400) {
        std::string message = response.body.substr(0, 600);
        if (message.empty()) message = "no response body";
        return std::unexpected(HttpError{response.status, std::move(message), false});
    }
    return response;
}

}  // namespace slop
