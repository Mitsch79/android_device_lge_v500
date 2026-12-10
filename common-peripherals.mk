PRODUCT_PACKAGES += android.hardware.power-service.v500 android.hardware.gnss-service.v500 android.hardware.location.gps.prebuilt.xml v500-gss-rfs v500-riva-start
V500_ENABLE_VIDC := true
V500_ENABLE_CAMERA := true
include device/lge/v500/sensors/sensors.mk
include device/lge/v500/vidc/vidc.mk
include device/lge/v500/camera/camera.mk
# WCN3660 uses the kernel's nl80211 and Linux HCI interfaces.
PRODUCT_PACKAGES += \
    wpa_supplicant \
    android.hardware.bluetooth-service.default

# WCN3660 predates Android's LE vendor capability command.
PRODUCT_VENDOR_PROPERTIES += \
    bluetooth.core.le.vendor_capabilities.enabled=false \
    bluetooth.profile.a2dp.source.enabled=false \
    bluetooth.profile.avrcp.target.enabled=false \
    bluetooth.profile.gatt.enabled=true \
    bluetooth.profile.hfp.ag.enabled=false \
    bluetooth.profile.hid.host.enabled=false \
    bluetooth.profile.opp.enabled=false \
    bluetooth.profile.pan.nap.enabled=false \
    bluetooth.profile.pan.panu.enabled=false

# Primary audio service and the software Bluetooth transport.
PRODUCT_PACKAGES += \
    android.hardware.audio.service \
    android.hardware.audio@6.0-impl:32 \
    android.hardware.audio.effect@6.0-impl:32 \
    audio.r_submix.default \
    android.hardware.bluetooth.audio-impl \
    audio.bluetooth.default

PRODUCT_PACKAGES += audio.primary.v500
PRODUCT_VENDOR_PROPERTIES += ro.hardware.audio.primary=v500
DEVICE_PACKAGE_OVERLAYS += device/lge/v500/audio/overlay
PRODUCT_COPY_FILES += device/lge/v500/wifi/wpa_supplicant.conf:$(TARGET_COPY_OUT_VENDOR)/etc/wifi/wpa_supplicant.conf
PRODUCT_COPY_FILES += frameworks/av/services/audiopolicy/config/bluetooth_audio_policy_configuration.xml:$(TARGET_COPY_OUT_VENDOR)/etc/bluetooth_audio_policy_configuration.xml
PRODUCT_COPY_FILES += frameworks/native/data/etc/android.hardware.wifi.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.wifi.xml
PRODUCT_COPY_FILES += frameworks/native/data/etc/android.hardware.bluetooth.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.bluetooth.xml
PRODUCT_COPY_FILES += frameworks/native/data/etc/android.hardware.bluetooth_le.xml:$(TARGET_COPY_OUT_VENDOR)/etc/permissions/android.hardware.bluetooth_le.xml
