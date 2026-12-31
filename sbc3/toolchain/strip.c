/*
 * strip: removes the symbols from programs (not from object files, which
 * vlink needs them in). It keeps what the kernel loads, which comes first,
 * and drops everything after it.
 *
 *   strip [-o output] program...		(other options are ignored)
 */
#include <elf.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <sys/stat.h>

static int strip(const char *in, const char *out)
{
	FILE *f = fopen(in, "rb");
	Elf32_Ehdr *eh;
	Elf32_Phdr *ph;
	struct stat st;
	char *buf;
	long size, end;
	int i;

	if (!f || fstat(fileno(f), &st) < 0) {
		fprintf(stderr, "strip: %s: %s\n", in, strerror(errno));
		return 1;
	}
	size = st.st_size;
	buf = malloc(size + 1);
	if (!buf || fread(buf, 1, size, f) != size) {
		fprintf(stderr, "strip: can't read %s\n", in);
		return 1;
	}
	fclose(f);

	eh = (Elf32_Ehdr *)buf;
	if (size < sizeof(*eh) || memcmp(buf, ELFMAG, SELFMAG) != 0 ||
	    eh->e_ident[EI_CLASS] != ELFCLASS32 ||
	    eh->e_ident[EI_DATA] != ELFDATA2MSB || eh->e_type != ET_EXEC ||
	    eh->e_phoff + (long)eh->e_phnum * sizeof(*ph) > size) {
		fprintf(stderr, "strip: %s isn't a program\n", in);
		free(buf);
		return 1;
	}

	end = eh->e_phoff + eh->e_phnum * sizeof(*ph);
	ph = (Elf32_Phdr *)(buf + eh->e_phoff);
	for (i = 0; i < eh->e_phnum; i++)
		if (ph[i].p_offset + ph[i].p_filesz > end)
			end = ph[i].p_offset + ph[i].p_filesz;
	if (end > size) {
		fprintf(stderr, "strip: %s is cut short\n", in);
		free(buf);
		return 1;
	}
	eh->e_shoff = 0;
	eh->e_shnum = 0;
	eh->e_shstrndx = 0;

	/* A new file, so that a copy that's running isn't disturbed */
	if (strcmp(in, out) == 0)
		remove(out);
	f = fopen(out, "wb");
	if (!f || fwrite(buf, 1, end, f) != end || fclose(f) != 0) {
		fprintf(stderr, "strip: can't write %s: %s\n", out, strerror(errno));
		return 1;
	}
	chmod(out, st.st_mode & 07777);
	free(buf);
	return 0;
}

int main(int argc, char **argv)
{
	const char *out = NULL;
	int i, files = 0, bad = 0;

	for (i = 1; i < argc; i++) {
		if (strcmp(argv[i], "-o") == 0 && i + 1 < argc)
			out = argv[++i];
		else if (argv[i][0] != '-') {
			bad |= strip(argv[i], out ? out : argv[i]);
			files++;
		}
	}
	if (!files) {
		fprintf(stderr, "usage: strip [-o output] program...\n");
		return 1;
	}
	return bad;
}
