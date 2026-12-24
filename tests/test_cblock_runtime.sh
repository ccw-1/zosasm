#!/bin/sh
# Run generated CBLOCK code as an ELF program under qemu-s390x.
# Requires s390x-linux-gnu-ld and qemu-s390x; skips when they are absent.
set -u
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/.." && pwd)
z=$root/build/zosasm
ld=${S390X_LD:-s390x-linux-gnu-ld}
qemu=${QEMU_S390X:-qemu-s390x}
command -v "$ld" >/dev/null 2>&1 || { echo "test_cblock_runtime: $ld not found, skip"; exit 0; }
command -v "$qemu" >/dev/null 2>&1 || { echo "test_cblock_runtime: $qemu not found, skip"; exit 0; }
tmp=$(mktemp -d "${TMPDIR:-/tmp}/cblock.XXXXXX")
trap 'rm -rf "$tmp"' EXIT INT TERM
fail=0
case_n=0

# run_case NAME SETUP CIN COUT BODY EXPECTED [SCRATCH]
run_case() {
    name=$1; setup=$2; cin=$3; cout=$4; body=$5; want=$6
    scratch=${7:-'#pragma cscratch %r0, %r1, %r5, %r6, %f0, %f2, %f4, %f6'}
    case_n=$((case_n + 1))
    cat > "$tmp/$name.za" <<EOS
_START CSECT
         LGR   %r12,%r15
         AGHI  %r12,-512
$setup
#pragma cblock $name
$cin
$cout
$scratch
#pragma ctemp %r12, 512, down
#pragma cbegin
$body
#pragma cend
         LR    %r2,%r4
         LGHI  %r1,1
         SVC   1
         END
EOS
    if ! "$z" -elf -o "$tmp/$name.o" "$tmp/$name.za" >"$tmp/$name.zerr" 2>&1; then
        echo "FAIL $name: zosasm: $(head -1 "$tmp/$name.zerr")"
        fail=$((fail + 1))
        return
    fi
    if ! "$ld" -e _START -o "$tmp/$name.elf" "$tmp/$name.o" >"$tmp/$name.ld" 2>&1; then
        echo "FAIL $name: ld: $(head -1 "$tmp/$name.ld")"
        fail=$((fail + 1))
        return
    fi
    "$qemu" "$tmp/$name.elf" >/dev/null 2>&1
    got=$?
    if [ "$got" -ne "$want" ]; then
        echo "FAIL $name: exit $got, want $want"
        fail=$((fail + 1))
    else
        echo "ok   $name: $got"
    fi
}

run_case popcnt '         LHI   %r2,255' \
    '#pragma cin uint32_t a=%r2' '#pragma cout int32_t c=%r4' \
    'c = (int32_t)__popcnt(a);' 8
run_case lrvh "         LARL  %r2,HDATA
         BRCL  15,HSTART
         DS    0H
HDATA    DC    X'0102'
         DS    0H
HSTART   DS    0H" \
    '#pragma cin uint16_t *p=%r2' '#pragma cout int32_t c=%r4' \
    'c = (int32_t)__lrvh(p) & 255;' 1
run_case lrv "         LARL  %r2,LDATA
         BRCL  15,LSTART
         DS    0H
LDATA    DC    X'01020304'
         DS    0H
LSTART   DS    0H" \
    '#pragma cin uint32_t *p=%r2' '#pragma cout int32_t c=%r4' \
    'c = (int32_t)__lrv(p) & 255;' 1
run_case strings '' '' \
    '#pragma cout int32_t c=%r4' \
    'const char *p = __align(8) "ABC"; c = p[0] + __strlen(p);' 68
run_case memcmp "         LARL  %r2,MA
         LARL  %r3,MB
         BRCL  15,MSTART
         DS    0H
MA       DC    C'ABC'
         DS    0H
MB       DC    C'ABD'
         DS    0H
MSTART   DS    0H" \
    '#pragma cin char *a=%r2, char *b=%r3' '#pragma cout int32_t c=%r4' \
    'c = __memcmp(a,b,3);' 255
run_case strcmp "         LARL  %r2,SA
         LARL  %r3,SB
         BRCL  15,SSTART
         DS    0H
SA       DC    C'ABC'
         DS    0H
SB       DC    C'ABC'
         DS    0H
