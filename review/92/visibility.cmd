@echo off
setlocal
cd /d "%~dp0"
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat" >nul
if errorlevel 1 exit /b 1
for %%D in (..\original engine) do (
 cl /nologo /O2 /std:c11 /W4 /WX /DNDEBUG /fp:precise /LD /I%%D\include visibility.c %%D\src\core\mat.c %%D\src\core\vec.c /Fe:%%~nD.dll
 if errorlevel 1 exit /b 1
)
python visibility.py
