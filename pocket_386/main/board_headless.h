/* pocket_386: tiny386 on an ESP32-S3 with no screen, shown on a serial terminal */
#define BUILD_ESP32
/* The interpreter loop goes in IRAM. It only fits because main/CMakeLists.txt
   builds the CPU core with -O2: at -O3 it is about 120 KB, and ESP-IDF 5.5's
   linker then can't reach the exception vectors ("dangerous relocation"). */
#define IRAM_ATTR_CPU_EXEC1 IRAM_ATTR
#define BPP 16
