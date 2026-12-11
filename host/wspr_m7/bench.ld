/* wspr_m7 bench: one RAM region, no startup code (the harness loads the image). */
ENTRY(bench_entry)
MEMORY { RAM (rwx) : ORIGIN = 0x20000000, LENGTH = 4M }
SECTIONS {
  .text : { *(.text*) *(.rodata*) . = ALIGN(8); } > RAM
  .ARM.exidx : { *(.ARM.exidx*) } > RAM
  .data : { *(.data*) . = ALIGN(8); } > RAM
  .bss (NOLOAD) : { *(.bss*) *(COMMON) *(.axisram*) . = ALIGN(8); _end = .; } > RAM
}
