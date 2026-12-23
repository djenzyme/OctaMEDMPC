/*
 * amiga-files extract <disk.adf> <folder>   unpack an AmigaDOS (OFS/FFS) disk; never overwrites a file
 * amiga-files disk <folder>                 print the first .adf in it that holds a program called OctaMED
 * amiga-files rom <folder>                  print the best Kickstart ROM in it
 *
 * No libraries. Part of OctaMEDMPC, GPLv3 or later.
 */
#include <dirent.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

enum { BLOCK = 512, BLOCKS = 1760, ROOT = 880 };
static uint8_t disk[BLOCKS * BLOCK];
static int fastFs, failed, budget;

static uint32_t be(const uint8_t *p) { return (uint32_t)p[0] << 24 | p[1] << 16 | p[2] << 8 | p[3]; }
static uint32_t word(uint32_t block, int i) { return block < BLOCKS ? be(disk + block * BLOCK + i * 4) : 0; }

static int loadDisk(const char *path) {
	FILE *f = fopen(path, "rb");
	if (!f)
		return 0;
	size_t n = fread(disk, 1, sizeof disk, f);
	fclose(f);
	fastFs = disk[3] & 1;
	return n == sizeof disk && !memcmp(disk, "DOS", 3);
}

/* Amiga name (Latin-1) -> UTF-8 file name that also works on exFAT; 0 = refuse */
static int hostName(uint32_t block, char *out) {
	const uint8_t *p = disk + block * BLOCK + 432;
	int n = p[0], o = 0;
	if (n < 1 || n > 30)
		return 0;
	for (int i = 1; i <= n; i++) {
		uint8_t c = p[i];
		if (c < 32 || strchr("/\\:*?\"<>|", c))
			c = '_';
		if (c >= 0x80) {
			out[o++] = (char)(0xC0 | c >> 6);
			out[o++] = (char)(0x80 | (c & 0x3F));
		} else
			out[o++] = (char)c;
	}
	out[o] = 0;
	return strcmp(out, ".") && strcmp(out, "..");
}

static void writeFile(uint32_t header, const char *path) {
	struct stat st;
	if (stat(path, &st) == 0)
		return;
	FILE *f = fopen(path, "wb");
	if (!f) {
		fprintf(stderr, "%s: %s\n", path, strerror(errno));
		failed = 1;
		return;
	}
	uint32_t left = word(header, 81);
	for (uint32_t b = header; b && b < BLOCKS && left && budget-- > 0; b = word(b, 126))
		for (uint32_t k = 0; k < word(b, 2) && k < 72 && left; k++) {
			uint32_t d = word(b, 77 - (int)k), room = fastFs ? 512 : 488;
			if (d < 2 || d >= BLOCKS) {
				failed = 1;
				break;
			}
			uint32_t n = left < room ? left : room;
			if (fwrite(disk + d * BLOCK + (fastFs ? 0 : 24), 1, n, f) != n)
				failed = 1;
			left -= n;
		}
	if (fclose(f) || left) {
		fprintf(stderr, "%s: incomplete\n", path);
		failed = 1;
		remove(path);
	}
}

static void walk(uint32_t dir, const char *to, int depth, int *found) {
	char name[64], path[4096];
	for (int i = 6; i < 78; i++)
		for (uint32_t b = word(dir, i); b && b < BLOCKS && budget-- > 0; b = word(b, 124)) {
			if (!hostName(b, name))
				continue;
			int isDir = word(b, 127) == 2;
			if (found) {
				if (!isDir && !strcasecmp(name, "OctaMED"))
					*found = 1;
				continue;
			}
			snprintf(path, sizeof path, "%s/%s", to, name);
			if (!isDir)
				writeFile(b, path);
			else if (depth < 8) {
				mkdir(path, 0755);
				walk(b, path, depth + 1, NULL);
			}
		}
}

static uint32_t crc32(const uint8_t *p, size_t n) {
	uint32_t c = ~0u;
	while (n--) {
		c ^= *p++;
		for (int k = 0; k < 8; k++)
			c = c >> 1 ^ (0xEDB88320u & -(c & 1));
	}
	return ~c;
}

static int romScore(const char *path) {
	static uint8_t rom[524289];
	FILE *f = fopen(path, "rb");
	if (!f)
		return 0;
	size_t n = fread(rom, 1, sizeof rom, f);
	fclose(f);
	if (n != 524288)
		return 0;
	uint32_t sum = 0;
	for (size_t i = 0; i < n; i += 4) {
		uint32_t v = be(rom + i);
		sum += v;
		if (sum < v)
			sum++;
	}
	if (sum != 0xFFFFFFFFu)
		return 0;	/* damaged, or not a Kickstart */
	int version = rom[12] << 8 | rom[13], revision = rom[14] << 8 | rom[15];
	if (crc32(rom, n) == 0x1483A091u)
		return 1000;	/* 3.1 (40.68) A1200 */
	return version == 40 && revision == 63 ? 500 : 0;	/* 3.1 A500/A600/A2000 also starts an A1200 set-up; A4000 ROMs don't */
}

int main(int argc, char **argv) {
	if (argc == 4 && !strcmp(argv[1], "extract")) {
		if (!loadDisk(argv[2])) {
			fprintf(stderr, "%s: not an Amiga disk image\n", argv[2]);
			return 1;
		}
		budget = 20000;
		mkdir(argv[3], 0755);
		walk(ROOT, argv[3], 0, NULL);
		return failed;
	}
	if (argc == 3) {
		char best[4096] = "", path[4096];
		int bestScore = 0, rom = !strcmp(argv[1], "rom");
		DIR *d = opendir(argv[2]);
		for (struct dirent *e; d && (e = readdir(d));) {
			size_t n = strlen(e->d_name);
			if (e->d_name[0] == '.' || n < 5 || strcasecmp(e->d_name + n - 4, rom ? ".rom" : ".adf"))
				continue;
			snprintf(path, sizeof path, "%s/%s", argv[2], e->d_name);
			int score = 0;
			if (rom)
				score = romScore(path);
			else if (loadDisk(path)) {
				budget = 20000;
				walk(ROOT, "", 0, &score);
			}
			if (score > bestScore) {
				bestScore = score;
				strcpy(best, path);
			}
		}
		if (!bestScore)
			return 1;
		puts(best);
		return 0;
	}
	fprintf(stderr, "usage: amiga-files extract <disk.adf> <folder> | disk <folder> | rom <folder>\n");
	return 2;
}
