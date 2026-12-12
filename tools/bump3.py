#!/usr/bin/env python3

import os
import struct
import sys

usage = """\
Usage: open_bump.py "<image_file>" "<output_image>"
  image_file        - <required> path to the image file to bump
  output_image      - <optional> path to output the bumped file to (defaults to <image_file>_bumped.img\
"""

# Python 3: als bytes statt als Hex-String, damit direkt mit Binärdaten verglichen werden kann
lg_magic = bytes.fromhex("41a9e467744d1d1ba429f2ecea655279")


def bumped(image_data):
    tail = image_data[-1024:]
    return tail.endswith(lg_magic) or tail.startswith(lg_magic)


def read_le32(f_img, offset):
    """Liest einen vorzeichenlosen 32-Bit-Wert (little endian) ab 'offset'."""
    f_img.seek(offset, 0)
    return struct.unpack('<I', f_img.read(4))[0]


def get_page_size(image_name):
    with open(image_name, 'rb') as f_img:
        return read_le32(f_img, 36)


def get_size_from_kernel(f_image, page_size, seek_size):
    return (read_le32(f_image, seek_size) // page_size) * page_size


def pad_image(image_name):
    page_size = get_page_size(image_name)
    image_size = os.path.getsize(image_name)
    num_pages = image_size // page_size

    with open(image_name, 'a+b') as f_image:
        paged_kernel_size = get_size_from_kernel(f_image, page_size, 8)
        paged_ramdisk_size = get_size_from_kernel(f_image, page_size, 16)
        paged_second_size = get_size_from_kernel(f_image, page_size, 24)
        if paged_second_size <= 0:
            paged_second_size = 0
        paged_dt_size = get_size_from_kernel(f_image, page_size, 40)
        if paged_dt_size <= 0:
            paged_dt_size = 0
        calculated_size = page_size + paged_kernel_size + paged_ramdisk_size + paged_second_size + paged_dt_size

        if calculated_size > image_size:
            print("Invalid image: %s: calculated size greater than actual size" % image_name)
            sys.exit(1)
        if image_size > calculated_size:
            difference = image_size - calculated_size
            if difference not in [page_size, page_size * 2]:
                if difference not in [1024, page_size + 1024, 2 * page_size + 1024]:
                    print("Image already padded. Attempting to remove padding...")
                    print("Beware: this may invalidate your image.")
                    i = num_pages - 1
                    f_image.seek(0, 0)
                    while i >= 0:
                        f_image.seek(page_size * i, 0)
                        data = f_image.read(page_size)
                        data = data.split(b'\x00')[0]
                        if not data:
                            f_image.truncate(page_size * i)
                            i -= 1
                        else:
                            break
                else:
                    print("%s: Image already patched. Bailing out" % image_name)
                    sys.exit(1)


def finish(out_image):
    print("bumped image: %s" % out_image)
    sys.exit(0)


def main(in_image, out_image):
    with open(in_image, 'rb') as f_in:
        d_in_image = f_in.read()
    with open(out_image, 'wb') as f_out:
        f_out.write(d_in_image)
    if bumped(d_in_image):
        print("Image already bumped")
        finish(out_image)
    pad_image(out_image)
    with open(out_image, 'a+b') as f_out_image:
        f_out_image.write(lg_magic)
    finish(out_image)


def cli():
    if len(sys.argv) < 2:
        print(usage)
        sys.exit(1)
    if sys.argv[1] in ["-h", "--help", "help"]:
        print(usage)
        sys.exit(0)
    image_name = sys.argv[1]
    if not os.path.isfile(image_name):
        print("file not found: %s" % image_name)
        sys.exit(1)
    if len(sys.argv) >= 3:
        out_image = sys.argv[2]
    else:
        out_split = os.path.splitext(image_name)
        out_image = out_split[0] + "_bumped" + out_split[1]
    main(image_name, out_image)


if __name__ == '__main__':
    cli()