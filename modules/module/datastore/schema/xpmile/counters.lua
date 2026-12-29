-- xpmile.counters: the AWB number counter.
-- No request principal can reach it.

return {
  collection = "counters",
  namespace  = "xpmile",
  version    = 1,
  fields = {
    seq = { type = "int" },
  },
}
