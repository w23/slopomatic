#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "app/event_sink.hpp"

namespace slop {

// What the overlay draws. Deliberately free of ImGui so it can be unit tested:
// it turns the agent's event stream into a list of lines plus a status, and
// nothing else.
//
// Lives on the render thread, fed by Session::pump.
struct TranscriptEntry {
    enum class Kind { User, Assistant, Reasoning, Tool, Notice, Error };

    Kind kind = Kind::User;
    std::string name;  // tool name, for Kind::Tool
    std::string text;  // the one-line summary: "ok" / "failed" for tools

    // The call as it was made and the result it got, in full. Kept always,
    // shown only in the verbose view -- the point of a transcript is that
    // nothing is thrown away. Two fields rather than one block of text because
    // an `edit`'s arguments are drawn as a diff while its result is plain.
    std::string arguments;
    std::string result;

    bool ok = true;
    bool streaming = false;  // a line still being appended to
};

// A tool call the model is typing right now: it exists between the first
// fragment of its arguments and the finished call being dispatched, and it is
// deliberately kept out of `entries` -- a response can still be thrown away,
// and the log is for what happened, not for what was nearly asked for.
//
// `arguments` is the raw JSON as it arrives, escapes and all: it is not valid
// JSON until the call ends, and prettifying half a document is a bigger job
// than it looks.
struct PendingCall {
    int index = 0;
    std::string name;
    std::string arguments;
};

class Transcript : public AgentEventSink {
public:
    // ---- render thread ----
    void render(const AgentEvent& event) override;

    void add_user(std::string text);
    void add_error(std::string text);

    const std::vector<TranscriptEntry>& entries() const { return entries_; }

    // Calls still being streamed, in the order they were first seen. Empty
    // whenever the model is not composing a call.
    const std::vector<PendingCall>& pending() const { return pending_; }

    // True between submitting a prompt and the turn ending. Sending is
    // disabled while it holds.
    bool busy() const { return busy_; }
    void mark_busy() { busy_ = true; }

    // A short "what is it doing right now" line, empty when idle.
    const std::string& status() const { return status_; }

    // Bumped whenever anything changes, so the view knows to scroll.
    uint64_t revision() const { return revision_; }

private:
    TranscriptEntry& open_line(TranscriptEntry::Kind kind);
    void close_lines();
    void touch() { ++revision_; }

    std::vector<TranscriptEntry> entries_;
    std::vector<PendingCall> pending_;
    std::string status_;
    bool busy_ = false;
    uint64_t revision_ = 0;
};

}  // namespace slop
