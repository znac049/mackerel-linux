/*
 * vlink's mapfile(), which reads a file into memory. This really does map it,
 * which saves the C library's 1.7 MB: the kernel can share it with its cache,
 * and take it back when memory's short. It's linked in place of vlink's own.
 *
 * The file's length goes just before it, and a 0 after it, as vlink's does.
 */
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/stat.h>

void error(int, ...);

char *mapfile(const char *name)
{
	size_t page = sysconf(_SC_PAGESIZE);
	struct stat st;
	char *p;
	int fd;

	fd = open(name, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return NULL;
	if (fstat(fd, &st) < 0 || !S_ISREG(st.st_mode)) {
		close(fd);
		return NULL;
	}

	/* A page before for the length, and one after in case it's exact */
	p = mmap(NULL, page + st.st_size + page, PROT_READ | PROT_WRITE,
		 MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
	if (p == MAP_FAILED)
		error(7, name);
	p += page;
	((size_t *)p)[-1] = st.st_size;
	if (st.st_size && mmap(p, st.st_size, PROT_READ | PROT_WRITE,
			       MAP_PRIVATE | MAP_FIXED, fd, 0) == MAP_FAILED)
		error(7, name);
	close(fd);
	return p;
}
