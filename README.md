# zosasm

A cross assembler for an HLASM-like language that writes z/OS GOFF object
files. Portable C99; it needs only a C compiler and `make`.

Three workflows are supported:

* **Assemble zosasm source** (`.za`) directly into a GOFF object.
* **Convert existing HLASM source** (`.asm`) to zosasm source with
  `hlasm2za`, then assemble it. This includes HLASM `MACRO`..`MEND`
  definitions, which are recovered as structured zosasm macros (`#macro`).
* **Convert whole HLASM macro libraries**: `hlasm2za -macro-dir` converts
  an entire `SYS1.MACLIB`-style library to `.zmac` files. zosasm finds them
  next to the source, with `-Mdir`, with `#pragma macro_path`, or through
  `ZOSASM_MACLIB`; `hlasm2za -macro-path` writes the pragma for you.

## Quick start: convert HLASM to a GOFF object

```sh
make                              # build all tools and the guide PDF

build/hlasm2za old.asm            # HLASM source -> old.za (zosasm source)
build/zosasm -o old.o old.za      # assemble old.za -> GOFF object
build/obj2goff -o old.goff.o old.obj  # OBJ/XOBJ -> GOFF
build/goffedit -o old.json old.goff.o  # GOFF -> editable JSON
build/goffedit -r -o old.goff.o old.json  # JSON -> GOFF
build/hex2za < hex.txt            # hex machine code -> zosasm assembly (hand-tool)
build/zosasm -dump old.o          # print GOFF HDR/ESD/TXT/RLD/LEN/END, IDRL
build/zosasm -disasm old.o -o back.za   # GOFF object -> zosasm source
```

### goffedit caveats

`goffedit` is a semantic editor, not a byte-for-byte recorder. ESDIDs and
physical record order are regenerated, and a no-edit round trip preserves the
object semantics rather than the original byte stream. Offset anchors have a
numeric fallback. Unknown reserved fields, RLD extension data, IDR format 2
and an explicit END record count are not yet fully preserved. The JSON reader
and writer hold the complete document in memory, and text is stored as hex.
See `docs/GOFFEDIT.md` and `docs/GOFFEDIT-DESIGN.md` for the full caveats and
future-work list.

## Building

```sh
make          # build/zosasm, build/hlasm2za, build/zafmt and build/zosasm-mcp
make test     # unit tests and command line tests
make test-threads  # optional: two concurrent assemblies (POSIX pthreads)
make clean
```

Any C99 compiler works (`make CC=clang`). No generator, python or other tool
is run at build time: the instruction table (`src/isa_tab.c`) and the EBCDIC
tables (`src/ebcdic_tab.c`) are generated files that are checked in.

`make test` itself needs `python3`, `od`, `seq` and `strings` for the command
line tests (`python3` for `__DATE__`/SOURCE_DATE_EPOCH and the deep-expression
regression, `od` for ELF magic bytes, `strings` for DWARF content in `-g`
tests). `make isa-check` needs nothing extra (the instruction table is
checked in); `make ebcdic-check` additionally needs `python3` and `iconv`;
they are run by CI but are not part of `make test`.

### Building on z/OS

zosasm is a cross assembler, but it also builds and runs natively on z/OS with
xlc. Two compiler flags are needed, because xlc is not a GCC and its headers are
stricter than the C99 default:

```sh
make CC="xlc -q64 -qascii" \
     CFLAGS_ALL="-O2 -qlanglvl=stdc99 -D_XOPEN_SOURCE=600 -D_OPEN_THREADS=1" \
     build/zosasm build/hlasm2za build/zafmt build/goffedit build/obj2goff build/hex2za
```

`-qlanglvl=stdc99` is what makes `INT64_MAX` and friends visible, and
`-D_XOPEN_SOURCE=600` gives `realpath`, `struct timeval` and `gettimeofday`
(`_XOPEN_SOURCE=700` hides them again on z/OS, so it cannot simply be raised).
The Makefile's default `-MMD -MP` are GCC dependency flags, which is why the
build overrides `CFLAGS_ALL` instead of `CFLAGS`.

