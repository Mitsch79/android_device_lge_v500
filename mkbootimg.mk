ifdef INSTALLED_BOOTIMAGE_TARGET
v500_boot_hook := device/lge/v500/tools/postprocess-boot.py
v500_boot_kernel := $(call bootimage-to-kernel,$(INSTALLED_BOOTIMAGE_TARGET))

define v500-build-bootimage
$(hide) mkdir -p "$(dir $(1))"
$(hide) set -e; \
    staged=$$(mktemp "$(1).XXXXXXXX"); \
    trap 'rm -f "$$staged"' EXIT; \
    $(MKBOOTIMG) --kernel "$(v500_boot_kernel)" $(INTERNAL_BOOTIMAGE_ARGS) \
        $(INTERNAL_MKBOOTIMG_VERSION_ARGS) $(BOARD_MKBOOTIMG_ARGS) --output "$$staged"; \
    python3 "$(v500_boot_hook)" "$$staged" "$(1)" $(BOARD_BOOTIMAGE_PARTITION_SIZE)
endef

$(INSTALLED_BOOTIMAGE_TARGET): $(MKBOOTIMG) $(v500_boot_kernel) $(INTERNAL_BOOTIMAGE_FILES) \
        $(BOOTIMAGE_EXTRA_DEPS) $(v500_boot_hook)
	$(call pretty,"Target boot image: $@")
	$(call v500-build-bootimage,$@)

.PHONY: bootimage-nodeps
bootimage-nodeps: $(MKBOOTIMG) $(v500_boot_hook)
	$(call v500-build-bootimage,$(INSTALLED_BOOTIMAGE_TARGET))
endif
