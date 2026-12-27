# C99S

**C99S** — компилятор языка C99S в C99 и живое оформление рабочего стола для
Windows, написанное на этом языке.

Компилятор транспилирует `.C9S` в C99 и собирает результат через GCC. Обои —
чистый Win32 без Electron, WebView, Python и внешних декодеров: процедурная
сцена рисуется программно, видео декодируется через **Media Foundation**, кадры
кэшируются в собственный тайловый формат `.c9v`.

## Clean-room

Проект разработан по принципу **clean-room**: код написан с нуля, без
копирования чужих исходников; используются только документированные Win32 /
Media Foundation API и открытые форматы. Рендеринг сцены — **только CPU** (GDI,
`StretchDIBits`), без GPU-фреймворков; GPU задействуется лишь для аппаратного
декодирования видео, если оно доступно.

## Что умеет

- Компилятор: лексер, парсер, typecheck, borrow checker, MIR и C-бэкенд;
  CLI `c99s build|run` и отдельный `c99s-check`.
- Встраивает окно в оболочку Explorer (`Progman` / `WorkerW`) — обои рисуются
  **за иконками рабочего стола**, клики проходят сквозь окно
  (`WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE`).
- Процедурная сцена (aurora, звёзды, луна) рендерится на CPU в буфер 1280×720
  и растягивается на весь экран; целевой темп — 30 fps.
- Видео: MP4 / MOV / M4V / AVI / WMV через Media Foundation (RGB32), с
  аппаратным декодированием DXVA2, если оно доступно.
- `bake.exe` один раз разбирает видео на тайлы 16×16 и пишет `cache\<hash>.c9v`.
  В рантайме движок читает только изменившиеся тайлы — без декодера, 4K-буферов
  и масштабирования на каждом кадре.
- Один экземпляр (mutex), защита от повторного запуска, лог `wallpaper.log`.
- Пауза рендера, когда рабочего стола не видно (полноэкранное приложение) или
  включён режим экономии энергии.
- `thumbgen.exe` генерирует обложки для библиотеки видео (640×360 BMP).
- `wallpaper_manager.exe` (`gui/main.c`) — нативный Win32 GUI-менеджер библиотеки
  обоев: превью, добавление и удаление роликов, запуск обоев и режимы масштабирования.
- `window_mode.flag` — запуск в обычном окне вместо встраивания в рабочий стол.

## Что в репозитории

| Путь | Содержимое |
|------|------------|
| `compiler/` | компилятор: лексер, парсер, typecheck, borrow checker, MIR и C-бэкенд |
| `tools/` | `c99s` (CLI) и `c99s-check` (проверка `.C9S`) |
| `build_compiler.ps1` | сборка `c99s.exe` и `build\c99s-check.exe` через GCC |
| `wallpaper/` | движок: `wallpaper.C9S`, `wmf_reader.c`, `tile_codec.c`, `gfx_present.c`, `telemetry.c`, `bake.C9S`, `thumbgen.C9S`, `src/seam.C9S`, `build_mingw.cmd` |
| `wallpaper/gui/` | `main.c` — исходник нативного GUI-менеджера `wallpaper_manager.exe` |
| `runtime/` | `c99s_rt.c` / `c99s_rt.h` — Win32-рантайм C99S (окно, ввод, BMP) |
| `stdlib/` | `types.c99s` — каталог сигнатур stdlib |

В репозитории только исходники: без бинарников, кэшей, личных путей и
рабочих заметок.

## Требования

- Windows 10/11 x64.
- **GCC / MinGW-w64** в `PATH`: `gcc` собирает компилятор,
  `x86_64-w64-mingw32-gcc` — обои.
- `strings` из MinGW — только для проверки собранных `.exe` на остатки ffmpeg.

## Сборка

### 1. Компилятор

```bat
powershell -ExecutionPolicy Bypass -File .\build_compiler.ps1
```

