// xfer.h - copy files between a PC and the SD card over the console UART
// (tools/sdfile.py). Core 0.

#ifndef PICOMMC_XFER_H
#define PICOMMC_XFER_H

void xfer_put(void);    // console 'u'
void xfer_get(void);    // console 'g'
void xfer_list(void);   // console 'l': directory listing
void xfer_delete(void); // console 'e': delete a file or empty directory

#endif // PICOMMC_XFER_H