SSTART   DS    0H" \
    '#pragma cin char *a=%r2, char *b=%r3' '#pragma cout int32_t c=%r4' \
    'c = __strcmp(a,b);' 0
run_case strcpy "         LGR   %r2,%r15
         AGHI  %r2,-256
         LARL  %r3,CS
         BRCL  15,CSTART
         DS    0H
CS       DC    C'HELLO'
         DS    0H
CSTART   DS    0H" \
    '#pragma cin char *d=%r2, char *s=%r3' '#pragma cout int32_t c=%r4' \
    'char *r = __strcpy(d,s); c = __strlen(r) + d[0];' 77
run_case floatarith '' '' \
    '#pragma cout int32_t c=%r4' \
    'c = (int32_t)(1.5 + 2.25);' 3
run_case uint32big '' '' \
    '#pragma cout int32_t c=%r4' \
    'uint32_t u = 0x80000000u; c = (int32_t)(u >> 24);' 128
run_case int64low '' '' \
    '#pragma cout int32_t c=%r4' \
    'int64_t v = 0x123456789ABCDEF0; c = (int32_t)(v >> 56);' 18
run_case doublefrac '' '' \
    '#pragma cout int32_t c=%r4' \
    'double d = 0.1; c = (int32_t)(d * 10.0);' 1
run_case casecast '' '' \
    '#pragma cout int32_t c=%r4' \
    'int64_t in = 3000000001; c = 8; switch (in) { case (1+3000000000): c = 9; break; case ((int64_t)4): c = 7; break; }' 9
run_case floatcmp '' '' \
    '#pragma cout int32_t c=%r4' \
    'c = (1.5 < 2.25) + (2.5 >= 2.5) * 2;' 3
run_case floatmixed '' '' \
    '#pragma cout int32_t c=%r4' \
    'c = (int32_t)(1 + 2.5) + (int32_t)(5.0 / 2.0) * 10;' 23
run_case floatcond '' '' \
    '#pragma cout int32_t c=%r4' \
    'if (0.0) c = 1; else c = 2;' 2
run_case floatand '' '' \
    '#pragma cout int32_t c=%r4' \
    'c = (1.5 && 0.0) ? 1 : 2;' 2
run_case floatsqrt '' '' \
    '#pragma cout int32_t c=%r4' \
    'c = (int32_t)__sqdbr(4.0);' 2
run_case longdouble '' '' \
    '#pragma cout int32_t c=%r4' \
    'long double x = 1.5; c = (int32_t)(x + 2.25);' 3
run_case longdoublemul '' '' \
    '#pragma cout int32_t c=%r4' \
    'long double x = 1.5; c = (int32_t)(x * 2.0);' 3
run_case longdoublecmp '' '' \
    '#pragma cout int32_t c=%r4' \
    'long double x = 1.5; c = (x < 2.0) + (x >= 2.0) * 2;' 1
run_case facilitybits '' '' \
    '#pragma cout int32_t c=%r4' \
    'char *p0 = "\x80\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00"; char *p64 = "\x00\x00\x00\x00\x00\x00\x00\x00\x80\x00\x00\x00\x00\x00\x00\x00"; char *p127 = "\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x01"; c = __facility_test(p0, 0) + __facility_test(p0, 63) * 2 + __facility_test(p64, 64) * 4 + __facility_test(p127, 127) * 8;' 13
run_case facilityif '' '' \
    '#pragma cout int32_t c=%r4' \
    'char *p0 = "\x80\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00"; if (__facility_test(p0, 0)) c = 1; else c = 2;' 1
run_case longdoubleptr '' '' \
    '#pragma cout int32_t c=%r4' \
    'long double x = 1.5; long double *p = (long double *)&x; c = (int32_t)(*p + 2.0);' 3
run_case longdoubleload '' '' \
    '#pragma cout int32_t c=%r4' \
    'long double x; int32_t cc; cc = __lnxbr(&x, (long double)1.5); c = (int32_t)x;' 255
run_case longdoubleconvert '' '' \
    '#pragma cout int32_t c=%r4' \
    'int32_t i; c = __cfxbr(&i, 5, (long double)3.75); c = i;' 3
run_case longdoublesqrt '' '' \
    '#pragma cout int32_t c=%r4' \
    'c = (int32_t)__sqxbr((long double)4.0);' 2
