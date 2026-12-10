#!/bin/sh
# Runs pc-panel-fand against fake fans in a bwrap sandbox (fake root in a user namespace, fake
# /sys/class/hwmon, /run and /var/lib/pc-panel), so no real fan is ever touched.
# Desktop: an nct6799 with two headers and Smart Fan IV points; notebooks: a Dell (pwm only),
# an ASUS (only full speed or automatic) and a ThinkPad that refuses writes.
# usage: tests/fand.sh path/to/pc-panel-fand
set -eu
FAND=$(realpath "${1:-bin/pc-panel-fand}")
command -v bwrap >/dev/null || { echo "fand test skipped: bwrap not installed"; exit 0; }
T=$(mktemp -d)
trap 'rm -rf "$T"' EXIT
H=$T/hwmon
mk() { mkdir -p "$(dirname "$1")"; printf '%s\n' "$2" > "$1"; chmod "${3:-644}" "$1"; }

# nct6799: processor sensor on temp7, two fans, BIOS automatic (5) with its own points
mk $H/hwmon0/name nct6799 444
mk $H/hwmon0/temp7_label "SMBUSMASTER 0" 444
mk $H/hwmon0/temp7_input 50000 444
for n in 1 2; do
  mk $H/hwmon0/fan${n}_input 1200 444
  mk $H/hwmon0/pwm$n 128; mk $H/hwmon0/pwm${n}_enable 5; mk $H/hwmon0/pwm${n}_temp_sel 2
  for p in 1 2 3 4 5; do mk $H/hwmon0/pwm${n}_auto_point${p}_temp $((p * 15000)); mk $H/hwmon0/pwm${n}_auto_point${p}_pwm $((p * 40)); done
done
mk $H/hwmon0/pwm3 255; mk $H/hwmon0/pwm3_enable 5          # header with nothing plugged in: skipped
# k10temp: the processor
mk $H/hwmon1/name k10temp 444
mk $H/hwmon1/temp1_label Tctl 444
mk $H/hwmon1/temp1_input 50000
# Dell notebook: pwm only
mk $H/hwmon2/name dell_smm 444
mk $H/hwmon2/fan1_input 2400 444
mk $H/hwmon2/pwm1 128
# ASUS notebook: pwm1_enable only (0 full speed, 2 automatic)
mk $H/hwmon3/name asus 444
mk $H/hwmon3/fan1_input 2800 444
mk $H/hwmon3/pwm1_enable 2
# ThinkPad without fan_control=1: sysfs shows it writable but every write fails (a read only
# bind stands in for the driver's EPERM)
mk $H/hwmon4/name thinkpad 444
mk $H/hwmon4/fan1_input 3000 444
mk $H/hwmon4/pwm1 0
mkdir -p $T/pci $T/var $T/run

cat > $T/steps.sh <<'EOF'
set -u
F=/sys/class/hwmon
fail=0
check() { got=$(cat "$1"); [ "$got" = "$2" ] && echo "ok   $1 = $2" || { echo "FAIL $1 = $got, expected $2"; fail=1; }; }
wait_status() { for i in $(seq 50); do grep -q "$1" /run/pc-panel-fans/status 2>/dev/null && return 0; sleep 0.1; done; echo "FAIL status never had: $1"; cat /run/pc-panel-fans/status; fail=1; }
printf '' > /var/lib/pc-panel/fans.conf
"$FAND" > /tmp/fand.log 2>&1 &
pid=$!
wait_status "version="
echo "--- channels"; grep '^ch' /run/pc-panel-fans/status | cut -f2,3,4
grep -q 'nct6799/pwm3' /run/pc-panel-fans/status && { echo "FAIL empty header listed"; fail=1; }
# nothing chosen: nothing touched
check $F/hwmon0/pwm1_enable 5
check $F/hwmon2/pwm1 128

