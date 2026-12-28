# -*- coding: utf-8 -*-
"""Автозагрузка декомпрессора ooz для патчера русского перевода (Z-A).

Что делает:
  * спрашивает согласие игрока (без согласия ничего не качает);
  * качает ТОЛЬКО с официального PyPI (files.pythonhosted.org), версия закреплена;
  * проверяет SHA-256 колеса и извлечённого ooz.pyd; при несовпадении — отказ;
  * кладёт ooz.pyd в отдельную папку рядом с патчером, вместе с файлом
    уведомления о лицензии GPLv3 и ссылкой на исходники;
  * умеет работать вручную: игрок укажет путь к уже скачанному файлу;
  * если нужный файл уже есть и его хеш совпадает — ничего не качает.

Лицензия: ooz/pyooz — GPLv3+. Этот модуль не содержит кода ooz и не
распространяет его: он скачивает готовый файл у игрока и кладёт его в
отдельную папку. Только стандартная библиотека Python 3.
"""
from __future__ import annotations

import hashlib
import os
import shutil
import tempfile
import zipfile
from dataclasses import dataclass
from typing import Callable, Optional
from urllib.parse import urlsplit
from urllib.request import urlopen

# ---- Закреплённая версия. Менять только вместе с хешами. ----------------------
PYOOZ_VERSION = "0.0.8"
PYOOZ_LICENSE = "GNU General Public License v3 or later (GPLv3+)"
WHEEL_NAME = "pyooz-0.0.8-cp38-abi3-win_amd64.whl"
WHEEL_URL = (
    "https://files.pythonhosted.org/packages/cf/5d/"
    "767b4cea8a864c558dad4df0ce3282abbc4d462dac415014bccd10605527/"
    "pyooz-0.0.8-cp38-abi3-win_amd64.whl"
)
WHEEL_SHA256 = "9c0f22b8bec3277f807215a6256bdc6b77375e4d01067dfb580422c35b1d2d65"
WHEEL_SIZE = 39468
# Файл, который нужен патчеру, внутри колеса, и его хеш (проверено 2026-11-27).
PYD_IN_WHEEL = "ooz.pyd"
PYD_SHA256 = "8326e2879c6e9d468be4e2e7a789533675f355ba15043c7adee693d0aa34e478"
PYD_SIZE = 75776
# Исходники (sdist с PyPI) — нужны по GPL.
SOURCE_SDIST_URL = (
    "https://files.pythonhosted.org/packages/97/95/025dc21dbfe92855d6ab7b3c960159a682f647f71ac748714f0512695af6/"
    "pyooz-0.0.8.tar.gz"
)
SOURCE_SDIST_SHA256 = "98916331773493764483bc6448c9c6166bf2440939abe77cd140509038cc3adf"
SOURCE_PAGE = "https://pypi.org/project/pyooz/0.0.8/"
OOZ_UPSTREAM = "https://github.com/powzix/ooz"  # исходники декомпрессора ooz
GPL_TEXT_URL = "https://www.gnu.org/licenses/gpl-3.0.txt"

ALLOWED_HOSTS = {"files.pythonhosted.org"}
DOWNLOAD_TIMEOUT = 60
MAX_WHEEL_BYTES = 1024 * 1024  # колесо ~40 КБ; запас на случай ошибки

SUBDIR_NAME = "ooz"  # папка рядом с патчером: <патчер>/ooz/


class OozFetchError(Exception):
    """Понятная ошибка для игрока (текст на русском)."""


@dataclass
class OozResult:
    path: str          # полный путь к ooz.pyd
    source: str        # "already_present" | "downloaded" | "manual"


# ---- Утилиты -----------------------------------------------------------------
def sha256_file(path: str) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 16), b""):
            h.update(chunk)
    return h.hexdigest()


def _check_url(url: str) -> None:
    parts = urlsplit(url)
    if parts.scheme != "https" or parts.hostname not in ALLOWED_HOSTS:
        raise OozFetchError("Адрес загрузки не разрешён. Работаем только с официальным PyPI.")


def _notice_text() -> str:
    return (
        "ooz / pyooz — декомпрессор Oodle/Kraken с открытым исходным кодом.\n"
        f"Версия: pyooz {PYOOZ_VERSION}\n"
        f"Лицензия: {PYOOZ_LICENSE}\n"
        f"Текст лицензии: {GPL_TEXT_URL}\n"
        f"Страница пакета и исходники (sdist): {SOURCE_PAGE}\n"
        f"Исходники декомпрессора ooz: {OOZ_UPSTREAM}\n"
        f"SHA-256 колеса: {WHEEL_SHA256}\n"
        f"SHA-256 ooz.pyd: {PYD_SHA256}\n\n"
        "Этот файл ooz.pyd не входит в состав патчера: он загружен игроком\n"
        "с официального PyPI и лежит в отдельной папке. Патчер лицензией GPL\n"
        "на собственный код не распространяется.\n\n"
        "In English: ooz.pyd (pyooz " + PYOOZ_VERSION + ", " + PYOOZ_LICENSE + ") is not part of Lumen Recast or of\n"
        "the patcher. It was downloaded on your computer from the official PyPI, with your consent, and lies in a\n"
        "folder of its own. The licence text and the source code are at the addresses above.\n"
    )


def _write_notice(dest_dir: str) -> None:
    with open(os.path.join(dest_dir, "ООЗ-ЛИЦЕНЗИЯ.txt"), "w", encoding="utf-8") as f:
        f.write(_notice_text())