run_case longdoublefix '' '' \
    '#pragma cout int32_t c=%r4' \
    'c = (int32_t)__fixbr(0, (long double)3.75);' 4
run_case floatassign '' '' \
    '#pragma cout int32_t c=%r4' \
    'float x = 1.5f; x += 2.0f; c = (int32_t)x;' 3
run_case floatunary '' '' \
    '#pragma cout int32_t c=%r4' \
    'c = (int32_t)(-1.5) + (!0.0) * 10;' 9
run_case memcmpimpossible "         LARL  %r2,MA
         LARL  %r3,MB
         BRCL  15,MSTART
         DS    0H
MA       DC    C'ABC'
         DS    0H
MB       DC    C'ABD'
         DS    0H
MSTART   DS    0H" \
    '#pragma cin char *a=%r2, char *b=%r3' '#pragma cout int32_t c=%r4' \
    'c = 0; if (__memcmp(a,b,3) > 2) c = 1; else c = 2;' 2
run_case memcmpgt "         LARL  %r2,MA
         LARL  %r3,MB
         BRCL  15,MSTART
         DS    0H
MA       DC    C'ABD'
         DS    0H
MB       DC    C'ABC'
         DS    0H
MSTART   DS    0H" \
    '#pragma cin char *a=%r2, char *b=%r3' '#pragma cout int32_t c=%r4' \
    'c = 0; if (__memcmp(a,b,3) > 0) c = 1; else c = 2;' 1
run_case memcmpeqop "         LARL  %r2,MA
         LARL  %r3,MB
         BRCL  15,MSTART
         DS    0H
MA       DC    C'ABC'
         DS    0H
MB       DC    C'ABC'
         DS    0H
MSTART   DS    0H" \
    '#pragma cin char *a=%r2, char *b=%r3' '#pragma cout int32_t c=%r4' \
    'c = 0; if (__memcmp(a,b,3) == 0) c = 1; else c = 2;' 1
run_case memcmpeq "         LARL  %r2,MA
         LARL  %r3,MB
         BRCL  15,MSTART
         DS    0H
MA       DC    C'ABC'
         DS    0H
MB       DC    C'ABC'
         DS    0H
MSTART   DS    0H" \
    '#pragma cin char *a=%r2, char *b=%r3' '#pragma cout int32_t c=%r4' \
    'c = 0; if (__memcmp(a,b,3)) c = 1; else c = 2;' 2
run_case memcmpcond "         LARL  %r2,MA
         LARL  %r3,MB
         BRCL  15,MSTART
         DS    0H
MA       DC    C'ABC'
         DS    0H
MB       DC    C'ABD'
         DS    0H
MSTART   DS    0H" \
    '#pragma cin char *a=%r2, char *b=%r3' '#pragma cout int32_t c=%r4' \
    'c = 0; if (__memcmp(a,b,3)) c = 1;' 1
run_case strcmpcond "         LARL  %r2,SA
         LARL  %r3,SB
         BRCL  15,SSTART
         DS    0H
SA       DC    C'ABC'
         DS    0H
SB       DC    C'ABC'
         DS    0H
SSTART   DS    0H" \
    '#pragma cin char *a=%r2, char *b=%r3' '#pragma cout int32_t c=%r4' \
    'c = 0; if (__strcmp(a,b)) c = 1;' 0
run_case add '         LHI   %r2,20
         LHI   %r3,22' \
    '#pragma cin int32_t a=%r2, int32_t b=%r3' '#pragma cout int32_t c=%r4' \
    'c = a + b;' 42
run_case mulshift '         LHI   %r2,3
         LHI   %r3,4' \
    '#pragma cin int32_t a=%r2, int32_t b=%r3' '#pragma cout int32_t c=%r4' \
    'c = (a << 2) + b;' 16
run_case divs '         LHI   %r2,-7
         LHI   %r3,2' \
    '#pragma cin int32_t a=%r2, int32_t b=%r3' '#pragma cout int32_t c=%r4' \
    'c = a / b;' 253
run_case mods '         LHI   %r2,-7
         LHI   %r3,2' \
    '#pragma cin int32_t a=%r2, int32_t b=%r3' '#pragma cout int32_t c=%r4' \
    'c = a % b;' 255
run_case divu '         LHI   %r2,100
         LHI   %r3,9' \
    '#pragma cin uint32_t a=%r2, uint32_t b=%r3' '#pragma cout uint32_t c=%r4' \
    'c = a / b;' 11
