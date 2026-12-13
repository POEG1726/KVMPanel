/*
 * lv_conf.h
 * Created on Nov 23, 2026
 * Author: @POEG1726
 */

#ifndef _LV_CONF_H_
#define _LV_CONF_H_
#define LV_CONF_H

#define LV_COLOR_FORMAT_DEFAULT LV_COLOR_FORMAT_XRGB8888
#define LV_USE_STDLIB_MALLOC LV_STDLIB_CLIB
#define LV_USE_STDLIB_STRING LV_STDLIB_CLIB
#define LV_USE_STDLIB_SPRINTF LV_STDLIB_CLIB
#define LV_USE_LINUX_FBDEV 1
#define LV_USE_EVDEV 1
#define LV_USE_SNAPSHOT 1
#define LV_FONT_MONTSERRAT_16 1
#define LV_FONT_MONTSERRAT_20 1
#define LV_FONT_MONTSERRAT_28 1
#define LV_FONT_MONTSERRAT_48 1
#define LV_USE_LODEPNG 1
/* Album covers arrive as baseline JPEG in memory; TJpgDec reads them through the memory file system. */
#define LV_USE_TJPGD 1
#define LV_USE_FS_MEMFS 1
#define LV_FS_MEMFS_LETTER 'M'
/* A decoded 256x256 PNG cover is 256 KiB of ARGB8888; leave room for the other images. */
#define LV_CACHE_DEF_SIZE (512 * 1024)
#define LV_FONT_SOURCE_HAN_SANS_SC_16_CJK 1
#define LV_LINUX_FBDEV_RENDER_MODE LV_DISPLAY_RENDER_MODE_PARTIAL
#define LV_LINUX_FBDEV_BUFFER_COUNT 1
#define LV_LINUX_FBDEV_BUFFER_SIZE 24

#endif // _LV_CONF_H_