`zosasm-mcp` is the one program that does not build there: it needs
`mkdtemp`, which z/OS only declares with `_XOPEN_SOURCE=700`, and that setting
hides `realpath` and `struct timeval` for the other translation units. Build the
five programs listed above on z/OS; the MCP server belongs on the machine that
drives the assembler.

Checked on z/OS 3.1 with xlc, assembling this repository's own sources: the five
programs build, `build/zosasm` assembles a generated instruction kernel, and the
object matches the one a Linux host build produces apart from the source file
name it records.

## Converting from HLASM (`hlasm2za`)

`hlasm2za` converts existing HLASM source into zosasm source, so you can
assemble it with `zosasm` and keep using normal source-control and editing
workflows.

```sh
build/hlasm2za old.asm                 # one source file -> old.za
build/hlasm2za -m sys1.maclib/IHASAVER.mac           # one library member
build/hlasm2za -macro-dir sys1.maclib -o out_macros  # whole SYS1.MACLIB
build/hlasm2za -macro-path out_macros old.asm       # .za records the macro directory
```

A single file is converted as one unit; `-macro-dir` converts an entire library
of members to individual `.zmac`/`.mac` files. zosasm searches for a library
macro in the source directory, `-M` directories, `#pragma macro_path`
directories and `ZOSASM_MACLIB` (colon separated), so a converted library next
to the `.za` file needs no option. Use `-macro-path DIR` when the library lives
elsewhere.

### HLASM source conversion

* Reads HLASM source (card columns, upper case, `COPY`, registers as numbers
  or `EQU` names) and writes `.za` source.
* Converts registers to `%rN` by default so the output assembles with
  `-strict-registers` (`-relaxed` keeps relaxed register form).
* Converts `COPY` to `#insert`; maps `&SYS*` symbols to
  `sys.loc|date|datc|time|parm`.
* Converts open-code conditional assembly (`AIF`, `AGO`, `ANOP`, `LCL`,
  `GBL`, `SETA`, `SETB`, `SETC`) into a synthetic `OPENCODE` macro.

### HLASM macro conversion

HLASM `MACRO`..`MEND` definitions are converted into zosasm macros
(`#macro ... #}`):

* Recovers control flow from `IF/AGO`-style branches into structured
  `#if/#while/#switch` and dispatch loops, so no `#goto` is left in the
  structured output.
* `-flat`/`-keep-goto` preserves the older `#goto`-based form when needed.
* Handles macro libraries with `-m` (single member), `-macro-dir` (whole
  library), `-copy-dir` and `-inc-ext EXT` for `COPY` includes.

### SYS1.MACLIB conversion

The converter is designed to handle real HLASM macro libraries, not only
small examples. `make test-maclib` (`ZASM_MACLIB=/path/to/SYS1.MACLIB`)
converts and compiles a real library. On a local SYS1.MACLIB copy, it:

* converted **2080** members and **2214** macros
* had **0** compile failures
* had **0** expansion differences (4286 expansions compared)
* left **0** `#goto` in structured output
* reported the members that are not assembler macros separately

Guide: `docs/GUIDE.md` section 16; `DESIGN.md` section 16.

### A real library: the Language Environment macros (SCEEMAC)

The 71 members of `CEE.SCEEMAC` (`CELQPRLG`, `CELQEPLG`, `CEEPPA`, `CEEDSA`,
...) convert with

```sh
build/hlasm2za -m -extra-args CELQPRLG      # writes CELQPRLG.zmac
```

one member per call (`-o FILE` names the output), or `-macro-dir` over a
directory of `*.mac` files. `-extra-args` is needed because some members call
others with more operands than the prototype declares (`CEEDSA` calls
`CEEDNUT` that way). From the raw copies, 70 of the 71 members produce a macro
and none fails. Four warnings are expected:

* `CEEXOPT` branches to three sequence symbols that are never defined
  (`.thdd11`, `.imfdck1`, `.dyggen`); each branch becomes an `#error`.
