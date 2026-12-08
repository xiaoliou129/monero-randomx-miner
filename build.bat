@echo off
setlocal
set ROOT=%~dp0
if "%ROOT:~-1%"=="\" set ROOT=%ROOT:~0,-1%
set PATH=C:\msys64\ucrt64\bin;%PATH%

cmake -S "%ROOT%" -B "%ROOT%\build" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=C:/msys64/ucrt64/bin/gcc.exe -DCMAKE_CXX_COMPILER=C:/msys64/ucrt64/bin/g++.exe -DCMAKE_MAKE_PROGRAM=C:/msys64/ucrt64/bin/ninja.exe -DCMAKE_PREFIX_PATH=C:/msys64/ucrt64
if errorlevel 1 goto fail

cmake --build "%ROOT%\build" -j %NUMBER_OF_PROCESSORS%
if errorlevel 1 goto fail

copy /y "C:\msys64\ucrt64\bin\libssl-4-x64.dll" "%ROOT%\build\" >nul 2>&1
copy /y "C:\msys64\ucrt64\bin\libcrypto-4-x64.dll" "%ROOT%\build\" >nul 2>&1
copy /y "C:\msys64\ucrt64\bin\libgcc_s_seh-1.dll" "%ROOT%\build\" >nul 2>&1
copy /y "C:\msys64\ucrt64\bin\libstdc++-6.dll" "%ROOT%\build\" >nul 2>&1
copy /y "C:\msys64\ucrt64\bin\libwinpthread-1.dll" "%ROOT%\build\" >nul 2>&1

echo.
echo Build complete: %ROOT%\build\wakuang.exe
exit /b 0

:fail
echo.
echo Build failed, check the errors above.
exit /b 1
