#!/system/bin/sh

soc_model(){
    soc_model=$(getprop ro.soc.model)
    echo "$soc_model"
}

get_maxfreq() {
    echo "$(cat "/sys/devices/system/cpu/cpu$1/cpufreq/cpuinfo_max_freq")"
}

get_socname() {
    echo "$(cat "/sys/devices/soc0/machine"| tr '[A-Z]' '[a-z]')"
}

match_linux_version() {
    echo "$(cat /proc/version | grep -i "$1")"
}

get_socid() {
    if [ -f /sys/devices/soc0/soc_id ]; then
        echo "$(cat /sys/devices/soc0/soc_id)"
    else
        echo "$(cat /sys/devices/system/soc/soc0/id)"
    fi
}

get_2maxfreq() {
    echo "$(cat "/sys/devices/system/cpu/cpu$1/cpufreq/cpuinfo_max_freq" 2>/dev/null | head -c 2)"
}

is_aarch64() {
    if [ "$(getprop ro.product.cpu.abi)" == "arm64-v8a" ]; then
        echo "true"
    else
        echo "false"
    fi
}

is_eas() {
    if [ "$(grep sched /sys/devices/system/cpu/cpu0/cpufreq/scaling_available_governors)" != "" ]; then
        echo "true"
    else
        echo "false"
    fi
}

is_mtk() {
    if [ "$(getprop | grep ro.mtk)" != "" ]; then
        echo "true"
    else
        echo "false"
    fi
}

_get_kona_type() {
    if [ "$(get_maxfreq 7)" -lt 3187000 ]; then
        echo "SDM865"
    else 
        echo "SDM870"
    fi 
}

_get_taro_type() {
    if [ "$(get_maxfreq 7)" -le 2918400 ]; then
        echo "SDM7+Gen2"
        return
    fi
    if [ "$(get_socname)" == cape ] || [ "$(get_socname)" == capep ] || [ "$(get_socname)" == ukee ] || [ "$(get_socname)" == ukeep ]; then
        echo "SDM8G1+"
    else
        if [ "$(get_socname)" == waipio ] || [ "$(get_socname)" == waipiop ]; then
            echo "SDM8G1"
        fi
    fi
}

_get_lahaina_type() {
    if [ "$(get_maxfreq 7)" -gt 2600000 ]; then
        echo "SDM888"
    fi
}

_get_MTK1100_type() {
    if [ "$(get_maxfreq 7)" -le 2600000 ]; then
        echo "MTK1100"
    else 
        echo "MTK1200"
    fi 
}

_get_pinekala_type() {
    if [ "$(soc_model)" == "SM8650" ]; then
        echo "SDM8G3"
    elif [ "$(soc_model)" == "SM8650Q" ]; then
        echo "sdm8g3q"
    else
        echo "SDM7g3+"
    fi
}

_get_kalama_type() {
    if [ "$(soc_model)" == "SM8550" ]; then
        echo "SDM8Gen2"        
    fi
}

_get_MTK8100_type() {
    if [ "$(get_maxfreq 7)" -lt 3100000 ]; then
        echo "MTK8100"
    else 
        echo "MTK8200"
    fi 
}

mtk_CPU(){
    if [ "$(cat /sys/devices/system/cpu/cpu7/cpufreq/cpuinfo_max_freq)" != "3350000" ]; then
        echo "MTK9200"
    else
        echo "MTK9200+"
    fi
}

sun_CPU(){
    if [ "$(cat /sys/devices/system/cpu/cpu7/cpufreq/cpuinfo_max_freq)" != "4320000" ]; then
        echo "SDM8sgen4"
    else
        echo "SDM8Elite"
    fi
}

CANOE(){
    if [ "$(cat /sys/devices/system/cpu/cpu5/cpufreq/cpuinfo_max_freq)" != "3628800" ]; then
        echo "SDM8gen5"
    else
        echo "SDM8Elite5"
    fi
}

mt6989(){
    max_freq=$(cat /sys/devices/system/cpu/cpu7/cpufreq/cpuinfo_max_freq)

    if [ "$max_freq" = "3730000" ]; then
        echo "MTK9400e"
    elif [ "$max_freq" = "3400000" ]; then
        echo "MTK9300+"
    else
        echo "MTK9300"
    fi
}

