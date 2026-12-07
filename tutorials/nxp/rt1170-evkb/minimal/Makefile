# Environment setup: https://mongoose.ws/documentation/tutorials/tools/

MGDIR = ../../../..

CFLAGS  = -W -Wall -Wextra -Werror -Wundef -Wshadow -Wdouble-promotion
CFLAGS += -Wformat-truncation -fno-common -Wno-conversion -Wno-sign-conversion
CFLAGS += -g3 -Os -ffunction-sections -fdata-sections
CFLAGS += -Wno-cast-function-type
CFLAGS += -I. -I$(MGDIR) -Ilittlefs -Icmsis_core/CMSIS/Core/Include/ -DCPU_MIMXRT1176DVMAA_cm7
CFLAGS += -Icmsis_rt1170/devices/MIMXRT1176/ -Icmsis_rt1170/devices/MIMXRT1176/periph/ -Icmsis_rt1170/devices/MIMXRT1176/drivers/
CFLAGS += -mcpu=cortex-m7 -mthumb -mfloat-abi=hard -mfpu=fpv5-d16 $(CFLAGS_EXTRA)
CFLAGS += -Wno-unused-parameter  # NXP support files
LDFLAGS ?= -Tlink.ld -nostdlib -nostartfiles --specs nano.specs -lc -lgcc -Wl,--gc-sections

SOURCES = main.c hal.c flash_image.c $(MGDIR)/mongoose.c
SOURCES += littlefs/lfs.c littlefs/lfs_util.c
SOURCES += cmsis_rt1170/devices/MIMXRT1176/gcc/startup_MIMXRT1176_cm7.S
SOURCES += cmsis_rt1170/devices/MIMXRT1176/drivers/fsl_clock.c
SOURCES += cmsis_rt1170/devices/MIMXRT1176/drivers/fsl_anatop_ai.c
SOURCES += cmsis_rt1170/devices/MIMXRT1176/drivers/fsl_pmu.c
SOURCES += cmsis_rt1170/devices/MIMXRT1176/drivers/fsl_dcdc.c
SOURCES += cmsis_rt1170/devices/MIMXRT1176/drivers/fsl_common_arm.c

CFLAGS += -D__ATOLLIC__ -D__STARTUP_CLEAR_BSS	# Make startup code work as expected

# Disabled for littlefs/lfs.c
CFLAGS += -Wno-shadow

all build: firmware.bin

firmware.bin: firmware.elf
	arm-none-eabi-objcopy -O binary $< $@
	arm-none-eabi-size --format=berkeley $<

firmware.elf: cmsis_core cmsis_rt1170 littlefs sys/dirent.h $(SOURCES) $(MGDIR)/mongoose.h $(wildcard *.h) link.ld Makefile
	arm-none-eabi-gcc $(SOURCES) $(CFLAGS) $(LDFLAGS) -o $@

cmsis_core:
	git clone -q -c advice.detachedHead=false --depth 1 -b 5.9.0 https://github.com/ARM-software/CMSIS_5 $@

cmsis_rt1170:
	curl -sL https://mcuxpresso.nxp.com/cmsis_pack/repo/NXP.MIMXRT1176_DFP.26.06.00.pack -o NXP.MIMXRT1176_DFP.26.06.00.pack
	unzip -q NXP.MIMXRT1176_DFP.26.06.00.pack -d $@
	rm NXP.MIMXRT1176_DFP.26.06.00.pack

littlefs/lfs.c littlefs/lfs_util.c: littlefs
littlefs:
	git clone -q -c advice.detachedHead=false --depth 1 -b v2.11.3 https://github.com/littlefs-project/littlefs $@

# Show all symbols sorted by size
show_symbols_sorted_by_size: firmware.bin
	arm-none-eabi-readelf -sW firmware.elf | sed 1,3d | sed 's,^.*: ,,' | tr -s ' ' | cut -d ' ' -f 2,7 | sort -nk1 | grep -v '^0 '

clean:
	rm -rf firmware.* cmsis_* mongoose/mongoose.* littlefs
