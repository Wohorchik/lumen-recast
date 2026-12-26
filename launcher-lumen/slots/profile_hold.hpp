// Holds a profile (runtime/profile_lock.h) while the launcher reads or changes its saves. Never kept while a game is
// started: the game takes the same lock for itself.
#pragma once
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#endif
#include <filesystem>

#include "../../runtime/profile_lock.h"

class ProfileHold {
public:
    ProfileHold() = default;
    explicit ProfileHold(const std::filesystem::path &profile) { take(profile); }
    ~ProfileHold() { drop(); }
    ProfileHold(const ProfileHold &) = delete;
    ProfileHold &operator=(const ProfileHold &) = delete;

    // False when a game (or another launcher) has the profile. A profile that cannot be locked at all counts as free.
    bool take(const std::filesystem::path &profile) {
        drop();
        state_ = profile_lock_take(profile.c_str(), &handle_);
        return state_ != PROFILE_LOCK_BUSY;
    }
    bool busy() const { return state_ == PROFILE_LOCK_BUSY; }
    void drop() {
        if (state_ == PROFILE_LOCK_HELD) profile_lock_drop(handle_);
        state_ = PROFILE_LOCK_NONE;
    }

private:
    int state_ = PROFILE_LOCK_NONE;
    intptr_t handle_ = 0;
};
