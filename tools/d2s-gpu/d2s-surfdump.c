/*
 * d2s-surfdump: write the pixels of live IOSurfaces to files, to see whether
 * a broken picture (stripes, noise) is already in the surface its producer
 * filled, or only appears later, when it is composited.
 *
 *   d2s-surfdump [-o DIR] [-m MAXDIM] [-b MAXBYTES] [ID ...]
 *
 * With no ID it tries every id the d2s kernel hands out (1..4096). Every
 * surface found is listed on stdout (id, size, pixel format, bytes a row,
 * planes). Surfaces whose width and height are both at most MAXDIM (default
 * 512) and that are at most MAXBYTES (default 4 MiB) are also written to DIR
 * (default /private/var/tmp/surfdump):
 *
 *   ID-WxH-FOURCC-bprN.raw   the bytes as they are in memory (plane 0, then
 *                            the others as ID-...-pK.raw)
 *   ID-WxH.ppm               colour, for a 4 byte format taken as BGRA
 *   ID-WxH-a.pgm             its alpha
 *   ID-WxH-l.pgm             a 1 byte format, as grey
 *
 * Read-only: the surfaces are locked for reading and left as they were.
 * Built for iOS arm64 by the macOS CI runner (tools/d2s-gpu/build.sh).
 */
#include <IOSurface/IOSurfaceRef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define MAX_ID 4096

static void
fourcc(uint32_t f, char out[5])
{
	for (int i = 0; i < 4; i++) {
		uint8_t c = (uint8_t)(f >> (24 - 8 * i));
		out[i] = (c >= 32 && c < 127) ? (char)c : '_';
	}
	out[4] = 0;
}

static void
write_raw(const char *path, const uint8_t *p, size_t n)
{
	FILE *f = fopen(path, "wb");
	if (f == NULL) {
		return;
	}
	fwrite(p, 1, n, f);
	fclose(f);
}

static void
write_ppm_pgm(const char *dir, uint32_t id, size_t w, size_t h, size_t bpr, size_t bpe, const uint8_t *base)
{
	char path[256];
	if (bpe == 4) {
		snprintf(path, sizeof(path), "%s/%u-%zux%zu.ppm", dir, id, w, h);
		FILE *c = fopen(path, "wb");
		snprintf(path, sizeof(path), "%s/%u-%zux%zu-a.pgm", dir, id, w, h);
		FILE *a = fopen(path, "wb");
		if (c != NULL) {
			fprintf(c, "P6\n%zu %zu\n255\n", w, h);
		}
		if (a != NULL) {
			fprintf(a, "P5\n%zu %zu\n255\n", w, h);
		}
		for (size_t y = 0; y < h; y++) {
			const uint8_t *row = base + y * bpr;
			for (size_t x = 0; x < w; x++) {
				const uint8_t *q = row + x * 4;
				if (c != NULL) {
					uint8_t rgb[3] = { q[2], q[1], q[0] };
					fwrite(rgb, 1, 3, c);
				}
				if (a != NULL) {
					fputc(q[3], a);
				}
			}
		}
		if (c != NULL) {
			fclose(c);
		}
		if (a != NULL) {
			fclose(a);
		}
	} else if (bpe == 1) {
		snprintf(path, sizeof(path), "%s/%u-%zux%zu-l.pgm", dir, id, w, h);
		FILE *g = fopen(path, "wb");
		if (g == NULL) {
			return;
		}
		fprintf(g, "P5\n%zu %zu\n255\n", w, h);
		for (size_t y = 0; y < h; y++) {
			fwrite(base + y * bpr, 1, w, g);
		}
		fclose(g);
	}
}

static void
dump_one(uint32_t id, const char *dir, size_t maxdim, size_t maxbytes)
{
	IOSurfaceRef s = IOSurfaceLookup(id);
	if (s == NULL) {
		return;
	}
	size_t w = IOSurfaceGetWidth(s), h = IOSurfaceGetHeight(s);
	size_t bpr = IOSurfaceGetBytesPerRow(s), bpe = IOSurfaceGetBytesPerElement(s);
	size_t planes = IOSurfaceGetPlaneCount(s), alloc = IOSurfaceGetAllocSize(s);
	uint32_t fmt = IOSurfaceGetPixelFormat(s);
	char fc[5];
	fourcc(fmt, fc);
	printf("id %u: %zux%zu fmt %08x '%s' bpe %zu bpr %zu planes %zu alloc %zu", id, w, h, fmt, fc, bpe, bpr, planes, alloc);
	if (w > maxdim || h > maxdim || alloc > maxbytes || alloc == 0) {
		printf(" (not written)\n");
		CFRelease(s);
		return;
	}
	if (IOSurfaceLock(s, kIOSurfaceLockReadOnly, NULL) != 0) {
		printf(" (lock failed)\n");
		CFRelease(s);
		return;
	}
	char path[256];
	if (planes == 0) {
		const uint8_t *base = (const uint8_t *)IOSurfaceGetBaseAddress(s);
		if (base != NULL) {
			snprintf(path, sizeof(path), "%s/%u-%zux%zu-%s-bpr%zu.raw", dir, id, w, h, fc, bpr);
			write_raw(path, base, bpr * h);
			write_ppm_pgm(dir, id, w, h, bpr, bpe, base);
			printf(" written");
		}
	} else {
		for (size_t p = 0; p < planes; p++) {
			const uint8_t *base = (const uint8_t *)IOSurfaceGetBaseAddressOfPlane(s, p);
			size_t pbpr = IOSurfaceGetBytesPerRowOfPlane(s, p), ph = IOSurfaceGetHeightOfPlane(s, p);
			if (base != NULL) {
				snprintf(path, sizeof(path), "%s/%u-%zux%zu-%s-p%zu-bpr%zu.raw", dir, id, w, h, fc, p, pbpr);
				write_raw(path, base, pbpr * ph);
			}
		}
		printf(" written (planes)");
	}
	printf("\n");
	IOSurfaceUnlock(s, kIOSurfaceLockReadOnly, NULL);
	CFRelease(s);
}

int
main(int argc, char **argv)
{
	const char *dir = "/private/var/tmp/surfdump";
	size_t maxdim = 512, maxbytes = 4u << 20;
	uint32_t ids[MAX_ID];
	size_t nids = 0;
	for (int i = 1; i < argc; i++) {
		if (strcmp(argv[i], "-o") == 0 && i + 1 < argc) {
			dir = argv[++i];
		} else if (strcmp(argv[i], "-m") == 0 && i + 1 < argc) {
			maxdim = (size_t)strtoul(argv[++i], NULL, 0);
		} else if (strcmp(argv[i], "-b") == 0 && i + 1 < argc) {
			maxbytes = (size_t)strtoul(argv[++i], NULL, 0);
		} else if (nids < MAX_ID) {
			ids[nids++] = (uint32_t)strtoul(argv[i], NULL, 0);
		}
	}
	mkdir(dir, 0777);
	if (nids == 0) {
		for (uint32_t id = 1; id <= MAX_ID; id++) {
			dump_one(id, dir, maxdim, maxbytes);
		}
	} else {
		for (size_t i = 0; i < nids; i++) {
			dump_one(ids[i], dir, maxdim, maxbytes);
		}
	}
	return 0;
}
