PDQ perceptual hash, vendored from https://github.com/facebook/ThreatExchange (pdq/cpp)
at commit 6f969578753cb3b772f2cf0005584d7c90beac16. BSD license: see LICENSE.

Files are unmodified. Only the hashing core is included (common/, downscaling/, hashing/);
common/pdqhamming.cpp is omitted because USE_BUILTIN_POPCOUNT (the default in
pdqhamming.h) makes its lookup tables unused. Image I/O (CImg) is not used: HashVault
decodes images itself and passes RGB samples to fillFloatLumaFromRGB.