На выходе: `c99s.exe` в корне репозитория и `build\c99s-check.exe`.

```bat
c99s.exe build file.C9S --emit-c > file.c
c99s.exe build file.C9S -o file.exe
c99s.exe run file.C9S
build\c99s-check.exe [--strict] [--skip-borrow] [--emit-ir] file.C9S
```

`build` и `run` вызывают `gcc` и используют `runtime\c99s_rt.c`, поэтому
запускай их из корня репозитория.

### 2. Обои

```bat
cd wallpaper
build_mingw.cmd
```

Скрипт:

1. транспилирует `wallpaper.C9S`, `src\seam.C9S`, `thumbgen.C9S`, `bake.C9S`
   в C (`--emit-c`) в `build\`;
2. компилирует `wallpaper.exe` (GUI), `wallpaper_console.exe` (консоль),
   `thumbgen.exe`, `bake.exe`;
3. собирает `wallpaper_manager.exe` (GUI-менеджер библиотеки) из `gui\main.c`;
4. копирует готовые `.exe` в `wallpaper\`.

## Запуск

```bat
cd wallpaper
wallpaper.exe
```

Без видеофайла движок показывает процедурную сцену. Чтобы включить видео,
положи рядом с `wallpaper.exe` файл `video_input.mp4` (или `.mov`, `.m4v`,
`.avi`, `.wmv`) и перезапусти.

Управление:

- **Esc** — выход;
- **Space** — пауза/продолжить;
- **F12** — сохранить кадр в `wallpaper_frame.bmp`.

Файлы `video_input.*`, `*.flag`, `wallpaper.log` и `cache\` читаются рядом с
`.exe`, поэтому запускай движок из папки `wallpaper\`.

## Видео и кэш

Прямое воспроизведение через WMF тяжёлое для 4K: декодирование, масштабирование
и сравнение кадров делает CPU. `bake.exe` делает это один раз:

```bat
bake.exe                    :: запечь все видео из library\ и video_input.*
bake.exe "C:\video\clip.mp4" :: запечь один файл
bake.exe /m:2 /fps:30 /res:2560x1440 /f
```

- `/m:N` — режим сжатия 4..0 (по умолчанию 2, больше — меньше кэш);
- `/fps:N` — ограничение частоты кадров;
- `/res:WxH` — целевой размер;
- `/f` — перезапечь, даже если кэш уже есть.

Кэш лежит в `cache\<hash>.c9v`. Если кэша нет, движок играет файл live-декодером
и пишет об этом в `wallpaper.log`.

## Флаги и конфигурация

- `window_mode.flag` — создай пустой файл: не встраиваться в рабочий стол,
  а открыть обычное окно (удобно для отладки).
- `video_decoder.flag` — необязательный, содержит `wmf`; оставлен для
  совместимости, декодер всё равно только Media Foundation.
- `video_res.flag` — необязательная подсказка `ширина высота fps` для
  телеметрии, когда разрешение нельзя определить из файла.
- `thumb_flip.flag` — создай пустой файл, чтобы перевернуть обложки, если
  `thumbgen.exe` выдал их вверх ногами.

## Ограничения

- Только Windows (Win32, Media Foundation, DWM).
- Один основной монитор; multi-monitor spanning не реализован.
- WMF не открывает WebM/MKV/GIF — такие файлы нужно перекодировать в MP4
  (H.264). HEVC/H.265 требует установленного «HEVC Video Extensions».
- Готовые бинарники в этот репозиторий не входят — только исходники. Сборки
  публикуются в разделе [Releases](../../releases).

## Автор

Проект ведёт **ZEXprod-cell** — [github.com/ZEXprod-cell](https://github.com/ZEXprod-cell).

## Лицензия

MIT — см. [LICENSE](LICENSE).

Сторонних компонентов с чужой лицензией нет: используются Win32 / Media
Foundation API. FFmpeg не используется и не линкуется.
