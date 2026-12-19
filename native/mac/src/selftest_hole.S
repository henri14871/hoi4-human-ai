// Reserves the address range the game binary is linked for (4 GiB up, 256 MiB), so nothing else
// (Rosetta's runtime, malloc) settles there before the self-test maps the game into it.
.globl _hai_selftest_hole
.zerofill __HOLE,__hole,_hai_selftest_hole,0x10000000,14
