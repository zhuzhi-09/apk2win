SECTIONS {
    . = SIZEOF_HEADERS;
    .hash : { *(.hash) } :text
    .gnu.hash : { *(.gnu.hash) }
    .dynsym : { *(.dynsym) }
    .dynstr : { *(.dynstr) }
    .gnu.version : { *(.gnu.version) }
    .gnu.version_d : { *(.gnu.version_d) }
    .eh_frame : { *(.eh_frame) }
    .dynamic : { *(.dynamic) } :text :dynamic
    .text : { *(.text*) } :text
    /DISCARD/ : { *(.comment) *(.note*) *(.data*) *(.bss*) }
}
PHDRS { text PT_LOAD FLAGS(5) FILEHDR PHDRS; dynamic PT_DYNAMIC FLAGS(4); }
