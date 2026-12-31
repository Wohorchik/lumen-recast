// slots/zip.hpp answered by Rust (rust/crates/launcher/src/zip.rs), in place of slots/zip.cpp. Only the player's words
// and the local time are left here.
#include "../slots/zip.hpp"

#include <ctime>

#include "../lang.hpp"
#include "bridge.hpp"

namespace fs = std::filesystem;

uint32_t crc32_of(const unsigned char *p, size_t n, uint32_t crc) { return lumen_crc32(p, n, crc); }

static std::string words(int32_t error, const std::string &about) {
    switch (error) {   // rust/crates/core/src/savezip.rs Error
    case 1: return tr("не удалось открыть ZIP", "could not open the ZIP");
    case 2: return tr("ZIP слишком большой", "the ZIP is too large");
    case 3: return tr("это не ZIP-файл", "this is not a ZIP file");
    case 4: return tr("архивы Zip64 не поддерживаются", "Zip64 archives are not supported");
    case 5: return tr("в ZIP слишком много файлов", "the ZIP has too many files");
    case 6: return tr("ZIP повреждён (каталог)", "the ZIP is damaged (directory)");
    case 7: return tr("ZIP повреждён (запись каталога)", "the ZIP is damaged (directory entry)");
    case 8: return tr("ссылки внутри ZIP не поддерживаются", "links inside a ZIP are not supported");
    case 9: return tr("ZIP повреждён (имена)", "the ZIP is damaged (names)");
    case 10: return tr("ZIP с паролем не поддерживается", "password-protected ZIPs are not supported");
    case 11: return tr("опасное имя файла в ZIP: ", "unsafe file name in the ZIP: ") + about;
    case 12: return tr("в ZIP дважды есть файл ", "the ZIP holds this file twice: ") + about;
    case 13: return tr("ZIP повреждён (заголовок файла)", "the ZIP is damaged (file header)");
    case 14: return tr("ZIP повреждён (данные)", "the ZIP is damaged (data)");
    case 15: return tr("ZIP распаковывается больше чем в 256 МиБ", "the ZIP unpacks to more than 256 MiB");
    case 16: return tr("ZIP повреждён (размер)", "the ZIP is damaged (size)");
    case 17: return tr("ZIP повреждён: ", "the ZIP is damaged: ") + about;
    case 18: return tr("неизвестный способ сжатия у файла ", "unknown compression method in file ") + about;
    case 19: return tr("не сошлась контрольная сумма в ZIP: ", "checksum mismatch in the ZIP: ") + about;
    case 20: return tr("не удалось записать ", "could not write ") + about;
    case 21: return tr("такой файл уже есть: ", "the file already exists: ") + about;
    case 22: return tr("слишком много файлов", "too many files");
    case 23: return tr("не удалось прочитать ", "could not read ") + about;
    case 24: return tr("архив получился бы слишком большим", "the archive would be too large");
    case 25: return tr("не удалось дописать ", "could not finish writing ") + about;
    default: return tr("ZIP: внутренняя ошибка", "ZIP: internal error");
    }
}

bool zip_extract(const fs::path &zip, const fs::path &dest, std::string *err) {
    TextOut about;
    const int32_t e = lumen_save_unzip(zip.c_str(), dest.c_str(), about);
    if (e && err) *err = words(e, about.str());
    return !e;
}

bool zip_write(const fs::path &zip, const std::vector<ZipItem> &items, std::string *err) {
    const std::time_t t = std::time(nullptr);
    std::tm now{};
#ifdef _WIN32
    localtime_s(&now, &t);
#else
    localtime_r(&t, &now);
#endif
    const int year = now.tm_year + 1900 - 1980;
    const auto time = (uint16_t)((now.tm_hour << 11) | (now.tm_min << 5) | (now.tm_sec / 2));
    const auto date = (uint16_t)(((year < 0 ? 0 : year) << 9) | ((now.tm_mon + 1) << 5) | now.tm_mday);
    std::vector<LumenPackItem> pack;
    pack.reserve(items.size());
    for (const ZipItem &i : items)
        pack.push_back({i.name.data(), i.name.size(), i.data.data(), i.data.size(), i.src.empty() ? nullptr : i.src.c_str()});
    TextOut about;
    const int32_t e = lumen_save_zip(zip.c_str(), pack.data(), pack.size(), time, date, about);
    if (e && err) *err = words(e, about.str());
    return !e;
}
