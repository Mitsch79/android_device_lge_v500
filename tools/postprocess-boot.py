#!/usr/bin/env python3
"""Finish a freshly packed V500 boot image before it enters the ROM."""

import argparse
from pathlib import Path


def postprocess_boot_image(image: Path) -> None:
    """Apply device-specific changes to this temporary image in place."""
    # Hier treffen der Android-Build (mkbootimg.mk) und der separate
    # Kernel-Packer (Kernels/pack-v500-boot.sh) zusammen. Ohne zusätzlichen
    # Schritt bleibt der Inhalt der Arbeitsdatei unverändert.
    #
    # Beispiel für ein zweites Python-Skript im selben tools-Verzeichnis.
    # Lege mein_skript.py dort ab und aktiviere diese vier Zeilen.
    #
    # import subprocess
    # import sys
    # script = Path(__file__).with_name("mein_skript.py")
    # subprocess.run([sys.executable, str(script), str(image)], check=True)
    #
    # __file__ bestimmt den Pfad unabhängig vom Arbeitsverzeichnis des Builds.
    # sys.executable verwendet denselben Python-Interpreter wie der Hook.
    # In mein_skript.py ist sys.argv[1] der Pfad zur Arbeitsdatei. Lies sie
    # dort mit Path(sys.argv[1]) und schreibe das Ergebnis an denselben Pfad
    # zurück. mkbootimg.mk hängt an den Dateinamen zufällige Zeichen an.
    # check=True lässt einen Fehler des Skripts den Build abbrechen, bevor
    # main() die Arbeitsdatei als fertiges Bootimage übernimmt.
    #
    # Ergänze das Zusatzskript auch bei beiden Zielen in mkbootimg.mk als
    # Abhängigkeit, damit der inkrementelle Build Änderungen daran erkennt.


def main() -> None:
    # Beide Aufrufer liefern die Argumente in derselben Reihenfolge und
    # räumen eine bei Fehlern übrig gebliebene Arbeitsdatei selbst auf.
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("staged", type=Path, help="temporary image consumed on success")
    parser.add_argument("output", type=Path, help="final product boot.img")
    parser.add_argument("partition_size", type=int, help="boot partition size in bytes")
    args = parser.parse_args()

    # Die Nachbehandlung kann die Länge ändern. Erst danach prüfen, ob das
    # Ergebnis mindestens ein Byte enthält und in die Bootpartition passt.
    postprocess_boot_image(args.staged)
    size = args.staged.stat().st_size
    if not 0 < size <= args.partition_size:
        parser.exit(1, f"V500 boot image is {size} bytes; expected 1 to {args.partition_size}\n")

    # Beide Aufrufer legen die Arbeitsdatei im Dateisystem des Ziels an.
    # Nach dem Setzen der Leserechte ersetzt replace() das Ziel atomar.
    # Bei einem Skript- oder Größenfehler erreicht der Hook diesen Schritt nie.
    args.staged.chmod(0o644)
    args.staged.replace(args.output)


if __name__ == "__main__":
    main()
