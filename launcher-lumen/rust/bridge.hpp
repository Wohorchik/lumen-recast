// Helpers of the files that answer the launcher's headers with the Rust library (rust/include/lumen_launcher.h).
#pragma once
#include <string>

#include "../../rust/include/lumen_launcher.h"

// Collects the text a Rust function hands back.
class TextOut {
public:
    operator LumenText() { return {[](void *ctx, const char *t, size_t n) { static_cast<TextOut *>(ctx)->s_.append(t, n); }, this}; }
    const std::string &str() const { return s_; }

private:
    std::string s_;
};
