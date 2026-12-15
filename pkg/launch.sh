#!/bin/sh
# Works on Stock OS and CrossMix (both launch /mnt/SDCARD/Apps/<name>/launch.sh).
APPDIR="$(dirname "$0")"
cd "$APPDIR" || exit 1
export LD_LIBRARY_PATH="/usr/trimui/lib:$APPDIR/lib:$LD_LIBRARY_PATH"
export SDL_NOMOUSE=1
chmod +x ./vibe ./ctl.sh ./usbmusic.sh 2>/dev/null || true

# Silence 115200-baud ttyS0 console printk (stock loglevel=8 causes 30-46ms IRQ-off
# UART stalls on Wi-Fi xradio warnings, glitching USB DACs). dmesg stays intact.
if [ -w /proc/sys/kernel/printk ]; then
    echo "1 4 1 7" > /proc/sys/kernel/printk 2>/dev/null || true
fi

CTL=/tmp/vibe.ctl
PIDF=/tmp/vibe.pid
UIF=/tmp/vibe.ui

for LF in app.log audio.log dl.log; do
    if [ -f "$LF" ]; then
        LOG_SZ=$(wc -c < "$LF" 2>/dev/null || echo 0)
        if [ "$LOG_SZ" -gt 524288 ] 2>/dev/null; then
            mv -f "$LF" "${LF}.old" 2>/dev/null || : > "$LF"
        fi
    fi
done

vibe_running() {
    [ -f "$PIDF" ] || return 1
    _pid=$(cat "$PIDF" 2>/dev/null)
    case "$_pid" in ''|*[!0-9]*) return 1 ;; esac
    kill -0 "$_pid" 2>/dev/null || return 1
    tr '\0' ' ' < "/proc/$_pid/cmdline" 2>/dev/null | grep -q "vibe"
}

if vibe_running && [ -p "$CTL" ]; then
    # Already playing in the background: bring its UI back.
    touch "$UIF"
    echo show > "$CTL"
else
    rm -f "$PIDF" "$CTL"
    touch "$UIF"
    echo "=== launch $(date) ===" >> app.log
    if command -v setsid >/dev/null 2>&1; then
        ( setsid ./vibe >> app.log 2>&1 < /dev/null & )
    else
        # TrimUI Stock OS BusyBox lacks setsid; detach with ignored SIGHUP
        ( trap '' HUP; ./vibe >> app.log 2>&1 < /dev/null & )
    fi
fi

# Stay alive while the player owns the screen so MainUI keeps the launcher hidden.
i=0
while [ -f "$UIF" ]; do
    if [ -f "$PIDF" ]; then
        kill -0 "$(cat "$PIDF" 2>/dev/null)" 2>/dev/null || break
    else
        i=$((i + 1))
        [ "$i" -gt 100 ] && break
    fi
    sleep 0.3 2>/dev/null || sleep 1
done
rm -f "$UIF"

# Crash / exit hardware recovery fallback (only when ./vibe is no longer running)
ALIVE=0
if vibe_running; then
    ALIVE=1
fi
if [ "$ALIVE" -eq 0 ]; then
    if [ -r /tmp/btaudio_rt/20-bluealsa.normal.conf ] && [ -w /tmp/btaudio_rt/20-bluealsa.conf ]; then
        cat /tmp/btaudio_rt/20-bluealsa.normal.conf > /tmp/btaudio_rt/20-bluealsa.conf 2>/dev/null || true
    fi
    if [ -f /tmp/vibe_stopped_pids ]; then
        while read -r pid; do
            [ -n "$pid" ] && kill -CONT "$pid" 2>/dev/null || true
        done < /tmp/vibe_stopped_pids
        rm -f /tmp/vibe_stopped_pids
    fi
    if [ -f /tmp/vibe_uv_stock ]; then
        STOCK_REG0=$(cat /tmp/vibe_uv_stock 2>/dev/null)
        if [ -n "$STOCK_REG0" ] && [ -w /sys/kernel/debug/regmap/6-0041/registers ]; then
            echo "00 $STOCK_REG0" > /sys/kernel/debug/regmap/6-0041/registers 2>/dev/null || true
            sleep 0.05 2>/dev/null || true
        fi
        rm -f /tmp/vibe_uv_stock
        echo ondemand > /sys/devices/system/cpu/cpufreq/policy0/scaling_governor 2>/dev/null || true
        echo 408000 > /sys/devices/system/cpu/cpufreq/policy0/scaling_min_freq 2>/dev/null || true
        echo 2000000 > /sys/devices/system/cpu/cpufreq/policy0/scaling_max_freq 2>/dev/null || true
    fi
    for c in 1 2 3; do
        echo 1 > "/sys/devices/system/cpu/cpu$c/online" 2>/dev/null || true
    done
    if [ -f /tmp/vibe_keep_awake ]; then
        rm -f /tmp/stay_awake /tmp/stay_alive /tmp/vibe_keep_awake
    fi
    killall -CONT cpumax_boot.sh 2>/dev/null || true
    killall -CONT led_daemon.sh 2>/dev/null || true
fi
exit 0
