@echo off
setlocal
cd /d "%~dp0"
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul
if errorlevel 1 exit /b 1
cl /nologo /std:c11 /O2 /W4 /WX /DNDEBUG /D_CRT_SECURE_NO_WARNINGS /LD /I..\original\include ..\original\src\core\mesh.c ..\original\src\core\vec.c /Fe:original.dll /link /EXPORT:mesh_cpu_parse_obj_buffer /EXPORT:mesh_cpu_deinit
if errorlevel 1 exit /b 1
cl /nologo /std:c11 /O2 /W4 /WX /DNDEBUG /D_CRT_SECURE_NO_WARNINGS /LD /Iengine\include engine\src\core\mesh.c engine\src\core\vec.c /Fe:patched.dll /link /EXPORT:mesh_cpu_parse_obj_buffer /EXPORT:mesh_cpu_deinit
if errorlevel 1 exit /b 1
python pairs.py