* The raw copy of `CELAAUTH` is EBCDIC with NEL line separators, so the
  converter sees one continued statement, reports that the member has no macro
  definition and writes no output. Extract it first (`iconv -f IBM-1047 -t
  ISO8859-1`, then turn each NEL into a newline) and it converts normally.

The macros call `SYSSTATE`, which is not part of SCEEMAC: it is a member of
`SYS1.MACLIB` and a macro in its own right. It sets the globals that the LE
macros test (`&SYSAM64`, `&SYSASCE`, `&SYSALVL`, ...) and implements
`AMODE64=`, `ASCENV=`, `ARCHLVL=`, `RMODE64=`, `OSREL=` and the `PUSH`, `POP`
and `TEST` verbs. Convert `SYS1.MACLIB` as well and put both directories on the
macro path:

```
zosasm -M cee-zmac -M maclib_zmac program.za
```

`CELQPRLG` and `CELQEPLG` then generate the prologue, epilogue and program
prologue area, including the PPA labels that `&SYSNDX` supplies in HLASM.
`SYSSTATE` prints one informational warning with the state it set. The entry
point is upper case, because HLASM symbols are and the LE prologue upper cases
the name it is given, so C declares the upper case name
(`extern int64_t ZINT_DOT_F32(...)`). A mixed case C name needs a hand-written
prologue or an exported data item that holds the entry address.

## Using zosasm

```sh
build/zosasm -o hello.o testdata/hello.za   # assemble
build/zosasm -dump hello.o                  # machine-readable GOFF structure, IDRL and attributes
build/zosasm -dump-readable -insn hello.o   # readable hex + instructions
build/zosasm -disasm hello.o -o back.za     # GOFF object -> zosasm source
build/zosasm -E prog.za                     # show the preprocessed source
build/zosasm -l prog.lst -o prog.o prog.za  # assemble and write a listing
build/zosasm -elf -o prog.o prog.za         # ELF64 s390x object for Linux on Z
build/zafmt -i prog.za                      # format the source (guide chapter 20)
build/zosasm -g -gdir /u/me -o prog.o prog.za  # debug info for LLDB inside prog.o (chapter 21); -gside adds prog.dbg for dbx
```

Options: `-o FILE`, `-DNAME[=VAL]`, `-Idir`, `-Mdir`, `-sysparm STR`, `-macro-steps N`, `-E`, `-dump [-insn] FILE`, `-dump-readable [-insn] FILE`,
`-disasm FILE`, `-unpack FILE`, `-generic`, `-elf`, `-ascii`, `-charset NAME`, `-gz0`, `-gz1`, `-gz2`, `-g`, `-gside`, `-gdwarf`, `-gdir`, `-gmap`, `-gdbgpath`, `-reproducible`, `-strict-registers`, `-diag text|json`,
`-l FILE`, `-ldata`, `-lpage N`, `-lbrief`, `-version`, `-color`, `-max-errors N`, `-Werror`. Source files use the extension `.za`. `ZOSASM_MACLIB` is a colon separated list of extra macro directories (`-M` and `#pragma macro_path` take precedence).

Assembly time helpers (DESIGN.md sections 8 and 12): `sizeof(x)`,
`offsetof(S,f)`, `alignof(x)`, `countof(x)`, comparisons (`==  <  &&  !` ...),
`ASSERT sizeof(S)<=256,'S is too big'`, and the preprocessor names
`__COUNTER__`, `__BASE_FILE__`, `__INCLUDE_LEVEL__`, `__ZASM_VERSION__`,
`__DATE__`, `__TIME__` (`SOURCE_DATE_EPOCH`, `-reproducible`) with the
stringify operator `#(x)`.

By default the object carries ZSYM (`-gz1`): symbols, EQUs and the operands
of every statement in a NOLOAD class `C_ADATAE9C1` that the loader ignores
(DESIGN.md section 11). `-gz0` leaves it out; the object is then exactly the
code, data and relocations. `-gz2` also keeps the original source files (main file and
`#include`s, compressed) in a second NOLOAD class `C_ADATAE9C2`; `zosasm -unpack
file.o -o dir` writes them back (DESIGN.md section 14).