echo "--- fixed, max, curve inside the chip, software curve, full speed only"
cat > /var/lib/pc-panel/fans.conf <<C
nct6799/pwm1=fixed:50
nct6799/pwm2=curve:balanced
dell_smm/pwm1=curve:30-20,60-60,80-100
asus/pwm1=max
C
wait_status "nct6799/pwm2.*curve:balanced"
sleep 0.3
check $F/hwmon0/pwm1_enable 1
check $F/hwmon0/pwm1 128
check $F/hwmon0/pwm2_enable 5
check $F/hwmon0/pwm2_temp_sel 7
check $F/hwmon0/pwm2_auto_point1_temp 40000
check $F/hwmon0/pwm2_auto_point4_pwm 255
check $F/hwmon0/pwm2_auto_point5_temp 90000
check $F/hwmon2/pwm1 120          # 50 C on 30-20,60-60: 47 %
check $F/hwmon3/pwm1_enable 0

echo "--- software curve follows the processor, down only 3 degrees later"
echo 75000 > $F/hwmon1/temp1_input; sleep 2.5
check $F/hwmon2/pwm1 230          # 75 C: 90 %
echo 73000 > $F/hwmon1/temp1_input; sleep 2.5
check $F/hwmon2/pwm1 230          # within the 3 degrees: stays
echo 40000 > $F/hwmon1/temp1_input; sleep 2.5
v=$(cat $F/hwmon2/pwm1)              # going down 5 % a step (one or two steps in 2.5 s)
[ "$v" = 217 ] || [ "$v" = 204 ] && echo "ok   stepping down, $v" || { echo "FAIL stepping down: $v"; fail=1; }
echo 95000 > $F/hwmon1/temp1_input; sleep 2.5
check $F/hwmon2/pwm1 255          # critical: 100 %

echo "--- broken lines are ignored, the ThinkPad refusal is reported"
cat > /var/lib/pc-panel/fans.conf <<C
nct6799/pwm1=fixed:abc
../../etc/passwd=max
thinkpad/pwm1=max
C
sleep 1
grep thinkpad /run/pc-panel-fans/status | cut -f2,5,8

echo "--- back to automatic puts the BIOS values back"
printf 'nct6799/pwm2=auto\n' > /var/lib/pc-panel/fans.conf
sleep 1
check $F/hwmon0/pwm1_enable 5
check $F/hwmon0/pwm1 128
check $F/hwmon0/pwm2_enable 5
check $F/hwmon0/pwm2_temp_sel 2
check $F/hwmon0/pwm2_auto_point1_temp 15000
check $F/hwmon0/pwm2_auto_point4_pwm 160
check $F/hwmon3/pwm1_enable 2

echo "--- stopping the service gives everything back"
printf 'all=max\n' > /var/lib/pc-panel/fans.conf
sleep 1
check $F/hwmon0/pwm2_enable 1
check $F/hwmon3/pwm1_enable 0
kill $pid; wait $pid
check $F/hwmon0/pwm1_enable 5
check $F/hwmon0/pwm2_enable 5
check $F/hwmon2/pwm1 128
check $F/hwmon3/pwm1_enable 2
[ -e /run/pc-panel-fans/status ] && { echo "FAIL status left behind"; fail=1; }
echo "--- log"; cat /tmp/fand.log
exit $fail
EOF

bwrap --unshare-user --uid 0 --gid 0 --unshare-pid --die-with-parent \
  --ro-bind / / --dev /dev --proc /proc --tmpfs /tmp \
  --bind "$H" /sys/class/hwmon --ro-bind "$H/hwmon4" /sys/class/hwmon/hwmon4 --bind "$T/pci" /sys/bus/pci/devices \
  --tmpfs /sys/class/thermal \
  --bind "$T/run" /run --dir /run/pc-panel-fans --bind "$T/var" /var/lib/pc-panel \
  --ro-bind "$FAND" /tmp/fand --ro-bind "$T/steps.sh" /tmp/steps.sh \
  --setenv FAND /tmp/fand \
  sh /tmp/steps.sh
