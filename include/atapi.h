#ifndef ATAPI_H
#define ATAPI_H

#include <stdint.h>

/* Minimal ATAPI (IDE CD-ROM) reader for the secondary channel.
 * Only what an ISO9660 driver needs: READ(10) of 2048-byte sectors. */

#define ATAPI_SECTOR_SIZE 2048

int atapi_init(void);                       /* 0 = a CD-ROM answered */
int atapi_ready(void);
/* read `count` 2048-byte sectors starting at `lba` */
int atapi_read(uint32_t lba, uint32_t count, void *buf);

#endif
