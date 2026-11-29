/* SPDX-License-Identifier: MIT */
/* Runtime loader for marble's signed FPC trustlet from its firmware partition. */
#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "fpc_qtee_compat.h"

/* QCOMTEE accepts at most 4 MiB of input, including the invocation arguments. */
#define IMAGE_LIMIT (4U * 1024U * 1024U - 4096U)

static int read_part(int dir, unsigned int index, unsigned char **data,
		     size_t *size)
{
	char name[32];
	struct stat st;
	size_t used = 0;
	int rc = 0;

	*data = NULL;
	*size = 0;
	snprintf(name, sizeof(name), "fpcmar.b%02u", index);
	int fd = openat(dir, name, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
	if (fd < 0)
		return -errno;
	if (fstat(fd, &st) < 0) {
		rc = -errno;
		goto done;
	}
	if (!S_ISREG(st.st_mode) || st.st_size <= 0 ||
	    st.st_size > IMAGE_LIMIT) {
		rc = -EINVAL;
		goto done;
	}
	*size = (size_t)st.st_size;
	*data = malloc(*size);
	if (!*data) {
		rc = -ENOMEM;
		goto done;
	}
	while (used < *size) {
		ssize_t n = read(fd, *data + used, *size - used);
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0) {
			rc = n < 0 ? -errno : -EIO;
			free(*data);
			*data = NULL;
			break;
		}
		used += (size_t)n;
	}
done:
	close(fd);
	return rc;
}

/* Follow Qualcomm's firmware_request_from_smcinvoke() ELF layout. The signed
 * segments stay on the device. Secure firmware authenticates the image. */
static int read_signed_image(int dir, unsigned char **image, size_t *length)
{
	Elf64_Ehdr h;
	Elf64_Phdr ph[100];
	unsigned char *header = NULL;
	unsigned char *buf = NULL;
	size_t header_len;
	size_t end = 0;
	int rc = read_part(dir, 0, &header, &header_len);
	if (rc)
		return rc;
	rc = -ENOEXEC;
	if (header_len < sizeof(h))
		goto done;
	memcpy(&h, header, sizeof(h));
	if (memcmp(h.e_ident, ELFMAG, SELFMAG) ||
	    h.e_ident[EI_CLASS] != ELFCLASS64 ||
	    h.e_ident[EI_DATA] != ELFDATA2LSB || h.e_machine != EM_AARCH64 ||
	    h.e_phentsize != sizeof(ph[0]) || h.e_phnum < 2 ||
	    h.e_phnum > 100 || h.e_phoff > header_len ||
	    h.e_phnum * sizeof(ph[0]) > header_len - h.e_phoff)
		goto done;
	memcpy(ph, header + h.e_phoff, h.e_phnum * sizeof(ph[0]));
	if (ph[0].p_offset != 0 || ph[0].p_filesz != header_len)
		goto done;
	for (unsigned int i = 0; i < h.e_phnum; i++) {
		if (ph[i].p_offset > IMAGE_LIMIT ||
		    ph[i].p_filesz > IMAGE_LIMIT - ph[i].p_offset)
			goto done;
		size_t limit = ph[i].p_offset + ph[i].p_filesz;
		if (limit > end)
			end = limit;
	}
	buf = calloc(1, end);
	if (!buf) {
		rc = -ENOMEM;
		goto done;
	}
	memcpy(buf, header, header_len);
	for (unsigned int i = 1; i < h.e_phnum; i++) {
		unsigned char *part;
		size_t size;
		rc = read_part(dir, i, &part, &size);
		if (rc)
			goto done;
		if (size != ph[i].p_filesz)
			rc = -ENOEXEC;
		/* PT_DYNAMIC and GNU_RELRO may alias a loadable segment. */
		for (unsigned int j = 0; !rc && j < i; j++) {
			size_t first = ph[i].p_offset > ph[j].p_offset ?
					       ph[i].p_offset :
					       ph[j].p_offset;
			size_t a = ph[i].p_offset + size,
			       b = ph[j].p_offset + ph[j].p_filesz;
			size_t last = a < b ? a : b;
			if (first < last &&
			    memcmp(buf + first, part + (first - ph[i].p_offset),
				   last - first))
				rc = -ENOEXEC;
		}
		if (!rc)
			memcpy(buf + ph[i].p_offset, part, size);
		free(part);
		if (rc)
			goto done;
	}
	*image = buf;
	*length = end;
	buf = NULL;
	rc = 0;
done:
	free(buf);
	free(header);
	return rc;
}

int marble_load_fpc(Object loader, const char *directory, Object *app)
{
	char distribution[64] = { 0 };
	size_t output_len = 0;
	size_t size = 0;
	unsigned char *image = NULL;
	*app = Object_NULL;
	int dir = open(directory, O_DIRECTORY | O_CLOEXEC | O_RDONLY);
	if (dir < 0)
		return -errno;
	int rc = read_signed_image(dir, &image, &size);
	close(dir);
	if (rc) {
		fprintf(stderr,
			"Reading fpcmar from the stock firmware partition: %s\n",
			strerror(-rc));
		return rc;
	}
	rc = fpc_qsee_load_from_buffer(loader, image, size, "fpcmar",
				       sizeof("fpcmar") - 1, distribution,
				       sizeof(distribution), &output_len, app);
	printf("loadFromBuffer(fpcmar, %zu bytes): status=%d object=%s\n", size,
	       rc, Object_isNull(*app) ? "null" : "present");
	free(image);
	return rc;
}
