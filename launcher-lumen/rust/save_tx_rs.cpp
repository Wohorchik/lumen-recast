// slots/save_tx.hpp answered by Rust (rust/crates/launcher/src/saves/transaction.rs), in place of slots/save_tx.cpp.
#include "../slots/save_tx.hpp"

#include <cstdio>
#include <exception>

#include "../slots/slots.hpp"
#include "save_words.hpp"

namespace fs = std::filesystem;

int save_tx_crash_after = 0;

// slots.cpp makes and reads account.uid; said gets the reason when it could not make one.
static LumenAccount account_of(std::string *said) {
    return {[](void *said, const LumenPathChar *folder) noexcept -> int32_t {
                try {
                    return create_account_uid(folder, static_cast<std::string *>(said));
                } catch (const std::exception &e) {
                    *static_cast<std::string *>(said) = e.what();
                    return 0;
                }
            },
            [](void *, const LumenPathChar *folder, char out[40]) noexcept {
                std::snprintf(out, 40, "%s", save_dir_name(folder).c_str());
            },
            said};
}

bool save_tx_recover(const fs::path &profile, const fs::path &rescue_dir, std::string *note, std::string *err) {
    std::string said;
    SayOut done, why(&said);
    const int32_t ok = lumen_save_tx_recover(profile.c_str(), rescue_dir.c_str(), account_of(&said), done, why);
    if (note) *note = done.str();
    return why.answer(ok, err);
}

bool save_tx_install(const fs::path &profile, const fs::path &source, const fs::path &backup_dir,
                     const std::string &token, std::string *err) {
    std::string said;
    SayOut why(&said);
    return why.answer(lumen_save_tx_install(profile.c_str(), source.c_str(), backup_dir.c_str(), token.c_str(),
                                            save_tx_crash_after, account_of(&said), why), err);
}
