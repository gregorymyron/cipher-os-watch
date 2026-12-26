@echo off
setlocal
set PORT=%1
if "%PORT%"=="" set PORT=COM3
echo Flashing CIPHER//OS merged image to %PORT%...
python -m esptool --chip esp32s3 -p %PORT% -b 460800 --before default_reset --after hard_reset write_flash --flash_mode dio --flash_size 16MB --flash_freq 80m 0x0 "%~dp0release\cipher-os-merged.bin"
echo Done!
pause
