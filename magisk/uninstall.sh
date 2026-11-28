if [ ! -d /data/adb/modules/LittleYouran ]; then
  rm -rf /data/adb/modules/uninstall
  rm -f /data/adb/service.d/uninstall.sh
  rm -f /data/powercfg.sh
  rm -f /data/powercfg.json
  rm -f /sdcard/Android/CTS
fi