@echo off
setlocal
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul
python shim.py
if errorlevel 1 exit /b 1
cl /nologo /O2 /std:c11 /experimental:c11atomics /D_CRT_SECURE_NO_WARNINGS /DNN3D_PIPELINE=1 /DNDEBUG /LD /Ishim /Iengine\include /Iengine\third_party /Iengine\src\core /Iengine\src\gfx @inputs.rsp engine\third_party\stb_image.c engine\third_party\cgltf.c shim.c /Fe:desktop.dll
if errorlevel 1 exit /b 1
python desktop.py
