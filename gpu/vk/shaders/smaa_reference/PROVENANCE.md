# SMAA reference

The shader, area table, and packed search table come from [iryoku/smaa at 71c806a](https://github.com/iryoku/smaa/tree/71c806a838bdd7d517df19192a20f0c61b3ca29d). See `LICENSE.txt` for the upstream license.

Wondershot normalizes the source formatting, excludes the fragment-only edge entry points when compiling for compute, uses explicit level-zero sampling in compute, and supplies lookup sampling from an immutable Vulkan buffer. The lookup data and blend-weight calculations are unchanged.
