// mods/mod_install.hpp answered by Rust (rust/crates/launcher/src/mods.rs), in place of mods/mod_install.cpp and
// mods/mod_zip.cpp.
#include "../../rust/include/lumen_mods.h"

#include "../mods/mod_install.hpp"
#include "bridge.hpp"

namespace fs = std::filesystem;

namespace mods {
namespace {

static_assert((int)Status::ok == 0 && (int)Status::unsafe == 4 && (int)Status::cancelled == 11);   // mods.rs Status

// The status of a number from Rust; a bug inside becomes `internal`, which refuses the archive.
Status status(int32_t n, Status internal, std::string *detail) {
    if (n >= 0 && n <= (int)Status::cancelled) return (Status)n;
    *detail = "internal error";
    return internal;
}

LumenText names(std::vector<std::string> *to) {
    return {[](void *ctx, const char *t, size_t n) {
        static_cast<std::vector<std::string> *>(ctx)->emplace_back(t, n);
    }, to};
}

}  // namespace

Plan probe(const fs::path &zip, const fs::path &mods_dir) {
    Plan plan;
    TextOut detail;
    const LumenModItems items = {[](void *ctx, const LumenModItem *i) {
        Item it;
        it.name.assign(i->name, i->name_len);
        it.root.assign(i->root, i->root_len);
        it.exists = i->exists, it.romfs = i->romfs, it.code = i->code, it.install = i->install;
        it.files = i->files, it.bytes = i->bytes;
        static_cast<std::vector<Item> *>(ctx)->push_back(std::move(it));
    }, &plan.items};
    const int32_t n = lumen_mod_probe(zip.c_str(), mods_dir.c_str(), items, names(&plan.blocked), &plan.bytes, detail);
    plan.detail = detail.str();
    plan.status = status(n, Status::unreadable, &plan.detail);
    return plan;
}

Result apply(const fs::path &zip, const fs::path &mods_dir, const Plan &choice, Progress *progress) {
    std::vector<LumenModItem> items;
    items.reserve(choice.items.size());
    for (const Item &i : choice.items)
        items.push_back({i.name.data(), i.name.size(), i.root.data(), i.root.size(), i.files, i.bytes, i.exists,
                         i.romfs, i.code, i.install});
    const LumenModStep step = {[](void *ctx, uint64_t written) -> int32_t {
        auto *p = static_cast<Progress *>(ctx);
        if (p) p->done += written;
        return !p || !p->cancel;
    }, progress};
    Result r;
    TextOut detail;
    const int32_t n = lumen_mod_apply(zip.c_str(), mods_dir.c_str(), items.data(), items.size(), step,
                                      names(&r.installed), detail);
    r.detail = detail.str();
    r.status = status(n, Status::write_failed, &r.detail);
    return r;
}

Result recover_interrupted(const fs::path &mods_dir) {
    Result r;
    TextOut detail;
    const int32_t n = lumen_mod_recover(mods_dir.c_str(), detail);
    r.detail = detail.str();
    r.status = status(n, Status::write_failed, &r.detail);
    return r;
}

}  // namespace mods
