@echo off
rem Run in a VS 2022 x64 Native Tools prompt. %1 is a DiligentEngine install directory (the target of its install
rem build), %2 its configuration, Debug, Release or RelWithDebInfo.
setlocal
if "%~2"=="" (
 echo usage: build_frame_constants_layout_test.bat ^<DiligentEngine install directory^> ^<Debug^|Release^|RelWithDebInfo^>
 exit /b 1
)
set RTXPT_TEST_INSTALL=%~f1
set RTXPT_TEST_CONFIG=%~2
if /i "%RTXPT_TEST_CONFIG%"=="Debug" (
 set RTXPT_TEST_FLAGS=/MDd /Od /Zi /D_DEBUG /DDILIGENT_DEBUG
) else (
 set RTXPT_TEST_FLAGS=/MD /O2 /DNDEBUG
)
pushd "%~dp0..\..\..\.."
set RTXPT_TEST_OUTPUT=%TEMP%\FrameConstantsLayoutTest
if not exist "%RTXPT_TEST_OUTPUT%" mkdir "%RTXPT_TEST_OUTPUT%"
set RTXPT_TEST_LIB=%RTXPT_TEST_INSTALL%\lib
cl /nologo /std:c++17 /EHsc %RTXPT_TEST_FLAGS% /DPLATFORM_WIN32=1 /DNOMINMAX ^
 /IDiligentCore\Primitives\interface /IDiligentCore\Common\interface /IDiligentCore\Platforms\interface ^
 /IDiligentCore\Platforms\Basic\interface /IDiligentCore\Graphics\GraphicsEngine\interface ^
 /IDiligentCore\Graphics\GraphicsAccessories\interface ^
 DiligentSamples\Samples\RTXPT\tests\FrameConstantsLayoutTest.cpp ^
 /Fo"%RTXPT_TEST_OUTPUT%\\" /Fd"%RTXPT_TEST_OUTPUT%\\" /Fe"%RTXPT_TEST_OUTPUT%\FrameConstantsLayoutTest.exe" ^
 /link user32.lib "/LIBPATH:%RTXPT_TEST_LIB%\DiligentCore\%RTXPT_TEST_CONFIG%" DiligentCore.lib
set RTXPT_TEST_RESULT=%ERRORLEVEL%
if %RTXPT_TEST_RESULT%==0 echo Built %RTXPT_TEST_OUTPUT%\FrameConstantsLayoutTest.exe; run it with ^<D3D12^|Vk^> ^<engine DLL^> ^<RTXPT shader directory^>
popd
exit /b %RTXPT_TEST_RESULT%
