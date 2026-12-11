/* everything in one RAM region: the emulator loads the flat image at 0x20000000 */
ENTRY(Reset_Handler)
MEMORY { RAM (rwx) : ORIGIN = 0x20000000, LENGTH = 16M }
SECTIONS {
  .text : { *(.text*) *(.rodata*) *(.glue_7*) *(.ARM.extab*) . = ALIGN(8); } >RAM
  .ARM.exidx : { *(.ARM.exidx*) } >RAM
  .init_array : { __init_array_start = .; KEEP(*(.init_array*)) __init_array_end = .; } >RAM
  .data : { . = ALIGN(8); *(.data*) . = ALIGN(8); } >RAM
  .bss (NOLOAD) : { . = ALIGN(8); __bss_start__ = .; *(.bss*) *(COMMON) . = ALIGN(8); __bss_end__ = .; } >RAM
  end = .; _end = .;
}
