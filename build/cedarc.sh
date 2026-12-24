#!/bin/sh
# Runs inside the build container: the H700's video engine libraries, into build/out/cedar-h700. BaseOS has the kernel
# driver but not these. The open parts of CedarC 1.2 are compiled here; the closed ones (libVE, the engine, H.264,
# HEVC) are copied.
set -e
S=/w/deps/cedarc; B=$S/library/aarch64-linux-gnu; O=/w/build/out/cedar-h700
rm -rf $O && mkdir -p $O
CC="aarch64-linux-gnu-gcc -O2 -fPIC -shared -w -Werror=implicit-function-declaration -Werror=int-conversion -Werror=incompatible-pointer-types
  -fstack-protector-strong -Wl,-z,relro,-z,now -D_GNU_SOURCE -fcommon
  -DCONF_KERNEL_VERSION_4_9 -DCONF_MALI_GPU -DCONF_USE_IOMMU -DCONF_KERN_BITWIDE=64 -DCONF_AFBC_ENABLE -DCONF_HIGH_DYNAMIC_RANGE_ENABLE
  -DCONFIG_VE_IPC_ENABLE -DCONF_VP9_DEC=2 -DGPU_ALIGN_STRIDE=32 -DCONF_PIE_AND_NEWER
  -I$S -I$S/include -I$S/base/include -I$S/ve/include -I$S/vdecoder -I$S/vdecoder/include -I$S/memory"
cd $S/base
$CC CdcSysinfo.c CdcMessageQueue.c CdcIonUtil.c CdcMalloc.c CdcLog.c cdcIniparser/*.c -Wl,-soname,libcdc_base.so -o $O/libcdc_base.so -lpthread -lrt
rm -rf /tmp/memory && cp -r $S/memory /tmp/memory && cd /tmp/memory   # deps/cedarc stays as fetched
python3 -I /w/build/cedar-ion.py ionMemory/ionAlloc.c
$CC -I/tmp/memory memoryAdapter.c ionMemory/ionAlloc.c -Wl,-soname,libMemAdapter.so,--allow-shlib-undefined -o $O/libMemAdapter.so -L$O -L$B -lcdc_base -lVE
cd $S/vdecoder
echo 'const int kino_cedarc_12 = 1;   /* tells src/cedar/cedardec.c which struct layout this is */' > /tmp/mark.c
$CC /tmp/mark.c fbm.c pixel_format.c vdecoder.c sbm/*.c -Wl,-soname,libvdecoder.so,--allow-shlib-undefined -o $O/libvdecoder.so \
  -L$O -L$B -lcdc_base -lMemAdapter -lVE -lvideoengine -ldl -lpthread
for l in VE videoengine awh264 awh265 cwrapper logwrapper; do cp $B/lib$l.so $O/; done
aarch64-linux-gnu-strip $O/libcdc_base.so $O/libMemAdapter.so $O/libvdecoder.so
chmod 755 $O/*.so