run_case cmp '         LHI   %r2,-1
         LHI   %r3,0' \
    '#pragma cin int32_t a=%r2, int32_t b=%r3' '#pragma cout int32_t c=%r4' \
    'c = a < b;' 1
run_case local '         LHI   %r2,5' \
    '#pragma cin int32_t a=%r2' '#pragma cout int32_t c=%r4' \
    'int32_t t = a * 3; t += 1; c = t;' 16
run_case cast '         LHI   %r2,-5' \
    '#pragma cin int32_t a=%r2' '#pragma cout int64_t c=%r4' \
    'c = (int64_t)a;' 251
run_case wide '         LGHI  %r2,100
         LGHI  %r3,9' \
    '#pragma cin int64_t a=%r2, int64_t b=%r3' '#pragma cout int64_t c=%r4' \
    'c = a / b;' 11
run_case cmp64 '         LGHI  %r2,100
         LGHI  %r3,9' \
    '#pragma cin int64_t a=%r2, int64_t b=%r3' '#pragma cout int32_t c=%r4' \
    'c = a < b;' 0

run_case ifelse '         LHI   %r2,3
         LHI   %r3,7' \
    '#pragma cin int32_t a=%r2, int32_t b=%r3' '#pragma cout int32_t c=%r4' \
    'int32_t t; if (a < b) { t = a; } else { t = b; } c = t + 1;' 4
run_case whileloop '' '' \
    '#pragma cout int32_t c=%r4' \
    'int32_t i = 0; int32_t t = 0; while (i < 4) { t += i; i++; } c = t;' 6
run_case forloop '' '' \
    '#pragma cout int32_t c=%r4' \
    'int32_t t = 0; for (int32_t i = 0; i < 4; i++) { t += i; } c = t;' 6
run_case dowhile '' '' \
    '#pragma cout int32_t c=%r4' \
    'int32_t i = 0; int32_t t = 0; do { t++; i++; } while (i < 3); c = t;' 3
run_case brkcont '' '' \
    '#pragma cout int32_t c=%r4' \
    'int32_t t = 0; for (int32_t i = 0; i < 10; i++) { if (i == 2) continue; if (i == 5) break; t++; } c = t;' 4
run_case ternlog '         LHI   %r2,0
         LHI   %r3,5' \
    '#pragma cin int32_t a=%r2, int32_t b=%r3' '#pragma cout int32_t c=%r4' \
    'c = (a && b) ? 7 : 9; c = c + (a || b);' 10
run_case incshort '         LHI   %r2,0
         LHI   %r3,0' \
    '#pragma cin int32_t a=%r2, int32_t b=%r3' '#pragma cout int32_t c=%r4' \
    'int32_t x = a; int32_t y = x++; int32_t z = ++x; c = y + z + (a && (10 / b));' 2

run_case switchcase '         LHI   %r2,2' \
    '#pragma cin int32_t a=%r2' '#pragma cout int32_t c=%r4' \
    'switch (a) { case 1: c = 10; break; case 2: c = 20; break; default: c = 30; }' 20
run_case switchfall '         LHI   %r2,1' \
    '#pragma cin int32_t a=%r2' '#pragma cout int32_t c=%r4' \
    'int32_t t = 0; switch (a) { case 1: t = 1; case 2: t += 2; break; default: t = 9; } c = t;' 3
run_case switchloop '' '' \
    '#pragma cout int32_t c=%r4' \
    'int32_t t = 0; for (int32_t i = 0; i < 4; i++) { switch (i) { case 1: continue; case 3: break; default: t++; } t += 10; } c = t;' 32
run_case gotolabel '' '' \
    '#pragma cout int32_t c=%r4' \
    'int32_t t = 1; goto skip; t = 99; skip: t += 2; c = t;' 3

