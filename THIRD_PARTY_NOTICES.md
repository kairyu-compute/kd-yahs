# Third-Party Notices

`kd-yahs` (internal codename `SalukiHiC`) is an Apple Silicon ARM64 and RAM-aware derivative of upstream `YaHS` (`c-zhou/yahs`). All upstream copyright notices and permissive licenses are preserved verbatim.

## Upstream Base Software

- **YaHS** (`v1.2.2`, release tag `v1.2.2`, commit `9b2cc15740f03e84dffe248fab04445c994f17ab`)
  - Source: `https://github.com/c-zhou/yahs`
  - Author: Chenxi Zhou
  - License: MIT License (preserved verbatim in `LICENSE`)

## Bundled Upstream Components

- **klib headers** (`kalloc.h`, `kalloc.c`, `kdq.h`, `ketopt.h`, `khash.h`, `kopen.c`, `kseq.h`, `ksort.h`, `kvec.h`)
  - Author: Heng Li
  - License: MIT License
- **bamlite** (`bamlite.h`, `bamlite.c`, derived from SAMtools / Heng Li)
  - License: MIT License
- **binomlite.c** (bundled in upstream YaHS)
  - License: MIT License

## Dynamic Library Dependencies

- **libdeflate** (optional acceleration, disabled cleanly with `HAVE_LIBDEFLATE=0`)
  - Source: `https://github.com/ebiggers/libdeflate`
  - Author: Eric Biggers
  - License: MIT License
- **zlib** (always-available streaming gzip/BGZF fallback)
  - Source: `https://zlib.net/`
  - Authors: Jean-loup Gailly and Mark Adler
  - License: zlib License
