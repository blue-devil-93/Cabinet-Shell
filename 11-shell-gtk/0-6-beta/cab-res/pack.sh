# Usage: ./pack_pngs_to_dll.sh icons.dll assets/*.png
# Generates resources.rc + resources.h from given PNGs and builds a DLL with helper API.
##bash pack.sh cab-res.dll *.png


if [ "$#" -lt 2 ]; then
echo "Usage: $0 <output.dll> <png...>" >&2
exit 1
fi


OUTDLL=$1; shift
RCFILE=resources.rc
HFILE=resources.h
OBJRC=resources.o
IMPLIB="lib${OUTDLL%.dll}.a"


# Create resources.rc and resources.h
: > "$RCFILE"
: > "$HFILE"
echo "// Auto-generated header for resource IDs" >> "$HFILE"
for f in "$@"; do
base=$(basename "$f")
name=${base%.*}
# Normalize to [A-Za-z0-9_] and uppercase for simple usage
norm=$(echo "$name" | tr '[:lower:]' '[:upper:]' | sed 's/[^A-Za-z0-9_]/_/g')
echo "$norm PNG \"$f\"" >> "$RCFILE"
echo "#define RES_${norm} \"${norm}\"" >> "$HFILE"
echo "added: $norm <- $f"
done


echo "Compiling resources..."
windres "$RCFILE" -O coff -o "$OBJRC"


echo "Building $OUTDLL ..."
# Build the helper DLL that exposes pngdll_load_pixbuf and contains the resources
gcc -shared -o "$OUTDLL" pngdll.c "$OBJRC" \
-Wl,--out-implib,"$IMPLIB" \
`pkg-config --cflags --libs gtk+-3.0 gdk-pixbuf-2.0` -lgdi32 -lole32


echo "Built $OUTDLL and $IMPLIB"