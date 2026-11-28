#!/system/bin/sh

MODDIR=${0%/*}

wait_until_login() {
    # in case of /data encryption is disabled
    while [ "$(getprop sys.boot_completed)" != "1" ]; do
        sleep 2.5s
    done

    # we doesn't have the permission to rw "/sdcard" before the user unlocks the screen
    # shellcheck disable=SC2039
    local test_file="/sdcard/Android/.PERMISSION_TEST_FREEZEIT"
    true >"$test_file"
    while [ ! -f "$test_file" ]; do
        sleep 0.25s
        true >"$test_file"
    done
    rm "$test_file"
}

set_value() {
  if [[ -f $2 ]]; then
    chmod 777 $2 
    echo $1 > $2
  fi
}

lock_value() {
  if [[ -f $2 ]];then
    chmod 644 $2
    echo $1 > $2
    chmod 444 $2
  fi
}

hide_value() {
  if [[ -e "$1" ]]; then
    umount "$1" 2>/dev/null
    c_path="/dev/littleyouran_${1//\//_}"
    if [[ ! -f "$c_path" ]]; then
      mkdir -p "$c_path" 2>/dev/null
      rm -r "$c_path" 2>/dev/null
    fi
    cp -f "$1" "$c_path" 2>/dev/null
    if [[ "$2" != "" ]]; then
      chmod 777 "$1" 2>/dev/null
      echo "$2" > "$1" 2>/dev/null
    fi
    mount --bind "$c_path" "$1" 2>/dev/null
  fi
}

set_cpuset(){
  pgrep -f $1 | while read pid; do
    echo $pid > /dev/cpuset/$2/cgroup.procs
    echo $pid > /dev/cpuctl/$2/cgroup.procs
    ls /proc/$pid/task | while read tid
    do
      echo $tid > /dev/cpuset/$2/tasks
      echo $pid > /dev/cpuctl/$2/tasks
    done
  done
}

disable_migt() {
  migt=/sys/module/migt/parameters
  if [[ -e $migt ]]; then
    hide_value $migt/migt_freq '0:0 1:0 2:0 3:0 4:0 5:0 6:0 7:0'
    chmod 444 $migt/add_bclus_affinity_uidlist
    chmod 444 $migt/add_mclus_affinity_uidlist
    chmod 444 $migt/add_lclus_affinity_uidlist
    chmod 444 $migt/add_rebind_task_big
    chmod 444 $migt/add_rebind_task_lit
    chmod 444 $migt/add_rebind_task_mid
    hide_value $migt/glk_freq_limit_start '0'
    hide_value $migt/glk_freq_limit_walt '0'
    hide_value $migt/glk_maxfreq '0 0 0'
    hide_value $migt/glk_minfreq '307200 633600 787200'
    hide_value $migt/migt_ceiling_freq '0 0 0'
    hide_value $migt/glk_disable '1'
    hide_value $migt/mi_freq_enable '0'
    hide_value $migt/force_stask_to_big '0'
    hide_value $migt/glk_fbreak_enable '0'
    hide_value $migt/force_reset_runtime '0'
    set_value 1 $migt/reset_clus_affinity_uidlist
    set_value 1 $migt/reset_rebind_task

    chmod 000 $migt/*
    chmod 000 /sys/module/migt
    chmod 000 /sys/module/sched_walt/holders/migt/parameters
  fi

  glk=/proc/sys/glk
  if [[ -d $glk ]]; then
    hide_value $glk/glk_disable '1'
    hide_value $glk/freq_break_enable '0'
    hide_value $glk/game_minfreq_limit '0 0 0'
    hide_value $glk/game_maxfreq_limit '0 0 0'
    hide_value $glk/game_lowspeed_load '30 30 30'
    hide_value $glk/game_hispeed_load '80 80 80'
  fi

  migt=/proc/sys/migt
  if [[ -d $migt ]]; then
    hide_value $migt/force_stask_tob '0'
    hide_value $migt/enable_pkg_monitor '0'
    hide_value $migt/boost_pid '0'
  fi

  # OS4: migt 迁移到 /proc/sys/migt 与 /sys/class/misc/migt，逐参数锁定（锁频/温控关键项）（来自舰长）
  for migt_dir in /proc/sys/migt /sys/class/misc/migt; do
    [ -d "$migt_dir" ] || continue
    for f in "$migt_dir"/*; do
      [ -f "$f" ] || continue
      name=$(basename "$f")
      case "$name" in
        glk_maxfreq|glk_minfreq|min_cluster_freqs|user_min_freq)
          lock_value "0 0 0" "$f" 2>/dev/null
          lock_value "0,0,0" "$f" 2>/dev/null;;
        migt_ceiling_freq|migt_freq)
          lock_value "0:0 1:0 2:0 3:0 4:0 5:0 6:0 7:0" "$f" 2>/dev/null;;
        mi_fboost_enable)
          set_value 1 "$f" 2>/dev/null;;
        glk_disable|affinity_only|force_reset_runtime|reset_clus_affinity_uidlist|glk_fbreak_enable)
          lock_value 1 "$f" 2>/dev/null;;
        flt_cal_freq_enable|flt_in_frame_enable|flt_preboost_enable|flt_wakeup_enable|flt_deq_ajust_enable)
          lock_value 0 "$f" 2>/dev/null;;
        game_minfreq_limit|game_maxfreq_limit)
          lock_value "0 0 0" "$f" 2>/dev/null;;
        render_prefer_cluster|vip_prefer_cluster|stask_prefer_cluster|ip_prefer_cluster)
          lock_value -1 "$f" 2>/dev/null;;
        *)
          chmod 444 "$f" 2>/dev/null;;
      esac
    done
  done

  chmod 000 /sys/class/misc/migt
  chmod 000 /sys/module/sched_walt/holders/migt

  metis=/sys/module/metis/parameters
  if [[ -d $metis ]]; then
    for file in $metis/*enable; do
      lock_value 0 $file
    done
    set_value 0 $metis/cluaff_control
  fi
    lock_value "0" /sys/module/metis/parameters/cluaff_control
    lock_value "0" /sys/module/metis/parameters/mi_fboost_enable
    lock_value "0" /sys/module/metis/parameters/mi_freq_enable
    lock_value "0" /sys/module/metis/parameters/mi_link_enable
    lock_value "0" /sys/module/metis/parameters/mi_switch_enable
    lock_value "0" /sys/module/metis/parameters/mi_viptask
    lock_value "0" /sys/module/metis/parameters/mpc_fboost_enable
    lock_value "0" /sys/module/metis/parameters/vip_link_enable
    lock_value "0" /sys/module/perfmgr/parameters/perfmgr_enable
}

core_ctl_init() {
  for i in $(seq 0 7); do
      core_ctl_dir="/sys/devices/system/cpu/cpu$i/core_ctl"
      lock_value 0 $core_ctl_dir/enable
      lock_value 0 $core_ctl_dir/core_ctl_boost
  done
}

disable_user_boost() {
  stop vendor.cnss_diag
  stop vendor.tcpdump
  stop thermal-engine
 # stop cnss-daemon
  stop vendor.oplus.ormsHalService-aidl-default
  stop oneplus_brain_service
  stop vendor.perfservice
  stop perfd
  stop horae
}

stune_init() {
  lock_value 0 /dev/stune/schedtune.boost
  lock_value 0 /dev/stune/schedtune.prefer_idle
  lock_value 1024 /dev/stune/schedtune.util.max
  lock_value 0 /dev/stune/schedtune.util.min

  lock_value 0 /dev/stune/*/schedtune.boost
  lock_value 0 /dev/stune/*/schedtune.prefer_idle
  lock_value 1024 /dev/stune/*/schedtune.util.max
  lock_value 0 /dev/stune/*/schedtune.util.min
}

cpuidle_init() {
  for i in $(seq 0 7); do
    lock_value 0 /sys/devices/system/cpu/cpu$i/cpuidle/state1/disable
  done
  lock_value 0 /sys/module/lpm_levels/parameters/lpm_ipi_prediction
  lock_value 0 /sys/module/lpm_levels/parameters/lpm_prediction
  lock_value 2 /sys/module/lpm_levels/parameters/bias_hyst
  lock_value 0 /sys/devices/system/cpu/qcom_lpm/parameters/sleep_disabled
  lock_value 0 /sys/devices/system/cpu/qcom_lpm/parameters/prediction_disabled
  lock_value N /sys/module/lpm_levels/parameters/sleep_disabled
}

io_sched_opt() {
  for sda in /sys/block/*; do  
      lock_value 2 $sda/queue/nomerges
      lock_value 0 $sda/queue/iostats
      lock_value 0 $sda/queue/iosched/fore_merges
      lock_value 400 $sda/queue/iosched/read_expire
      lock_value 4000 $sda/queue/iosched/write_expire
      lock_value 1000 $sda/queue/iosched/prio_aging_expire 
  done
  for blkio in /dev/blkio/*; do
      lock_value 25 $blkio/blkio.ssg.max_available_ratio
  done 
}

process_opt() {
    set_cpuset surfaceflinger 'top-app'
    set_cpuset system_server 'top-app'
    set_cpuset adbd 'system-background'
    set_cpuset logd 'system-background'
    set_cpuset lmkd 'system-background'
    set_cpuset lspd 'system-background'
    set_cpuset mdnsd 'system-background'
    set_cpuset tombstoned 'system-background'
    set_cpuset traced 'system-background'
    set_cpuset swapd 'system-background'
    set_cpuset compactd 'system-background'
    set_cpuset kswapd0 'system-background'
}

mount_cpusetAndCpuctl() {
  mkdir /dev/cpuset/top-app/4-7
  mkdir /dev/cpuctl/top-app/4-7
  set_value '4-7' /dev/cpuset/top-app/4-7/cpus
  set_value '0' /dev/cpuset/top-app/4-7/mems
  set_value '10' /dev/cpuctl/top-app/4-7/cpu.uclamp.min
  set_value 'max' /dev/cpuctl/top-app/4-7/cpu.uclamp.max
  set_value '1' /dev/cpuctl/top-app//4-7/cpu.uclamp.latency_sensitive
  set_value '0' /dev/cpuctl/top-app//4-7/cpu.uclamp.sched_boost_no_override
}

thread_opt(){
  mount_cpusetAndCpuctl
  for pid in $(pidof com.android.systemui); do
    echo $pid > /dev/cpuset/top-app/4-7/cgroup.procs
    echo $pid > /dev/cpuctl/top-app/4-7/cgroup.procs
    for tid in $(ls /proc/$pid/task); do
      comm=$(cat /proc/$pid/task/$tid/comm)
      case "$comm" in
        RenderThread|wmshell.anim*)
          echo $tid > /dev/cpuset/top-app/4-7/tasks
          echo $tid > /dev/cpuctl/top-app/4-7/tasks
          ;;
        *)
          echo $tid > /dev/cpuset/top-app/tasks
          echo $tid > /dev/cpuctl/top-app/tasks
          ;;
      esac
    done
  done
}

disable_hotplug() {
    lock_value 1 /sys/devices/system/cpu/cpufreq/hotplug/cpu_hotplug_disable
    lock_value 0 /sys/power/cpuhotplug/enabled
    lock_value 0 /sys/devices/system/cpu/cpuhotplug/enabled

    # turn off msm_thermal
    lock_value 0 /sys/module/msm_thermal/core_control/enabled
    lock_value N /sys/module/msm_thermal/parameters/enabled

    # 3rd
    lock_value 0 /sys/kernel/intelli_plug/intelli_plug_active
    lock_value 0 /sys/module/blu_plug/parameters/enabled
    lock_value 0 /sys/devices/virtual/misc/mako_hotplug_control/enabled
    lock_value 0 /sys/module/autosmp/parameters/enabled
    lock_value 0 /sys/kernel/zen_decision/enabled
}

cpuctl_init() {
    lock_value "0" /dev/cpuctl/cpu.uclamp.min
    lock_value "max" /dev/cpuctl/cpu.uclamp.max
    lock_value "0" /dev/cpuctl/cpu.uclamp.sched_boost_no_override
    lock_value "1" /dev/cpuctl/cpu.uclamp.latency_sensitive

    lock_value "0" /dev/cpuctl/top-app/cpu.uclamp.min
    lock_value "max" /dev/cpuctl/top-app/cpu.uclamp.max
    lock_value "0" /dev/cpuctl/top-app/cpu.uclamp.sched_boost_no_override
    lock_value "1" /dev/cpuctl/top-app/cpu.uclamp.latency_sensitive
    lock_value "1024" /dev/cpuctl/top-app/cpu.shares

    lock_value "0" /dev/cpuctl/foreground/cpu.uclamp.min
    lock_value "80" /dev/cpuctl/foreground/cpu.uclamp.max
    lock_value "0" /dev/cpuctl/foreground/cpu.uclamp.sched_boost_no_override
    lock_value "0" /dev/cpuctl/foreground/cpu.uclamp.latency_sensitive
    lock_value "512" /dev/cpuctl/foreground/cpu.shares


    lock_value "0" /dev/cpuctl/background/cpu.uclamp.min
    lock_value "40" /dev/cpuctl/background/cpu.uclamp.max
    lock_value "0" /dev/cpuctl/background/cpu.uclamp.sched_boost_no_override
    lock_value "0" /dev/cpuctl/background/cpu.uclamp.latency_sensitive   
    lock_value "128" /dev/cpuctl/background/cpu.shares

    lock_value "0" /dev/cpuctl/system-background/cpu.uclamp.min
    lock_value "60" /dev/cpuctl/system-background/cpu.uclamp.max
    lock_value "0" /dev/cpuctl/system-background/cpu.uclamp.sched_boost_no_override
    lock_value "0" /dev/cpuctl/system-background/cpu.uclamp.latency_sensitive
    lock_value "256" /dev/cpuctl/system-background/cpu.shares
}

disable_kernel_boost() {
    # Qualcomm
    lock_value "0" /sys/devices/system/cpu/cpu_boost/*
    lock_value "0" /sys/devices/system/cpu/cpu_boost/parameters/*
    lock_value "0" /sys/module/cpu_boost/parameters/*
    lock_value "0" /sys/module/msm_performance/parameters/*
    lock_value "0" /sys/kernel/msm_performance/parameters/*
    lock_value "0" /proc/sys/walt/input_boost/*

    chmod 0000 "/proc/ppm/policy/*"
    chmod 0000 "/proc/ppm/*"
    lock_value 0 /sys/module/mtk_fpsgo/parameters/boost_affinity*
    lock_value 0 /sys/module/fbt_cpu/parameters/boost_affinity*
    lock_value 9999000 /sys/kernel/fpsgo/fbt/limit_*
    lock_value 0 /sys/kernel/fpsgo/fbt/switch_idleprefer
    lock_value 1 /proc/perfmgr/syslimiter/syslimiter_force_disable
    lock_value 300 /sys/kernel/fpsgo/fbt/thrm_temp_th
    lock_value -1 /sys/kernel/fpsgo/fbt/thrm_limit_cpu
    lock_value -1 /sys/kernel/fpsgo/fbt/thrm_sub_cpu

    lock_value 0 /sys/class/thermal/thermal_message/boost

    # Oneplus
    lock_value N /sys/module/control_center/parameters/*
    lock_value 0 /sys/module/aigov/parameters/enable
    lock_value 0 /sys/module/houston/parameters/*
    # OnePlus opchain always pins UX threads on the big cluster
    lock_value 0 /sys/module/opchain/parameters/chain_on

    # 3rd
    lock_value 0 /sys/kernel/cpu_input_boost/*
    lock_value 0 /sys/module/cpu_input_boost/parameters/*
    lock_value 0 /sys/module/dsboost/parameters/*
    lock_value 0 /sys/module/devfreq_boost/parameters/*

    lock_value 0 /proc/hps/enabled
}

init_node_mtk() {
    lock_value "0" /sys/kernel/ged/hal/fastdvfs_mode
    set_value "0" /sys/kernel/ged/hal/custom_upbound_gpu_freq
    set_value "1" /sys/module/ged/parameters/is_GED_KPI_enabled
    set_value "0" /sys/module/mtk_core_ctl/parameters/policy_enable
    lock_value "0" /sys/kernel/ged/hal/dcs_mode

    set_value "0" /sys/devices/platform/utos/tzdriver_current_mode
    set_value "0" /sys/class/thermal/thermal_message/tzdriver_current_mode
}

load_balance() {
  lock_value "1" /dev/cpuset/sched_load_balance
  lock_value "0" /dev/cpuset/top-app/sched_load_balance
  lock_value "1" /dev/cpuset/foreground/sched_load_balance
  lock_value "1" /dev/cpuset/background/sched_load_balance
  lock_value "1" /dev/cpuset/system-background/sched_load_balance

  lock_value "-1" /dev/cpuset/sched_relax_domain_level
  lock_value "-1" /dev/cpuset/top-app/sched_relax_domain_level
  lock_value "-1" /dev/cpuset/foreground/sched_relax_domain_level
  lock_value "-1" /dev/cpuset/background/sched_relax_domain_level
  lock_value "-1" /dev/cpuset/system-background/sched_relax_domain_level

  lock_value "0" /dev/cpuset/memory_migrate
  lock_value "0" /dev/cpuset/top-app/memory_migrate
  lock_value "0" /dev/cpuset/foreground/memory_migrate
  lock_value "0" /dev/cpuset/background/memory_migrate
  lock_value "0" /dev/cpuset/system-background/memory_migrate
}

init() {
    for index in $(seq 0 7); do
      lock_value 1 /sys/devices/system/cpu/cpu$index/online
    done

    lock_value 0 /sys/kernel/rcu_expedited
    lock_value 0 /sys/devices/system/cpu/cpu_boost/*
    lock_value 0 /sys/devices/system/cpu/cpu_boost/paraameters/*
    lock_value 0 /sys/module/cpu_boost/parameters/*
    lock_value 0 /proc/sys/walt/input_boost/*

    rmdir /dev/cpuset/background/untrustedapp & rmdir /dev/cpuset/foreground/boost
}

EEVDF () {
    mount -t debugfs debugfs /sys/kernel/debug
}

hijack_oem_limits() {
for base in /sys/module/msm_performance/parameters /sys/kernel/msm_performance/parameters; do
  if [[ -e "$base/cpu_max_freq" ]]; then
    hide_value "$base/cpu_max_freq" '0:4294967295 1:4294967295 2:4294967295 3:4294967295 4:4294967295 5:4294967295 6:4294967295 7:4294967295'
    chmod 444 "$base/cpu_max_freq" 2>/dev/null
    chattr +i "$base/cpu_max_freq" 2>/dev/null
  fi
  if [[ -e "$base/cpu_min_freq" ]]; then
    hide_value "$base/cpu_min_freq" '0:0 1:0 2:0 3:0 4:0 5:0 6:0 7:0'
    chmod 444 "$base/cpu_min_freq" 2>/dev/null
    chattr +i "$base/cpu_min_freq" 2>/dev/null
  fi
done

if [ -d /proc/game_opt ]; then
  lock_value '0:2147483647 1:2147483647 2:2147483647 3:2147483647 4:2147483647 5:2147483647 6:2147483647 7:2147483647' /proc/game_opt/cpu_max_freq
  lock_value '0:0 1:0 2:0 3:0 4:0 5:0 6:0 7:0' /proc/game_opt/cpu_min_freq
  lock_value 1 /proc/game_opt/disable_cpufreq_limit
fi

if [ -f /proc/sys/walt/input_boost/input_boost_freq ]; then
  chmod 777 /proc/sys/walt/input_boost/input_boost_freq 2>/dev/null
  echo '0 0 0 0 0 0 0 0' > /proc/sys/walt/input_boost/input_boost_freq 2>/dev/null
  chmod 444 /proc/sys/walt/input_boost/input_boost_freq 2>/dev/null
fi
for p in /proc/sys/walt/input_boost/input_boost_ms /proc/sys/walt/input_boost/sched_boost_on_input /proc/sys/walt/input_boost/ceiling_free_enable /proc/sys/walt/input_boost/omrg_ceiling_free_enable /proc/sys/walt/input_boost/cb_ceiling_free_enable; do
  if [ -f "$p" ]; then
    echo 0 > "$p" 2>/dev/null
    chmod 444 "$p" 2>/dev/null
  fi
done

for p in /proc/sys/walt/cluster0/smart_freq/ipc_freq_levels /proc/sys/walt/cluster1/smart_freq/ipc_freq_levels; do
  if [ -f "$p" ]; then
    chmod 777 "$p" 2>/dev/null
    echo '2147483647 2147483647 2147483647 2147483647 2147483647' > "$p" 2>/dev/null
    chmod 444 "$p" 2>/dev/null
  fi
done

# 劫持 thermal cpu_limits（小米温控限频）：写满硬件最高并锁只读（来自舰长）
if [ -f /sys/class/thermal/thermal_message/cpu_limits ]; then
  chmod 664 /sys/class/thermal/thermal_message/cpu_limits 2>/dev/null
  for i in $(seq 0 7); do
    maxfreq=$(cat /sys/devices/system/cpu/cpu$i/cpufreq/cpuinfo_max_freq 2>/dev/null)
    echo cpu$i $maxfreq > /sys/class/thermal/thermal_message/cpu_limits 2>/dev/null
  done
  chmod 444 /sys/class/thermal/thermal_message/cpu_limits 2>/dev/null
fi
}

process_start() {
  sh $MODDIR/vtools/init_vtools.sh $(realpath $MODDIR/module.prop)
  /data/powercfg.sh $(cat "/sdcard/Android/CTS/mode.txt")
  chmod 777 $MODDIR/*
  if ! FAS_HOOK_PATH=$(sh "$MODDIR/prepare-hook.sh"); then
    log -p e -t Littleyouran "FAS Hook preparation failed; startup aborted"
    return 1
  fi
  if [ -z "$FAS_HOOK_PATH" ] || [ "${FAS_HOOK_PATH#/}" = "$FAS_HOOK_PATH" ]; then
    log -p e -t Littleyouran "FAS Hook preparation returned an invalid path"
    return 1
  fi
  export FAS_HOOK_PATH
  setsid "$MODDIR/Littleyouran" >/dev/null 2>&1 &
}

wait_until_login
core_ctl_init
disable_migt
process_opt
cpuidle_init
disable_user_boost
disable_hotplug
disable_kernel_boost
stune_init
cpuctl_init
init_node_mtk
thread_opt
io_sched_opt
load_balance
init
EEVDF
hijack_oem_limits
process_start