/* what vm.c/mmio.c call outside themselves, for the host test */
#include <stddef.h>
#include <stdio.h>
void nc_dump_line(int fd, const char *line, size_t len)
{
    (void)fd;
    fwrite(line, 1, len, stdout);
}
