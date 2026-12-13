$(call inherit-product, device/lge/v500/lineage_v500.mk)

PRODUCT_NAME := lineage_v500_product
PRODUCT_DEVICE := v500
PRODUCT_BUILD_BOOT_IMAGE := true
PRODUCT_BUILD_VENDOR_IMAGE := false

# Physical eMMC product only. Leave the loop-backed bring-up image alone.
PRODUCT_PACKAGES += v500-bootlogo
SYSTEM_EXT_PRIVATE_SEPOLICY_DIRS += device/lge/v500/bootlogo/sepolicy
