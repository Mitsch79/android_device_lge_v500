PRODUCT_SOONG_NAMESPACES += external/v4l2_codec2

PRODUCT_PACKAGES += \
    android.hardware.media.c2@1.2-service-v4l2 \
    libc2plugin_store

PRODUCT_VENDOR_PROPERTIES += \
    debug.stagefright.c2-poolmask=0xf50000 \
    ro.vendor.v4l2_codec2.decode_concurrent_instances=4 \
    ro.vendor.v4l2_codec2.encode_concurrent_instances=4

PRODUCT_COPY_FILES += \
    device/lge/v500/vidc/media_codecs_c2.xml:$(TARGET_COPY_OUT_VENDOR)/etc/media_codecs_c2.xml \
    device/lge/v500/vidc/codec2-arm.policy:$(TARGET_COPY_OUT_VENDOR)/etc/seccomp_policy/android.hardware.media.c2-extended-seccomp_policy \
    device/lge/v500/vidc/ueventd.v500_vidc.rc:$(TARGET_COPY_OUT_VENDOR)/etc/ueventd.rc \
    device/lge/v500/sensors/ueventd.v500_sensors.rc:$(TARGET_COPY_OUT_VENDOR)/etc/ueventd.v500_sensors.rc

ifeq ($(V500_ENABLE_CAMERA),true)
PRODUCT_COPY_FILES += \
    device/lge/v500/vidc/media_profiles_V1_0.xml:$(TARGET_COPY_OUT_VENDOR)/etc/media_profiles_V1_0.xml
endif
