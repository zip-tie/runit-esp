# Counters, and the reading of them all (STATS_COUNTER.MD). stats_counter.lf gathers those registered by any archive
# (STATS_COUNTER_REGISTER). WHOLE_ARCHIVE: the router registers itself (ROUTER_MODULE_REGISTER) from a source nothing else
# references.
idf_component_register(
    SRCS "stats_counter.c" "router/stats_counter_router.c"
    INCLUDE_DIRS "." "router"
    REQUIRES cmd errors router utils
    LDFRAGMENTS "stats_counter.lf"
    WHOLE_ARCHIVE
)
