PRODUCT_PACKAGES += android.hardware.sensors-service.v500
PRODUCT_PACKAGE_OVERLAYS += device/lge/v500/sensors/overlay
ifeq ($(filter true,$(V500_ENABLE_VIDC) $(V500_ENABLE_CAMERA)),)
PRODUCT_COPY_FILES += device/lge/v500/sensors/ueventd.v500_sensors.rc:$(TARGET_COPY_OUT_VENDOR)/etc/ueventd.rc
endif
PRODUCT_COPY_FILES += \
    frameworks/native/data/etc/android.hardware.sensor.accelerometer.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.sensor.accelerometer.xml \
    frameworks/native/data/etc/android.hardware.sensor.compass.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.sensor.compass.xml \
    frameworks/native/data/etc/android.hardware.sensor.gyroscope.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.sensor.gyroscope.xml \
    frameworks/native/data/etc/android.hardware.sensor.light.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.sensor.light.xml
