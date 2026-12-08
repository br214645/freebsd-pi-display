function hex(s,    i,n) {
    n=0
    for (i=1;i<=length(s);i++)
        n=n*16+index("0123456789ABCDEF",toupper(substr(s,i,1)))-1
    return n
}

/^ENCODING / { code=$2 }
/^BBX / { valid=($2==8 && $3==16) }
/^BITMAP$/ { bitmap=1; row=0; next }
/^ENDCHAR$/ {
    if (bitmap && valid && row==16 && code>=32 && code<=126)
        found[code]=1
    bitmap=0
}

bitmap {
    if (valid && code>=32 && code<=126)
        pixels[code,row]=hex($1)
    row++
}

END {
    for (c=32;c<=126;c++)
        if (!found[c]) exit 1

    print "#ifndef OLED_FONTS_H"
    print "#define OLED_FONTS_H"
    print "/* Spleen 8x16 - see LICENSE.spleen */"
    print "static const unsigned char F8X16[1520] = {"

    for (c=32;c<=126;c++) {
        printf "    "
        for (page=0;page<2;page++) {
            for (x=0;x<8;x++) {
                v=0
                for (y=0;y<8;y++) {
                    r=pixels[c,page*8+y]
                    if (int(r/(2^(7-x)))%2)
                        v+=2^y
                }
                printf "0x%02x, ",v
            }
        }
        printf "\n"
    }
    print "};"
    print "#endif"
}
