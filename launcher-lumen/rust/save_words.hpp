// Turns the phrases of the Rust save code (rust/crates/launcher/src/saves) into text for the player.
#pragma once
#include <string>

#include "../../rust/include/lumen_saves.h"
#include "bridge.hpp"

// The player's words for one phrase (save_fs_rs.cpp).
std::string save_words(int32_t phrase, const std::string &about, int32_t error);

// Collects a message. `said` is what a C++ function called back during the same call had to say: the Rust code only
// marks the place for it.
class SayOut {
public:
    explicit SayOut(const std::string *said = nullptr) : said_(said) {}
    operator LumenSay() {
        return {[](void *ctx, int32_t phrase, const char *about, size_t n, int32_t error) noexcept {
                    SayOut *o = static_cast<SayOut *>(ctx);
                    if (phrase != 1) o->text_ += save_words(phrase, std::string(about, n), error);
                    else if (o->said_) o->text_ += *o->said_;
                },
                this};
    }
    const std::string &str() const { return text_; }

    // For the headers' "bool, and *err on failure".
    bool answer(int32_t ok, std::string *err) const {
        if (!ok && err) *err = text_;
        return ok != 0;
    }

private:
    const std::string *said_;
    std::string text_;
};