get_config_name() {
    case "$1" in
    "pineapple") echo "$(_get_pinekala_type)" ;;
    "kalama") echo "$(_get_kalama_type)" ;;
    "taro") echo "$(_get_taro_type)" ;;
    "lahaina") echo "$(_get_lahaina_type)" ;;
    "kona") echo "$(_get_kona_type)" ;;
    "sun") echo "$(sun_CPU)" ;; 
    "canoe") echo "$(CANOE)" ;;
    "pineapple") echo "SDM8sgen3" ;;
    "volcano") echo "SDM7sgen4" ;;
    "CLIFFS7") echo "SDM7G3+" ;;
    "sdm660") echo "SDM660" ;;
    "sdm636") echo "SDM660" ;;
    "msm8998") echo "SDM835" ;;
    "sdm845") echo "SDM845" ;;
    "bengal") echo "SDM680" ;;
    "msmnile") echo "SDM855" ;;
    "mt6853") echo "MTK800u" ;;
    "mt6893") echo "$(_get_MTK1100_type)" ;; 
    "mt6895") echo "$(_get_MTK8100_type)" ;; 
    "rm6877") echo "MTK1080" ;;
    "MT6835") echo "MTK6100+" ;;
    "mt6892") echo "MTK8300" ;;
    "mt6897") echo "MTK8300Ultra" ;;
    "mt6899") echo "MTK8400Ultra" ;;
    "mt6983") echo "MTK9000" ;;
    "mt6985") echo "MTK9200+" ;;
    "mt6989") echo "$(mt6989)" ;;
    "k6991v1_64") echo "MTK9400+" ;;
    "mt6991") echo "MTK9500s" ;;
    "mt6993") echo "MTK9500" ;;
    "mt6789") echo "Helio G99" ;;
    *) echo "unsupported" ;;
    esac
}

ClearConfig(){
    dir="/sdcard/Android/CTS"
    if [[ ! -e "$dir" ]]; then
        mkdir /sdcard/Android/CTS
    fi
}
  
enforce_install_from_magisk_app() {
    echo "欢迎使用 Littleyouran 调度
反馈群聊
10761533330
872472793
"
}

install_CpuTurboSchduler() {
    target="$(getprop ro.board.platform)"
    cfgname="$(get_config_name $target)"
    if [ "$cfgname" = "unsupported" ]; then
        target="$(getprop ro.product.board)"
        cfgname="$(get_config_name $target)"
    fi
    echo "检测到处理器配置: $cfgname"
    
    if [ "$cfgname" = "unsupported" ] || [ ! -f "$MODPATH/config/$cfgname.json" ]; then
        abort "! 处理器[$target]暂不支持"
    fi

    cfgfolder="$MODPATH/config"

    if [ ! -f "$cfgfolder/$cfgname.json" ]; then
        abort "! 所选目录中没有 $cfgname.json 配置文件，请检查模块文件"
    fi

    cp -f "$cfgfolder/$cfgname.json" "/sdcard/Android/CTS/config.json"
    echo "✅ 已安装 $cfgname 配置 ($cfgfolder)"
}

Init() {
    sh $MODPATH/vtools/init_vtools.sh $(realpath $MODPATH/module.prop)
    echo "powersave" > /sdcard/Android/CTS/mode.txt
    cp -f "$MODPATH/uninstall.sh" "/data/adb/service.d/uninstall.sh"
    cp -f "$MODPATH/config/fas.conf" "/sdcard/Android/CTS/fas.conf"
    rm -rf "$MODPATH/config"  
}

ClearConfig
enforce_install_from_magisk_app
install_CpuTurboSchduler
Init

if [ -f "$MODPATH/tool/sqlite3" ]; then
  chmod 777 "$MODPATH/tool/sqlite3"
  echo "ℹ️ 二进制工具赋权 ... ✅ 完成"
else
  echo "❌ 错误：在 $MODPATH/tool 中找不到 sqlite3"
  abort
fi