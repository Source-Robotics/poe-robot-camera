/* IDF 5.5.3 places the RAM app's descriptor and startup table after
 * _heap_start on P4 rev 3. Reserve that tail before heap_init uses it. */
__wrap__heap_start = ALIGN(_rodata_reserved_end, 16);
