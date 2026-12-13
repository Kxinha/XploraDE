#!/bin/bash
# 4.3 real boot test in a throwaway KVM VM (official Arch cloud image, sha256 checked):
# virtio-gpu DRM, real greetd, real PAM. Host untouched; results in tests/out/vm/.
set -e
TOP=$(cd "$(dirname "$0")/.." && pwd); CACHE=~/.cache/xde-vm; OUT=$TOP/tests/out/vm
IMG=Arch-Linux-x86_64-cloudimg.qcow2; A=https://geo.mirror.pkgbuild.com/images/latest
mkdir -p $CACHE $OUT; rm -f $OUT/*
cd $CACHE; curl -fsSL -o arch.SHA256 $A/$IMG.SHA256
sha256sum --quiet -c arch.SHA256 2>/dev/null || { curl -fsSL -o $IMG $A/$IMG; sha256sum --quiet -c arch.SHA256; }
W=$(mktemp -d /tmp/xde-vm.XXXX); trap 'kill $(jobs -p) 2>/dev/null; rm -rf $W' EXIT
qemu-img create -q -f qcow2 -F qcow2 -b $CACHE/$IMG $W/os.qcow2 12G
PORT=$(python3 -c 'import socket; s=socket.socket(); s.bind(("127.0.0.1",0)); print(s.getsockname()[1])')
mkdir -p $W/www/seed $W/www/files
cp $TOP/tests/vm/root.sh $W/www/files/; cp $(ls $TOP/packaging/out/xplora-de-*.pkg.tar.zst | tail -1) $W/www/files/xde.pkg.tar.zst
printf 'instance-id: xde-%s\nlocal-hostname: xdetest\n' $(date +%s) > $W/www/seed/meta-data; : > $W/www/seed/vendor-data
cat > $W/www/seed/user-data <<U
#cloud-config
users:
  - name: tester
    uid: 1000
    shell: /bin/bash
runcmd:
  - [bash, -c, "curl -fsS -o /root/r.sh http://10.0.2.2:$PORT/files/root.sh && bash /root/r.sh http://10.0.2.2:$PORT setup"]
U
python3 -I $TOP/tests/vm/server.py $W/www $OUT $PORT &
timeout ${VMTIME:-1500} qemu-system-x86_64 -enable-kvm -cpu host -smp 4 -m 3072 -display none \
  -device virtio-vga -drive file=$W/os.qcow2,if=virtio -nic user,model=virtio-net-pci \
  -smbios type=1,serial=ds="nocloud;s=http://10.0.2.2:$PORT/seed/" \
  -monitor unix:$W/mon,server,nowait -serial file:$OUT/console.log || echo "qemu exit $?"
grep -E "PASS|FAIL|PSS" $OUT/vm.log 2>/dev/null; grep -c PASS $OUT/vm.log; ! grep -q FAIL $OUT/vm.log