# pointer/memory intrinsic cases: exit with the byte at the returned pointer
run_ptr_case() {
    name=$1; setup=$2; cin=$3; cout=$4; body=$5; want=$6
    case_n=$((case_n + 1))
    cat > "$tmp/$name.za" <<EOS
_START CSECT
         LGR   %r12,%r15
         AGHI  %r12,-1024
$setup
#pragma cblock $name
$cin
$cout
#pragma cscratch %r0, %r1, %r5, %r6, %f0, %f2, %f4, %f6
#pragma ctemp %r12, 128, down
#pragma cbegin
$body
#pragma cend
         IC    %r2,0(%r4)
         LGHI  %r1,1
         SVC   1
         END
EOS
    if ! "$z" -elf -o "$tmp/$name.o" "$tmp/$name.za" >"$tmp/$name.zerr" 2>&1; then
        echo "FAIL $name: zosasm: $(head -1 "$tmp/$name.zerr")"
        fail=$((fail + 1))
        return
    fi
    if ! "$ld" -e _START -o "$tmp/$name.elf" "$tmp/$name.o" >"$tmp/$name.ld" 2>&1; then
        echo "FAIL $name: ld: $(head -1 "$tmp/$name.ld")"
        fail=$((fail + 1))
        return
    fi
    "$qemu" "$tmp/$name.elf" >/dev/null 2>&1
    got=$?
    if [ "$got" -ne "$want" ]; then
        echo "FAIL $name: exit $got, want $want"
        fail=$((fail + 1))
    else
        echo "ok   $name: $got"
    fi
}

run_ptr_case memconst '         LGR   %r2,%r15
         AGHI  %r2,-512
         LGR   %r3,%r15
         AGHI  %r3,-256' \
    '#pragma cin uint8_t *d=%r2, uint8_t *s=%r3' '#pragma cout uint8_t *o=%r4' \
    '__memset(d, 65, 4); __memcpy(s, d, 4); o = s;' 65
run_ptr_case memrt '         LGR   %r2,%r15
         AGHI  %r2,-512
         LGR   %r3,%r15
         AGHI  %r3,-256
         LHI   %r7,4' \
    '#pragma cin uint8_t *d=%r2, uint8_t *s=%r3, int32_t n=%r7' '#pragma cout uint8_t *o=%r4' \
    '__memset(d, 65, n); __memcpy(s, d, n); o = s;' 65
run_ptr_case memchunk '         LGR   %r2,%r15
         AGHI  %r2,-800
         LGR   %r3,%r15
         AGHI  %r3,-512
         LHI   %r7,300' \
    '#pragma cin uint8_t *d=%r2, uint8_t *s=%r3, int32_t n=%r7' '#pragma cout uint8_t *o=%r4' \
    '__memset(d, 65, n); __memcpy(s, d, n); o = s + 299;' 65
run_case ptrdiff '         LGR   %r2,%r15' \
    '#pragma cinout uint8_t *p=%r2' '#pragma cout int32_t c=%r4' \
    'uint8_t *q = p; p += 4; q = p - 2; c = (int32_t)(p - q);' 2
run_ptr_case memmoveback '         LGR   %r3,%r15
         AGHI  %r3,-256' \
    '#pragma cin uint8_t *s=%r3' '#pragma cout uint8_t *o=%r4' \
    '__memset(s, 65, 1); __memset(s + 1, 66, 1); __memset(s + 2, 67, 1); __memset(s + 3, 68, 1); __memmove(s + 1, s, 3); o = s + 3;' 67
run_ptr_case memmovefwd '         LGR   %r3,%r15
         AGHI  %r3,-256' \
    '#pragma cin uint8_t *s=%r3' '#pragma cout uint8_t *o=%r4' \
    '__memset(s, 65, 1); __memset(s + 1, 66, 1); __memset(s + 2, 67, 1); __memset(s + 3, 68, 1); __memmove(s, s + 1, 3); o = s + 1;' 67
run_ptr_case deref '         LGR   %r2,%r15
         AGHI  %r2,-512
         LGR   %r3,%r15
         AGHI  %r3,-256' \
    '#pragma cin uint8_t *d=%r2, uint8_t *s=%r3' '#pragma cout uint8_t *o=%r4' \
    'uint8_t *p; p = d; *p = 65; p[1] = 66; *p += 1; __memcpy(s, d, 2); o = s + 1;' 66
run_ptr_case addrlocal '' '' '#pragma cout uint8_t *o=%r4' \
    'int32_t x = 65; *(&x) = 66; o = &x;' 66
run_case typedptr '' '' '#pragma cout int32_t c=%r4' \
    'int32_t x = 65; int32_t *p = &x; *p = 66; c = *p;' 66
