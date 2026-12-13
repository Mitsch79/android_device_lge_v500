# V500 early boot logo

The physical LineageOS 21 product starts this one-shot service as the graphics user at the init trigger, after ueventd coldboot. The normal Android ramdisk, SELinux mode and charger services keep their existing roles. The binary exits before drawing in charger, chargerlogo and recovery modes.

The Soong host tool checks the original indexed PNG. It builds a header containing its palette indices. The ARM renderer converts the checkerboard to black and the lettering to white, then averages groups of nine pixels. The 268 × 72 logo is centered at (600, 1600) on the 1200 × 1920 panel. Only those pixels vary from 100% to 15% and back over three seconds. No panel or backlight settings are changed.

The service observes the opening of /system/bin/bootanimation and exits without clearing the display. The init service state is an independent stop signal. The timeout limits the work if Android never starts bootanim.

For the host and ARM checks, set V500_LOGO_CC to the Android host clang executable and run `bash test.sh /path/to/empty/output` from this directory. The test needs GCC, libpng, the ARM hard-float sysroot and qemu-arm. It verifies the pixel hash of the approved tablet preview, the curve, the charger exclusions and the file notification.
