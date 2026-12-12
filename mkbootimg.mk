# BoardConfig.mk wählt diese Regeln für lineage_v500_product aus. Beide Ziele
# benutzen denselben Hook. Weitere Python-Schritte gehören in die Funktion
# postprocess_boot_image() in der unten genannten Datei.
ifdef INSTALLED_BOOTIMAGE_TARGET
v500_boot_hook := device/lge/v500/tools/postprocess-boot.py
# Wenn der Hook ein zweites Skript aufruft, die nächste Zeile aktivieren und
# den Dateinamen anpassen. v500_boot_hook bleibt der Pfad des Einstiegsskripts.
# v500_boot_script := device/lge/v500/tools/mein_skript.py
# Die mehrzeilige Android-Funktion bootimage-to-kernel liefert führende
# Leerzeichen. Innerhalb der Anführungszeichen von --kernel würden diese
# zum Dateinamen gehören. Deshalb den Pfad vor dem Aufruf bereinigen.
v500_boot_kernel := $(strip $(call bootimage-to-kernel,$(INSTALLED_BOOTIMAGE_TARGET)))

# $(1) ist der endgültige Ausgabepfad. mkbootimg schreibt zunächst in eine
# eindeutige Datei im selben Verzeichnis. So kann der Hook sie nach erfolgreicher
# Prüfung mit einem einzigen Umbenennen an ihren endgültigen Platz setzen.
# Der Shell-Trap entfernt bei einem Fehler die verbliebene temporäre Datei.
#
# Make reicht $$staged als $staged an die Shell weiter. Python bekommt der
# Reihe nach die Arbeitsdatei, das Ziel und die Partitionsgröße in Byte.
# Ein zusätzliches Skript bearbeitet ausschließlich die Arbeitsdatei.
define v500-build-bootimage
$(hide) mkdir -p "$(dir $(1))"
$(hide) set -e; \
    staged=$$(mktemp "$(1).XXXXXXXX"); \
    trap 'rm -f "$$staged"' EXIT; \
    $(MKBOOTIMG) --kernel "$(v500_boot_kernel)" $(INTERNAL_BOOTIMAGE_ARGS) \
        $(INTERNAL_MKBOOTIMG_VERSION_ARGS) $(BOARD_MKBOOTIMG_ARGS) --output "$$staged"; \
    python3 "$(v500_boot_hook)" "$$staged" "$(1)" $(BOARD_BOOTIMAGE_PARTITION_SIZE)
endef

# Make erkennt einen Aufruf aus Python nicht selbst als Abhängigkeit.
# Für das Beispiel oben in der folgenden Liste und bei bootimage-nodeps
# jeweils $(v500_boot_script) hinter $(v500_boot_hook) anfügen. So löst
# auch eine Änderung allein am Zusatzskript den Neubau von boot.img aus.
$(INSTALLED_BOOTIMAGE_TARGET): $(MKBOOTIMG) $(v500_boot_kernel) $(INTERNAL_BOOTIMAGE_FILES) \
        $(BOOTIMAGE_EXTRA_DEPS) $(v500_boot_hook)
	$(call pretty,"Target boot image: $@")
	$(call v500-build-bootimage,$@)

# bootimage-nodeps packt vorhandene Eingaben neu. Seine Werkzeuge und Skripte
# müssen verfügbar sein, auch wenn Kernel und Ramdisk nicht neu gebaut werden.
.PHONY: bootimage-nodeps
bootimage-nodeps: $(MKBOOTIMG) $(v500_boot_hook)
	$(call v500-build-bootimage,$(INSTALLED_BOOTIMAGE_TARGET))
endif