run_case ptrscale '' '' '#pragma cout int32_t c=%r4' \
    'int32_t x = 65; int32_t *p = &x; c = (int32_t)((p + 1) - p);' 1
run_case strlen '         LGR   %r3,%r15
         AGHI  %r3,-256
         MVI   0(%r3),65
         MVI   1(%r3),66
         MVI   2(%r3),67
         MVI   3(%r3),68
         MVI   4(%r3),0' \
    '#pragma cin uint8_t *s=%r3' '#pragma cout int32_t c=%r4' \
    'c = (int32_t)__strlen(s);' 4
run_ptr_case memchr '         LGR   %r3,%r15
         AGHI  %r3,-256
         MVI   0(%r3),65
         MVI   1(%r3),66
         MVI   2(%r3),67
         MVI   3(%r3),68' \
    '#pragma cin uint8_t *s=%r3' '#pragma cout uint8_t *o=%r4' \
    'o = __memchr(s, 67, 4);' 67
run_case memchrno '         LGR   %r3,%r15
         AGHI  %r3,-256
         MVI   0(%r3),65
         MVI   1(%r3),66
         MVI   2(%r3),67
         MVI   3(%r3),68' \
    '#pragma cin uint8_t *s=%r3' '#pragma cout int32_t c=%r4' \
    'uint8_t *q = __memchr(s, 90, 4); c = (q == 0);' 1

# The byte shifts read the count from bits 1-4 of byte element 7 of the third
# operand (POP 22-31/22-32), that is (byte & 0x78) >> 3, so 0x20 in byte 7 is a
# shift of 4 bytes. The first version of the probe fed VREPIB 4, which puts the
# count in the low nibble and so asked for a shift of 0.
VSHIFT_SETUP="         LARL  %r3,VDATA
         BRCL  15,VSTART
         CNOP  0,16
VDATA    DC    XL16'80123456789ABCDEF0123456789ABCDE'
         DC    XL16'00000000000000200000000000000000'
         DS    0H
VSTART   DS    0H
         VL    %v0,0(%r3)
         VL    %v2,16(%r3)"
VSHIFT_WRONG="         LARL  %r3,VDATA
         BRCL  15,VSTART
         CNOP  0,16
VDATA    DC    XL16'80123456789ABCDEF0123456789ABCDE'
         DC    XL16'00000000000000040000000000000000'
         DS    0H
VSTART   DS    0H
         VL    %v0,0(%r3)
         VL    %v2,16(%r3)"
VSHIFT_CIN='#pragma cin __vector unsigned char a=%v0
#pragma cin __vector unsigned char n=%v2'
VSHIFT_ONLY_A='#pragma cin __vector unsigned char a=%v0'
VSHIFT_COUT='#pragma cout __vector unsigned char c=%v4
#pragma cout int32_t s=%r4'
VSHIFT_SCRATCH='#pragma cscratch %r0, %r1, %r5, %r6, %v6, %v8, %v10'
run_case vsrab "$VSHIFT_SETUP" "$VSHIFT_CIN" "$VSHIFT_COUT" \
    'c = __vec_srab(a, n);
s = __vec_extract_s4(c, 0);' 255 "$VSHIFT_SCRATCH"
run_case vsrlb "$VSHIFT_SETUP" "$VSHIFT_CIN" "$VSHIFT_COUT" \
    'c = __vec_srlb(a, n);
s = __vec_extract_s4(c, 1);' 86 "$VSHIFT_SCRATCH"
run_case vslb "$VSHIFT_SETUP" "$VSHIFT_CIN" "$VSHIFT_COUT" \
    'c = __vec_slb(a, n);
s = __vec_extract_s4(c, 0);' 222 "$VSHIFT_SCRATCH"
run_case vsrab_wrong_nibble "$VSHIFT_WRONG" "$VSHIFT_CIN" "$VSHIFT_COUT" \
    'c = __vec_srab(a, n);
s = __vec_extract_s4(c, 1);' 222 "$VSHIFT_SCRATCH"
run_case vsrab_splats "$VSHIFT_SETUP" "$VSHIFT_ONLY_A" "$VSHIFT_COUT" \
    'c = __vec_srab(a, __vec_splats_u4(0x20));
s = __vec_extract_s4(c, 0);' 255 "$VSHIFT_SCRATCH"

