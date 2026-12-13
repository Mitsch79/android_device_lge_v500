// SPDX-License-Identifier: GPL-2.0-only
// Build time only. Copy the original indexed raster without filtering or scaling.
#include <png.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int main(int argc, char **argv)
{
	static unsigned char indices[272][920];
	static const unsigned char expected[][3] = {
		{230,230,230}, {61,220,132}, {0,0,0}, {255,255,255},
		{241,238,240}, {248,248,248}, {199,214,205}, {54,54,54},
		{99,99,99}, {40,218,120}, {174,178,175}, {137,137,137},
	};
	png_image im = { .version = PNG_IMAGE_VERSION };
	unsigned char palette[256][3];
	unsigned count[2][12] = {{0}};
	FILE *out;
	if (argc != 3 || !png_image_begin_read_from_file(&im, argv[1]))
		return 1;
	if (im.width != 920 || im.height != 272 || im.format != PNG_FORMAT_RGB_COLORMAP ||
	    im.colormap_entries != 12 ||
	    !png_image_finish_read(&im, NULL, indices, 0, palette) ||
	    memcmp(palette, expected, sizeof(expected))) {
		fprintf(stderr, "Unexpected input palette or dimensions: %s\n", im.message);
		png_image_free(&im);
		return 1;
	}
	png_image_free(&im);
	for (int y = 0; y < 272; y++)
		for (int x = 0; x < 920; x++) {
			unsigned char c = indices[y][x];
			if (c >= 12)
				return 1;
			count[x >= 630][c]++;
		}
	for (int i = 0; i < 12; i++)
		printf("index %d: text %u icon %u\n", i, count[0][i], count[1][i]);
	out = fopen(argv[2], "wb");
	if (!out)
		return 1;
	fputs("static const unsigned char artwork[272][920] = {\n", out);
	for (int y = 0; y < 272; ++y) {
		fputs("{", out);
		for (int x = 0; x < 920; ++x)
			fprintf(out, "%u,", indices[y][x]);
		fputs("},\n", out);
	}
	fputs("};\n", out);
	return ferror(out) || fclose(out) != 0;
}
