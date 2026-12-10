// SPDX-License-Identifier: Apache-2.0
#pragma once

#include "LocProtocol.h"

namespace v500::gnss {

// One instance per successful AP START. Legacy LOC may omit the session ID
// even for a client-initiated fix, and a network-initiated START can omit it too.
class SessionStart {
  public:
    SessionStart(uint8_t session, std::optional<int64_t> requestedAt)
        : session_(session), requestedAt_(requestedAt) {}

    bool observe(const Event& event, bool hasValidFix) {
        if (reported_) return false;
        if (const auto* state = std::get_if<SessionState>(&event.indication)) {
            if (state->state == kSessionStarted) {
                if (state->sessionId == session_) return report();
                if (!state->sessionId && requestedAt_ && event.elapsedRealtimeNs &&
                    *event.elapsedRealtimeNs >= *requestedAt_) {
                    candidateAt_ = event.elapsedRealtimeNs;
                }
            } else if (state->state == kSessionFinished &&
                       (!state->sessionId || state->sessionId == session_)) {
                candidateAt_.reset();
            }
        } else if (const auto* engine = std::get_if<EngineState>(&event.indication)) {
            if (engine->state == kEngineOff) candidateAt_.reset();
        } else if (const auto* position = std::get_if<Position>(&event.indication)) {
            if (candidateAt_ && event.elapsedRealtimeNs && *event.elapsedRealtimeNs >= *candidateAt_ &&
                position->sessionId == session_ &&
                (position->sessionStatus == kPositionInProgress || hasValidFix)) return report();
        }
        return false;
    }

  private:
    bool report() {
        reported_ = true;
        return true;
    }

    const uint8_t session_;
    const std::optional<int64_t> requestedAt_;
    std::optional<int64_t> candidateAt_;
    bool reported_ = false;
};

}  // namespace v500::gnss
