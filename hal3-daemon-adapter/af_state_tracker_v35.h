#pragma once
#include <cstdint>
#include <mutex>

// The installed daemon posts the verified 72-byte 3A observation each frame.
// Re-publish an already observed AF state there; never infer focused/locked.
inline bool quark_af_result_tick_v51(uint32_t type,uint32_t size) {
    return type==3 || type==4 || (type==16 && size==72);
}

// Experimental state translation, never a replacement for the optical algorithm.
// AUTO lock requires START followed by a new legacy SCANNING notification.
class QuarkAfStateTrackerV35 {
public:
    struct Snapshot { bool valid; int mode; int state; uint32_t trigger_id; };
    bool reset(uint32_t session) {
        std::lock_guard<std::mutex> lock(mutex_);
        if(!configured_ || session_!=session)return false;
        configured_=false;native_=false;active_=false;scan_seen_=false;
        session_=0;trigger_id_=0;mode_=-1;state_=-1;return true;
    }
    void mode(uint32_t session, int mode) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!configured_ || session != session_ || mode != mode_) {
            configured_ = true; session_ = session; mode_ = mode;
            state_ = (mode == 0 || mode == 3) ? 0 : -1;
            active_ = false; scan_seen_ = false; native_ = false; trigger_id_ = 0;
        }
    }
    void trigger(uint32_t session, unsigned trigger, uint32_t id) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!configured_ || session != session_ || mode_ != 0) return;
        if (trigger == 1) {
            trigger_id_ = id; state_ = 3; active_ = true; scan_seen_ = false;
        } else if (trigger == 2) {
            trigger_id_ = id; state_ = 0; active_ = false; scan_seen_ = false;
        }
    }
    void native(uint32_t session) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (configured_ && session == session_) native_ = true;
    }
    void legacy(uint32_t session, unsigned state) {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!configured_ || session != session_ || state > 3 || native_) return;
        if (mode_ == 5 || mode_ == 6) {
            const int passive[4] = {1, 2, 6, 0};
            state_ = passive[state];
        } else if (mode_ == 0 && active_) {
            if (state == 0) { scan_seen_ = true; state_ = 3; }
            else if (scan_seen_ && (state == 1 || state == 2)) {
                state_ = state == 1 ? 4 : 5; active_ = false;
            } else if (state == 3) {
                state_ = 0; active_ = false; scan_seen_ = false;
            }
        }
    }
    Snapshot snapshot(uint32_t session) {
        std::lock_guard<std::mutex> lock(mutex_);
        return {configured_ && session == session_ && !native_ && state_ >= 0 &&
                (mode_ == 0 || mode_ == 3 || mode_ == 5 || mode_ == 6), mode_, state_, trigger_id_};
    }
private:
    std::mutex mutex_;
    bool configured_ = false, native_ = false, active_ = false, scan_seen_ = false;
    uint32_t session_ = 0, trigger_id_ = 0;
    int mode_ = -1, state_ = -1;
};