# runtime-size memcpy tail: the bytes past the requested length must stay
# untouched, and the last requested byte must be copied.
run_case memcpyguard '         LGR   %r2,%r15
         AGHI  %r2,-1200
         LGR   %r3,%r15
         AGHI  %r3,-900
         LHI   %r7,257' \
    '#pragma cin uint8_t *d=%r2, uint8_t *s=%r3, int32_t n=%r7' \
    '#pragma cout int32_t c=%r4' \
    '__memset(d, 238, 300); __memset(s, 17, 300); __memcpy(d, s, n); c = d[299] - d[256];' 221

# typed pointer arithmetic keeps the element type and a negative difference
# stays negative when compared as a 64-bit value.
run_case typedptrmul '' '' '#pragma cout int32_t c=%r4' \
    'int32_t x = 5; int32_t *p = &x; c = (int32_t)((p - 1) - (p - 2));' 1
run_case ptrdiffneg '' '' '#pragma cout int32_t c=%r4' \
    'int32_t x = 5; int32_t *p = &x; int32_t *q = p + 2; c = ((p - q) < 0) ? 1 : 2;' 1

# 16-byte values in a down-growing ctemp area are contiguous and correctly
# addressed through &local.
run_case longdoubledown '' '' '#pragma cout int32_t c=%r4' \
    'long double x = 1.5; x = x / 7.0; long double *p = (long double *)&x; c = (*p == x);' 1
run_case vectorlocal '' '' '#pragma cout int32_t c=%r4' \
    '__vector unsigned int v; v = __vec_splats_u4(0x12345678); c = __vec_extract_s4(v, 0) & 0xFF;' 120 \
    '#pragma cscratch %r0, %r1, %r5, %r6, %v6, %v8'

# do/while condition evaluation uses the floating compare, not the raw bits.
run_case dowhilefloat '' '' '#pragma cout int32_t c=%r4' \
    'float f = -0.0f; int32_t i = 0; do { i++; if (i >= 3) break; } while (f); c = i;' 1

# usual arithmetic conversions: a 64-bit unsigned operand makes the operation
# unsigned; integer conversions to float/double use the full 64 bits.
run_case mixedu64 '' '' '#pragma cout int32_t c=%r4' \
    'c = ((int64_t)-1 < (uint64_t)1);' 0
run_case u64todouble '' '' '#pragma cout int32_t c=%r4' \
    'uint64_t u = 1; double d = (double)u; c = (d > 0.5);' 1
run_case i64tofloat '' '' '#pragma cout int32_t c=%r4' \
    'int64_t v = 0x100000000; float f = (float)v; c = (f > 1.0f);' 1

# __facility must agree with a direct STFLE list at bits above 63 and at 255.
run_case facilityhigh '         LGR   %r8,%r15
         AGHI  %r8,-704
         XC    0(32,%r8),0(%r8)
         LGHI  %r0,3
         STFLE 0(%r8)' \
    '#pragma cin uint8_t *fac=%r8' '#pragma cout int32_t c=%r4' \
    'c = (__facility(0) == __facility_test(fac, 0)) + ((__facility(69) == __facility_test(fac, 69)) << 1) + ((__facility(129) == __facility_test(fac, 129)) << 2) + ((__facility(255) == __facility_test(fac, 255)) << 3);' 15

# __stfle stores exactly one doubleword and leaves the rest of the area alone.
run_case stfleguard '         LGR   %r2,%r15
         AGHI  %r2,-704
         MVI   8(%r2),238' \
    '#pragma cin uint8_t *area=%r2' '#pragma cout int32_t c=%r4' \
    'c = 7; c = __stfle(area); c = area[8];' 238

# the runnable Linux example in docs/examples
case_n=$((case_n + 1))
if "$z" -elf -o "$tmp/example.o" "$root/docs/examples/cblock-linux.za" >"$tmp/example.zerr" 2>&1 &&
   "$ld" -e START -o "$tmp/example.elf" "$tmp/example.o" >"$tmp/example.ld" 2>&1 &&
   [ "$("$qemu" "$tmp/example.elf" 2>/dev/null)" = "strlen=5 pos=2" ]; then
    echo "ok   example: strlen=5 pos=2"
else
    echo "FAIL example: docs/examples/cblock-linux.za"
    fail=$((fail + 1))
fi

echo "test_cblock_runtime: $((case_n - fail))/$case_n passed"
[ "$fail" -eq 0 ]
