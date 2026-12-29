set(T ${CMAKE_CURRENT_SOURCE_DIR}/../tiny386)
if(NOT EXISTS ${T}/pc.c)
    message(FATAL_ERROR "tiny386 source missing: run ./fetch_tiny386.sh first")
endif()
idf_component_register(
    SRCS "pocket_main.c" "serial_screen.c"
         ${T}/fast/fast.c ${T}/fpu.c ${T}/i8042.c ${T}/i8254.c ${T}/i8259.c ${T}/ide.c
         ${T}/ini.c ${T}/pc.c ${T}/misc.c ${T}/pci.c ${T}/vga.c ${T}/vgafont.c
         ${T}/ne2000.c ${T}/i8257.c ${T}/sb16.c ${T}/pcspk.c ${T}/adlib.c
    INCLUDE_DIRS "." ${T}
    PRIV_REQUIRES esp_partition fatfs vfs esp_driver_uart esp_driver_gpio esp_psram esp_timer)
target_compile_options(${COMPONENT_LIB} PRIVATE
    -include ${CMAKE_CURRENT_SOURCE_DIR}/board_headless.h -Wno-all -Wno-error -w)
set_source_files_properties(${T}/vga.c ${T}/pc.c PROPERTIES COMPILE_FLAGS "-O3")
# tiny386's fast path (fast/fast.c includes i386.c): about 20-45 % quicker on our board
set_source_files_properties(${T}/fast/fast.c PROPERTIES COMPILE_FLAGS "-O2 -DUSE_FAST")
# the FAT partition: BIOS images, pc.ini and the FreeDOS floppy from ../fs
fatfs_create_spiflash_image(storage ${CMAKE_CURRENT_SOURCE_DIR}/../fs FLASH_IN_PROJECT)
