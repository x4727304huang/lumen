@echo off
rem 编译 Lumen C 引擎（MSVC）。需要 Visual Studio 的 C++ 桌面开发工作负载。
rem 产物：本目录下的 lumen.exe（顶层 编译.ps1 会再复制到 可执行程序\Lumen解释器.exe）
setlocal
cd /d "%~dp0"
where cl.exe >nul 2>nul
if errorlevel 1 (
  echo 找不到 cl.exe。请先安装 Visual Studio C++ 工作负载，或直接用顶层 编译.ps1 ^(会自动找 vcvars64.bat^)。
  exit /b 1
)
cl /nologo /std:c11 /O2 /W3 /utf-8 /D_CRT_SECURE_NO_WARNINGS /D_UNICODE /DUNICODE /Fo"build\\" /Fe:lumen.exe val.c lex.c ast.c parse.c interp.c host.c json.c main.c
if errorlevel 1 (
  echo 编译失败
  exit /b 1
)
del /q build\*.obj 2>nul
echo 编译成功：lumen.exe
exit /b 0