def _extract_pyd(wheel_path: str, dest_dir: str) -> str:
    """Достаёт ooz.pyd из колеса и проверяет его хеш. Возвращает путь к файлу."""
    try:
        with zipfile.ZipFile(wheel_path) as z:
            data = z.read(PYD_IN_WHEEL)
    except (zipfile.BadZipFile, KeyError, OSError) as e:
        raise OozFetchError(f"Не удалось открыть архив ooz: {e}") from e
    if len(data) != PYD_SIZE or hashlib.sha256(data).hexdigest() != PYD_SHA256:
        raise OozFetchError("Файл ooz.pyd внутри архива не совпадает с эталоном. Установка отменена.")
    os.makedirs(dest_dir, exist_ok=True)
    out = os.path.join(dest_dir, PYD_IN_WHEEL)
    tmp = out + ".part"
    with open(tmp, "wb") as f:
        f.write(data)
    os.replace(tmp, out)
    _write_notice(dest_dir)
    return out


def _download(url: str, dest: str, opener: Callable = urlopen) -> None:
    _check_url(url)
    try:
        with opener(url, timeout=DOWNLOAD_TIMEOUT) as r, open(dest, "wb") as f:
            total = 0
            while True:
                chunk = r.read(1 << 16)
                if not chunk:
                    break
                total += len(chunk)
                if total > MAX_WHEEL_BYTES:
                    raise OozFetchError("Файл слишком большой — это не похоже на ooz. Загрузка остановлена.")
                f.write(chunk)
    except OozFetchError:
        raise
    except OSError as e:
        raise OozFetchError(
            "Не удалось скачать ooz. Проверьте интернет или выберите ручной вариант "
            f"(уже скачанный файл). Подробности: {e}"
        ) from e


# ---- Основная функция -----------------------------------------------------------
def ooz_present(dest_dir: str) -> Optional[str]:
    """Есть ли уже ooz.pyd нужной версии. Возвращает путь или None."""
    p = os.path.join(dest_dir, SUBDIR_NAME, PYD_IN_WHEEL)
    if os.path.isfile(p) and sha256_file(p) == PYD_SHA256:
        return p
    return None


def ensure_ooz(
    patcher_dir: str,
    ask_consent: Callable[[str], bool],
    manual_path: Optional[str] = None,
    opener: Callable = urlopen,
    log: Callable[[str], None] = print,
) -> OozResult:
    """Готовит ooz.pyd рядом с патчером.

    ask_consent(текст) -> True/False: показывает вопрос игроку (да/нет).
    manual_path: путь к уже скачанному колесу или к ooz.pyd (проверяется по хешу).
    """
    dest_dir = os.path.join(patcher_dir, SUBDIR_NAME)

    # 1. Уже есть и совпадает по хешу — ничего не качаем.
    present = ooz_present(patcher_dir)
    if present:
        log("ooz уже установлен, загрузка не нужна.")
        return OozResult(present, "already_present")

    # 2. Ручной вариант: файл, который игрок скачал сам.
    if manual_path:
        if not os.path.isfile(manual_path):
            raise OozFetchError(f"Файл не найден: {manual_path}")
        os.makedirs(dest_dir, exist_ok=True)
        if manual_path.lower().endswith(".whl"):
            if sha256_file(manual_path) != WHEEL_SHA256:
                raise OozFetchError("Контрольная сумма архива не совпадает. Скачайте архив заново.")
            out = _extract_pyd(manual_path, dest_dir)
        else:
            if sha256_file(manual_path) != PYD_SHA256:
                raise OozFetchError("Контрольная сумма ooz.pyd не совпадает. Используйте файл из архива версии 0.0.8.")
            out = os.path.join(dest_dir, PYD_IN_WHEEL)
            shutil.copyfile(manual_path, out)
            _write_notice(dest_dir)
        log("ooz установлен из указанного файла.")
        return OozResult(out, "manual")

    # 3. Загрузка — только с согласия игрока.
    if not ask_consent(_consent_question()):
        raise OozFetchError(
            "Без ooz патчер не сможет прочитать файлы игры. Можно указать уже скачанный файл вручную."
        )
    tmpdir = tempfile.mkdtemp(prefix="ooz-")
    try:
        wheel = os.path.join(tmpdir, WHEEL_NAME)
        log("Скачиваю ooz с официального PyPI...")
        _download(WHEEL_URL, wheel, opener)
        if sha256_file(wheel) != WHEEL_SHA256:
            raise OozFetchError("Контрольная сумма скачанного архива не совпадает. Установка отменена.")
        out = _extract_pyd(wheel, dest_dir)
    finally:
        shutil.rmtree(tmpdir, ignore_errors=True)
    log("ooz установлен.")
    return OozResult(out, "downloaded")


def _consent_question() -> str:
    return (
        "Для чтения файлов игры нужен распаковщик ooz (лицензия GPLv3).\n"
        f"Он будет скачан с официального PyPI (pyooz {PYOOZ_VERSION}, "
        f"около {WHEEL_SIZE // 1024} КБ), проверена контрольная сумма, "
        "и положен в папку ooz рядом с патчером. Рядом появится файл со ссылками\n"
        "на текст лицензии и исходники.\n"
        "Разрешить загрузку? (да / нет)"
    )


def console_consent(question: str) -> bool:
    print(question)
    return input("> ").strip().lower() in {"да", "d", "y", "yes"}