`-disasm` of an object with ZSYM gives the original statements back (names,
EQUs, USING, DSECTs, literals), a section whose bytes were changed after
assembling is written by the generic converter, and `-generic` ignores ZSYM.

`-disasm` turns a GOFF object back into source (no comments, labels are
generated: `L0001C`). It assembles the result again and warns if the object
differs from the input. For objects made by zosasm the round trip is exact with
`-gz0`; with the default ZSYM the code and relocations are exact but the
symbolic class records the source file, line and text, so the object file
differs (see DESIGN.md section 10).

Registers can be written as numbers, as names you defined (`R1 EQU 1`; a bare
`R1` is not predefined) or GNU style: `lgr %r1,%R2`, `ler %f2,%f4`, `vl %v1,0(%r2)`. With
`-strict-registers` only the GNU style and names made with `NAME EQU %r12`
are accepted in register positions (guide section 6.1).

## Inline C blocks (`#pragma cblock`)

CBLOCK is an experimental integer-only C subset for short inline algorithms.
It is not a function and has no call ABI. The block falls through, reads and
writes registers named in `#pragma cin`/`#pragma cout`, uses `#pragma
cscratch` registers, and keeps locals in the caller-provided `#pragma ctemp`
area.

```asm
         L      %r2,X
         L      %r3,Y
#pragma cblock sum
#pragma cin     int32_t a=%r2, int32_t b=%r3
#pragma cout    int32_t c=%r4
#pragma cscratch %r0, %r1, %r5
#pragma ctemp   %r12, 64, down
#pragma cbegin
    c = a + b;
#pragma cend
```

The subset includes expressions, casts, `if`/`else`, loops, `switch`, `goto`,
byte and typed scalar pointers, `*p`, `p[i]`, `&local`, opaque DSECT pointers,
string literal tables with optional `__align(N)`, `__sizeof`, `__offsetof`,
`__memcpy`, `__memmove`, `__memset`, `__strlen`, `__memchr`, `__memcmp`,
`__strcmp` and `__strcpy`, plus initial `__popcnt`, `__lrv`/`__strv` and
`__stck` builtins. With `-g`, CBLOCK locals appear in DWARF. Vector support
is 273 of 323 builtins; the remainder (string, gather/scatter, encryption)
are deferred, see `docs/CBLOCK.md` for the precise list.

A memory copy is a statement intrinsic:

```asm
#pragma cblock copy
#pragma cin     uint8_t *src=%r2
#pragma cinout  uint8_t *dst=%r3
#pragma cscratch %r0, %r1, %r5
#pragma ctemp   %r12, 32, down
#pragma cbegin
    __memcpy(dst, src, 16);
#pragma cend
```

Reference: `docs/CBLOCK.md`. Examples: `docs/examples/cblock.za` (assembles)
and `docs/examples/cblock-linux.za` (runs on Linux on Z). The original design
record is `CBLOCK-DESIGN.md`.

## HLASM macros

zosasm's macro language (`#macro NAME(a, b = 1) {` ... `#}`, `#if`, `#for`,
`#switch`, `&name` substitution, library lookup with `-M`) gives the power of
HLASM conditional assembly (guide chapter 19, `MACRO.md`). `hlasm2za` converts
existing HLASM `MACRO`..`MEND` definitions into these zosasm macros, recovering
the control flow so the result is structured (`-m`, `-macro-dir`, `-flat`).
The SCEEMAC conversion above exercises this on a real library.

## For AI agents: generate z/OS object code from user input

AI agents can generate z/OS object files (GOFF, or ELF64 s390x for Linux on Z) from zosasm (.za) input. zosasm assembles that input into an object file without a compiler, assembler, or z/OS toolchain. It emits object files only, not program objects, and the binder output remains proprietary.

`build/zosasm-mcp` is an MCP (Model Context Protocol) server on stdio that exposes typed tools so an agent can:

* assemble zosasm (`.za`) source into a GOFF object (`zosasm_assemble`),
* preprocess source (`zosasm_preprocess`),
* dump the structure of a GOFF object (`zosasm_dump`),
* convert older OBJ/XOBJ objects to GOFF (`zosasm_obj2goff`),
* convert GOFF to editable JSON and back (`zosasm_goffedit`),
* turn a GOFF object back into source (`zosasm_disasm`),
* convert existing HLASM source (`.asm`) to zosasm source (`zosasm_convert_hlasm`),
* read the user's guide (`zosasm_guide`, `zosasm://guide` resource).

Register `/path/to/zosasm/build/zosasm-mcp` as a command in the MCP client;
the `initialize` reply tells the agent where the guide is. Details: guide
chapter 18, `DESIGN.md` section 18.

`make test-mcp-asan` runs the MCP harness with ASan/UBSan+LSan
(`detect_leaks=1`). Core assembler tests use `ASAN_OPTIONS=detect_leaks=0`
because the test harness itself keeps process-wide state; the CLI frees its
preprocessor and emitter buffers, and MCP is long-lived, so request-scope
leaks are treated as bugs.

## Regenerating the instruction table (developers only)

You only need this to change or refresh the instruction set.

```
SA22-7832-14.pdf --> tools/pop2json.py --> isa/isa.json --> tools/isagen.c --> src/isa_tab.c
```

```sh
python3 tools/pop2json.py SA22-7832-14.pdf > isa/isa.json   # needs python3 and pdftotext
make isa                                                    # isa/isa.json -> src/isa_tab.c
make test
```

`make isa` alone (after editing `isa/isa.json`) needs only the C compiler.
`isa/isa.json` is not a dependency of `make`. The data comes from IBM's
*z/Architecture Principles of Operation* only.

## Debug information (`-g`, `-gside`, `-gdwarf`)

`-g` puts DWARF debug information into the object file: the link module gets
class `C_ADATAE9C3` (NOLOAD), so no `.dbg` file is needed for LLDB, which reads
the embedded copy first.

`-gside` additionally writes a separate `FILE.dbg` (ELF with DWARF 4) for dbx.
`-gdwarf FILE` implies `-gside` and writes the `.dbg` file at `FILE` instead of
deriving the name from the object output name.

With `-elf` the DWARF sections (`.debug_*`) go into the ELF object itself;
`-gside` and `-gdwarf` are rejected with `-elf`.

Precedence: `-gdwarf` implies `-gside` implies `-g`. `-g` alone embeds DWARF in
the object and writes no `.dbg` file.

## Documentation

* `docs/GUIDE.md` - the **User's Guide**: the language, the tool and worked
  examples (`docs/examples/`, all assembled by `make test`).
  `docs/zosasm-users-guide.pdf` is the same text as a PDF. `make` rebuilds it
  when `docs/GUIDE.md` changes; `make pdf` rebuilds it alone. It needs pandoc
  and XeLaTeX, and the PDF carries the version of `src/version.h`.
* `CHANGELOG.md` - what each version contains.
* `DESIGN.md` - design, source syntax, GOFF mapping, instruction table
  (section 5), diagnostics, tests.
* `docs/CBLOCK.md` - inline C blocks (`#pragma cblock`), experimental.
* `docs/OBJ2GOFF.md` - convert older OBJ and XOBJ objects to GOFF.
* `docs/GOFFEDIT.md` - edit GOFF through semantic JSON.
* `PLAN.md` - status and open work.
* `CBLOCK-DESIGN.md` - original CBLOCK design plan.

## Versions

The version is in `src/version.h` (`zosasm -version`, the listing header, the
`__ZASM_VERSION__` preprocessor name, the guide PDF) and follows semantic
versioning: 0.x until the output has been checked against IBM's tools for
the whole language. Releases are git tags `vX.Y.Z`; `CHANGELOG.md` lists the
changes.

## License

MIT. See `LICENSE`.

