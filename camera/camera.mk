PRODUCT_PACKAGES += \
    Aperture \
    android.hardware.camera.provider-V1-external-service
PRODUCT_COPY_FILES += \
    device/lge/v500/camera/external_camera_config.xml:$(TARGET_COPY_OUT_VENDOR)/etc/external_camera_config.xml \
    frameworks/native/data/etc/android.hardware.camera.front.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.camera.front.xml

ifneq ($(V500_ENABLE_VIDC),true)
PRODUCT_COPY_FILES += \
    device/lge/v500/camera/ueventd.v500_camera.rc:$(TARGET_COPY_OUT_VENDOR)/etc/ueventd.rc \
    device/lge/v500/sensors/ueventd.v500_sensors.rc:$(TARGET_COPY_OUT_VENDOR)/etc/ueventd.v500_sensors.rc
endif
