@echo off
rem Sube el firmware al gateway por Wi-Fi (ArduinoOTA) sin pasar por el
rem puerto de red del IDE de Arduino 2.x, que a veces falla con
rem "invalid int value: '{upload.port.properties.port}'".
rem
rem Antes de correrlo: en el IDE, Sketch > Export Compiled Binary.
rem La PC tiene que estar en la misma red Wi-Fi que el gateway.
setlocal
cd /d "%~dp0"

set "ESPOTA="
for /d %%D in ("%LOCALAPPDATA%\Arduino15\packages\esp32\hardware\esp32\*") do (
  if exist "%%D\tools\espota.exe" set "ESPOTA=%%D\tools\espota.exe"
)
if not defined ESPOTA (
  echo No encontre espota.exe. Esta instalado el core ESP32 en el IDE de Arduino?
  pause
  exit /b 1
)

set "BIN=%~dp0build\esp32.esp32.esp32\gateway_v3_0_2.ino.bin"
if not exist "%BIN%" (
  echo Falta el binario: en el IDE usa Sketch ^> Export Compiled Binary y volve a correr esto.
  pause
  exit /b 1
)

set "CLAVE="
for /f "tokens=3" %%A in ('findstr /b /c:"#define OTA_CLAVE" secretos.h') do set "CLAVE=%%~A"
if not defined CLAVE (
  echo No encontre OTA_CLAVE en secretos.h.
  pause
  exit /b 1
)

set "IP="
set /p "IP=IP del gateway (Enter = tfg-gateway.local): "
if "%IP%"=="" set "IP=tfg-gateway.local"

echo.
echo Subiendo %BIN%
echo a %IP% con %ESPOTA%
echo.
"%ESPOTA%" -i %IP% -p 3232 -a "%CLAVE%" -f "%BIN%" -r
echo.
if errorlevel 1 (
  echo Fallo la subida. Revisa la IP, que la PC este en la misma red y que el
  echo firewall de Windows deje pasar a espota.exe.
) else (
  echo Listo: el gateway se reinicia con el firmware nuevo.
)
pause
