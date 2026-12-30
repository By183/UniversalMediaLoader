<div align="center">

**[Русский](README.ru.md)** · **[English](README.md)**

---

# Universal Media Loader

Быстрое нативное десктоп-приложение для Windows для скачивания видео, аудио и превью с YouTube, Twitch, TikTok и других сайтов, поддерживаемых yt-dlp.

</div>

**Universal Media Loader** — нативный загрузчик медиа на C++17 / Qt 6, работающий поверх **yt-dlp**, **FFmpeg / FFprobe** и **QuickJS-NG**. Поставляется в виде портативного ZIP-архива для Windows x64 — установка не требуется.

## Системные требования

- **Windows 10 (версия 1809 или новее) или Windows 11 — 64-бит (x64)**

## Скачивание и состав архива

Скачайте **UniversalMediaLoader-v2.0.2-win64.zip**, распакуйте архив **целиком** в любую папку и запустите **UniversalMediaLoader.exe**:

[**Скачать UniversalMediaLoader-v2.0.2-win64.zip**](https://github.com/By183/UniversalMediaLoader/releases/latest/download/UniversalMediaLoader-v2.0.2-win64.zip)

Состав распакованной портативной папки:
- `UniversalMediaLoader.exe` — основное GUI-приложение (MIT)
- `yt-dlp.exe` — движок загрузки yt-dlp (обновляется из приложения напрямую с GitHub Releases)
- `tools/ffmpeg.exe` и `tools/ffprobe.exe` — инструменты FFmpeg/FFprobe для склейки потоков, конвертации в MP3, обрезки и проверки результата
- `tools/qjs.exe` — встроенный JS-рантайм QuickJS-NG для извлечения с YouTube без установки Node.js или Deno
- Библиотеки Qt 6.8.3, `platforms/`, `imageformats/` (включая плагины JPEG и WebP), `styles/`, `tls/`, `translations/` и DLL рантайма VC++ x64
- `licenses/` — дословные тексты лицензий и уведомления сторонних компонентов (`THIRD-PARTY-NOTICES.txt`)

> **Обновление с v2.0.1:** FFmpeg/FFprobe больше не вшиваются внутрь `UniversalMediaLoader.exe` и не распаковываются в `%APPDATA%\UniversalMediaLoader\bin`. Сохраняйте папку `tools/` рядом с `UniversalMediaLoader.exe`; старую папку `%APPDATA%\UniversalMediaLoader\bin` от v2.0.1 можно безопасно удалить.

## Возможности

- **Ограничение качества с поддержкой вертикального видео:** Макс / 1080p / 720p / 480p / 360p (по умолчанию 1080p, выбор сохраняется; ограничение применяется к короткой стороне, поэтому вертикальное видео 1080×1920 попадает в 1080p, а горизонтальное не превышает выбранный лимит)
- **Сохранность файлов пользователя и изоляция staging:** Каждая задача работает в скрытой подпапке staging (`.uml_<hash>`) внутри папки сохранения. Готовые файлы переносятся без перезаписи существующих (` (1)`, ` (2)`, ...). При отмене удаляется только папка staging текущей задачи, уже скачанные элементы плейлиста сохраняются; при ошибке staging сохраняется для докачки при повторе
- **Аудио (MP3) и превью:** Извлечение аудио в MP3 со встроенной обложкой и отдельное скачивание обложки/превью
- **Обрезка по времени:** Поддерживаются минуты (`5`, `1.5`, `1,5`), `ММ:СС` (включая значения `>= 60` минут, например `90:00`) и `ЧЧ:ММ:СС`, с асинхронной проверкой `ffprobe` и 2-шаговым fallback для прямых MP4 без HTTP Range
- **Пауза / продолжение всего дерева процессов и неблокирующая отмена:** Приостановка и возобновление всей группы процессов (`yt-dlp` + `ffmpeg`) через Win32 Job Objects; отмена не замораживает интерфейс
- **Обновление движка из приложения:** Проверяет официальный `SHA2-256SUMS` до замены `yt-dlp.exe`, пропускает загрузку при совпадении локального SHA-256, проверяет `--version` асинхронно и автоматически восстанавливает `yt-dlp.exe` из `.bak` после сбоя
- **Плейлисты, полная поддержка кириллицы/Unicode, пользовательские имена файлов и тёмная/светлая темы**

## Сборка из исходников (Windows x64)

### Требования

- Visual Studio 2022 (тулчейн MSVC x64, C++17)
- [CMake](https://cmake.org/) 3.16+
- [Qt 6.8.3](https://www.qt.io/download-qt-installer) (`win64_msvc2022_64`, включая модуль **`qtimageformats`** для `qjpeg.dll` и `qwebp.dll`)
- Инструменты для запуска собранного приложения: `yt-dlp.exe` рядом с `UniversalMediaLoader.exe`, а также `ffmpeg.exe`, `ffprobe.exe` и `qjs.exe` в папке `tools/` рядом с `UniversalMediaLoader.exe` (либо `ffmpeg.exe`/`ffprobe.exe` в `ffmpeg/` или `PATH`)

### Конфигурация и сборка

По умолчанию используется `UML_EMBED_FFMPEG=OFF` (FFmpeg/FFprobe загружаются из `tools/`, а не вшиваются в `.exe`):

```powershell
cmake -S . -B build -DCMAKE_PREFIX_PATH=C:/Qt/6.8.3/msvc2022_64 -DBUILD_TESTS=ON -DBUILD_NETWORK_TESTS=OFF -DUML_EMBED_FFMPEG=OFF
cmake --build build --config Release --parallel
```

## Запуск тестов

Запуск детерминированного офлайн-набора тестов (с изоляцией конфига и инструментов во временных папках):

```powershell
$env:UML_CONFIG_PATH = "$env:TEMP\uml_test_config.json"
$env:UML_TOOLS_DIR   = "$env:TEMP\uml_test_tools"
ctest --test-dir build -C Release --output-on-failure
```

## Сборка релиза

Чтобы собрать проверенную портативную папку и ZIP-архив (`UniversalMediaLoader-v2.0.2-win64.zip`):

1. Поместите запиненные `ffmpeg.exe` и `ffprobe.exe` (`7.1-essentials_build-www.gyan.dev`) в папку `ffmpeg/` (или передайте `-FfmpegDir`).
2. Запустите скрипт упаковки (проверяет SHA-256 для FFmpeg, FFprobe, `yt-dlp.exe` и `qjs.exe`, прогоняет CTest, проверяет плагины/раскладку с чистым `PATH` и зависимости PE):

```powershell
powershell -ExecutionPolicy Bypass -File scripts/package_release.ps1 -QtDir C:\Qt\6.8.3\msvc2022_64 -OutputDir out\release
```

3. Перед публикацией релиза выполните все пункты из [RELEASE_CHECKLIST.md](RELEASE_CHECKLIST.md) (прикрепление Corresponding Source по GPLv3/LGPLv3 и уведомлений сторонних библиотек).

## Лицензии и благодарности

Universal Media Loader распространяется под лицензией [MIT](LICENSE). Список сторонних компонентов (`yt-dlp`, `FFmpeg`, `Qt 6`, `QuickJS-NG`) и их лицензии находятся в [licenses/THIRD-PARTY-NOTICES.txt](licenses/THIRD-PARTY-NOTICES.txt).
