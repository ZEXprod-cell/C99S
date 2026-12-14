@rem ============================================================================
@rem C99S Wallpaper Engine - FFMPEG-FREE build (c99s.exe + MinGW x86-64)
@rem ============================================================================
@rem Workflow:
@rem   1. c99s.exe transpiles wallpaper.C9S -> C  (--emit-c)
@rem   2. MinGW gcc compiles the generated C + wmf_reader.c + c99s_rt.c
@rem
@rem Media Foundation (wmf_reader.c) is the ONLY decoder. No ffmpeg / ffprobe
@rem dependency anywhere in source or in the produced .exe files.
@rem
@rem Production hardening included in wallpaper.C9S:
@rem   - DWM VSync frame pacing (DwmGetCompositionTimingInfo)
@rem   - Power management (SetThreadExecutionState, GetSystemPowerStatus battery saver)
@rem   - Fullscreen idle pause
@rem   - DXVA2 hardware decode via MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS in wmf_reader.c
@rem
@rem Requires: c99s.exe (run via Wine on Linux) and MinGW-w64 (x86_64-w64-mingw32-gcc)
@rem Outputs:  wallpaper.exe (GUI), wallpaper_console.exe (console), wallpaper_manager.exe (GUI)
@rem Total size: ~1.5 MB (well under 120 MB)
@rem ============================================================================

@echo off
setlocal

set C99S=..\c99s.exe
set GCC=x86_64-w64-mingw32-gcc
set RT=..\runtime\c99s_rt.c
rem -ldwmapi = DWM VSync pacing; -lpowrprof = power/battery-saver awareness
set LIBS=-lmfplat -lmfuuid -lmfreadwrite -lole32 -loleaut32 -luuid -luser32 -lgdi32 -ladvapi32 -lshell32 -lshlwapi -ldwmapi -lpowrprof -lwinmm

if not exist build mkdir build

echo [1/3] Transpiling wallpaper.C9S -^> C (c99s.exe) ...
%C99S% build wallpaper.C9S --emit-c > build\wallpaper_gen.c || goto error

echo [1b/3] Transpiling src\seam.C9S ...
%C99S% build src\seam.C9S --emit-c > build\seam_gen.c || goto error

echo [2/3] Building wallpaper.exe (GUI wallpaper, windowed) ...
%GCC% -std=c99 -O2 -m64 -Wall -I..\runtime build\wallpaper_gen.c %RT% wmf_reader.c tile_codec.c gfx_present.c build\seam_gen.c %LIBS% -lm -mwindows -o build\wallpaper.exe || goto error

echo [3/3] Building wallpaper_console.exe + wallpaper_manager.exe ...
%GCC% -std=c99 -O2 -m64 -Wall -I..\runtime build\wallpaper_gen.c %RT% wmf_reader.c tile_codec.c gfx_present.c build\seam_gen.c %LIBS% -lm -mconsole -o build\wallpaper_console.exe || goto error

echo [3b/3] Building thumbgen.exe (native C99S thumbnail generator, WMF only) ...
%C99S% build thumbgen.C9S --emit-c > build\thumbgen_gen.c || goto error
%GCC% -std=c99 -O2 -m64 -Wall -I..\runtime build\thumbgen_gen.c %RT% wmf_reader.c %LIBS% -mwindows -o build\thumbgen.exe || goto error

echo [3c/3] Building bake.exe (video baker: decode once, play as tile deltas) ...
%C99S% build bake.C9S --emit-c > build\bake_gen.c || goto error
%GCC% -std=c99 -O2 -m64 -Wall -I..\runtime build\bake_gen.c %RT% wmf_reader.c tile_codec.c %LIBS% -mconsole -o build\bake.exe || goto error


if exist gui\main.c (
    %GCC% -std=c99 -O2 -m64 -Wall gui\main.c -lgdi32 -luser32 -lshell32 -lole32 -luuid -ladvapi32 -lshlwapi -lm -lcomdlg32 -ldwmapi -lversion -mwindows -o build\wallpaper_manager.exe || goto error
) else (
    echo Note: gui\main.c not found, keeping existing wallpaper_manager.exe
)

echo.
echo Deploying updated binaries next to wallpaper_manager.exe ...
for %%E in (wallpaper.exe wallpaper_console.exe thumbgen.exe bake.exe) do (
    if exist build\%%E copy /Y build\%%E %%E >nul
)
if exist build\wallpaper_manager.exe copy /Y build\wallpaper_manager.exe wallpaper_manager.exe >nul

echo.
echo Build complete. Outputs in build\ and wallpaper\:
dir build\*.exe
echo.
echo Verify no ffmpeg residue:
for %%E in (wallpaper.exe wallpaper_console.exe wallpaper_manager.exe thumbgen.exe bake.exe) do (
    if exist %%E (
        strings %%E | findstr /i "ffmpeg ffprobe" >nul 2>&1
        if errorlevel 1 (echo clean: %%E no ffmpeg/ffprobe) else echo "WARNING: ffmpeg found in %%E!"
    )
)
goto done

:error
echo.
echo BUILD FAILED. Ensure c99s.exe and MinGW-w64 are available.
goto done

:done
endlocal
