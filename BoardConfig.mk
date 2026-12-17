TARGET_ARCH := arm
TARGET_ARCH_VARIANT := armv7-a-neon
TARGET_CPU_VARIANT := cortex-a9
TARGET_CPU_ABI := armeabi-v7a
TARGET_CPU_ABI2 := armeabi
TARGET_BOARD_PLATFORM := v500
TARGET_INIT_VENDOR_LIB := libinit_v500
TARGET_NO_BOOTLOADER := true
TARGET_NO_RECOVERY := true

BOARD_SYSTEMIMAGE_FILE_SYSTEM_TYPE := ext4
ifeq ($(TARGET_PRODUCT),lineage_v500_product)
BOARD_WPA_SUPPLICANT_DRIVER := NL80211
WPA_SUPPLICANT_VERSION := VER_0_8_X
WIFI_HIDL_UNIFIED_SUPPLICANT_SERVICE_RC_ENTRY := true
TARGET_KERNEL_SOURCE := kernel/lge/v500
TARGET_KERNEL_CONFIG := v500_defconfig
TARGET_KERNEL_NO_GCC := true
TARGET_KERNEL_CLANG_VERSION := r487747c
# Use the pinned Android Common Kernel commit time for the V500 kernel banner.
TARGET_KERNEL_ADDITIONAL_FLAGS += KBUILD_BUILD_VERSION=1 KBUILD_BUILD_TIMESTAMP=2026-11-17T19:42:40Z
BOARD_KERNEL_IMAGE_NAME := zImage-dtb
BOARD_KERNEL_BASE := 0x80200000
BOARD_KERNEL_PAGESIZE := 2048
BOARD_MKBOOTIMG_ARGS := --header_version 0 --kernel_offset 0x00008000 --ramdisk_offset 0x04000000
# Für lineage_v500_product übernimmt mkbootimg.mk das Packen und ruft danach
# tools/postprocess-boot.py auf. Die Größenprüfung gilt für das bearbeitete
# Abbild einschließlich aller Ergänzungen. Die Bootpartition fasst 24 MiB.
BOARD_BOOTIMAGE_PARTITION_SIZE := 25165824
BOARD_CUSTOM_BOOTIMG_MK := device/lge/v500/mkbootimg.mk
# Das Target-Files-Paket soll die fertige boot.img übernehmen. Beim erneuten
# Packen aus Kernel und Ramdisk gingen Änderungen des Python-Hooks verloren.
BOARD_COPY_BOOT_IMAGE_TO_TARGET_FILES := true
BOARD_SYSTEMIMAGE_PARTITION_SIZE := 2248146944
TARGET_COPY_OUT_VENDOR := system/vendor
BOARD_KERNEL_CMDLINE := androidboot.hardware=v500 androidboot.v500_gpu=1 clk_ignore_unused vmalloc=400M
BOARD_KERNEL_CMDLINE += console=null androidboot.console=ttynull
# Keep the framebuffer clear of the VT cursor before Android takes over.
BOARD_KERNEL_CMDLINE += vt.global_cursor_default=0
BOARD_KERNEL_CMDLINE += qcom_rpm_regulator.v500_sleep_shadow=1 v500.secondary_collapse=0xe v500.legacy_mpm=arm
BOARD_KERNEL_CMDLINE += qcom_rpm.v500_write_witness=1 qcom_rpm.v500_noirq=1 qcom_rpm.v500_hsfs=1
# During bring-up, collect AVCs while testing the complete hardware stack.
# Remove this override for the final enforcing validation on all four tablets.
ifneq ($(filter eng userdebug,$(TARGET_BUILD_VARIANT)),)
BOARD_KERNEL_CMDLINE += androidboot.selinux=permissive
endif
else
TARGET_NO_KERNEL := true
BOARD_SYSTEMIMAGE_PARTITION_SIZE := 2147483648
BOARD_VENDORIMAGE_FILE_SYSTEM_TYPE := ext4
BOARD_VENDORIMAGE_PARTITION_SIZE := 402653184
TARGET_COPY_OUT_VENDOR := vendor
endif
BOARD_VNDK_VERSION := current
# Mesa lives in vendor/lge/v500/mesa3d and builds with the platform.
BOARD_MESA3D_USES_MESON_BUILD := true
BOARD_MESA3D_GALLIUM_DRIVERS := swrast freedreno
BOARD_MESA3D_FORCE_SOFTPIPE := true
TARGET_USES_MKE2FS := true
BOARD_RAMDISK_USE_LZ4 := false
BOARD_AVB_ENABLE := false

BOARD_SEPOLICY_DIRS += device/lge/v500/sepolicy
ifeq ($(TARGET_PRODUCT),lineage_v500_product)
BOARD_VENDOR_SEPOLICY_DIRS += device/lge/v500/sepolicy-emmc
else
BOARD_VENDOR_SEPOLICY_DIRS += device/lge/v500/sepolicy-loop
endif
BOARD_VENDOR_SEPOLICY_DIRS += vendor/lge/v500/sepolicy
DEVICE_MANIFEST_FILE := device/lge/v500/manifest.xml
# LOS21 starts at FCM 5. Keep the two legacy HIDL services local to V500.
DEVICE_FRAMEWORK_COMPATIBILITY_MATRIX_FILE += device/lge/v500/framework_compatibility_matrix.xml

ifeq ($(TARGET_PRODUCT),lineage_v500_product)
BOARD_VENDOR_SEPOLICY_DIRS += device/lge/v500/gnss/sepolicy device/lge/v500/gss/sepolicy device/lge/v500/riva/sepolicy device/lge/v500/vidc/sepolicy
DEVICE_MANIFEST_FILE += device/lge/v500/camera/manifest.xml
endif
