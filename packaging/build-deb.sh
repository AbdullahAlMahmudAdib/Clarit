#!/bin/sh
# Build the Clarit Debian package from the current build tree and release assets.
# Usage: packaging/build-deb.sh
set -eu

ROOT=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)
VERSION=1.0.2
DEB_VERSION=1.0.2-1
ARCH=amd64
DIST="$ROOT/dist"
ZIP="$DIST/clarit-companion-${VERSION}.zip"

mkdir -p "$DIST"

if [ ! -d "$ROOT/build" ]; then
    cmake -S "$ROOT" -B "$ROOT/build" -DCMAKE_BUILD_TYPE=Release
fi
cmake --build "$ROOT/build" --target clarit-engine clarit-ui -j2

# Companion extension ZIP (manifest at clarit-companion/manifest.json).
rm -f "$ZIP"
( cd "$ROOT/extension" && zip -q -r -X "$ZIP" clarit-companion )

STAGE=$(mktemp -d /tmp/opencode/clarit-deb.XXXXXX)
trap 'rm -rf "$STAGE"' EXIT

DESTDIR="$STAGE" cmake --install "$ROOT/build" --prefix /usr --strip >/dev/null

# Bundle OpenVINO runtime libraries next to the engine's install RPATH
# ($ORIGIN/../lib/clarit, i.e. /usr/lib/clarit).
OV_LIBS="$ROOT/.venv/lib/python3.14/site-packages/openvino/libs"
mkdir -p "$STAGE/usr/lib/clarit"
cp -a "$OV_LIBS"/*.so* "$STAGE/usr/lib/clarit/"

# Extra release documentation and companion ZIP.
DOC="$STAGE/usr/share/doc/clarit"
mkdir -p "$DOC"
cp "$ROOT/README.md" "$DOC/README.md"
cp "$ROOT"/docs/*.md "$DOC/"
rm -f "$DOC/final-release-report.md"
cp "$ROOT/LICENSE" "$ROOT/NOTICE" "$ROOT/THIRD-PARTY-NOTICES.txt" "$DOC/"
cp "$ROOT/licenses/OpenVINO-LICENSE.txt" "$DOC/"
if [ -f "$ROOT/docs/changelog.md" ]; then
    gzip -9 -n -c "$ROOT/docs/changelog.md" > "$DOC/changelog.gz"
fi
mkdir -p "$STAGE/usr/share/clarit"
cp "$ZIP" "$STAGE/usr/share/clarit/clarit-companion-${VERSION}.zip"

# Normalize permissions (package files are root-owned via dpkg-deb).
chmod 0755 "$STAGE"
find "$STAGE/usr" -type d -exec chmod 0755 {} +
find "$STAGE/usr" -type f -exec chmod 0644 {} +
chmod 0755 "$STAGE/usr/bin/clarit" "$STAGE/usr/bin/clarit-engine" "$STAGE/usr/bin/clarit-ui"

mkdir -p "$STAGE/DEBIAN"
cat > "$STAGE/DEBIAN/control" <<EOF
Package: clarit
Version: ${DEB_VERSION}
Section: video
Priority: optional
Architecture: ${ARCH}
Installed-Size: $(du -sk "$STAGE/usr" | cut -f1)
Depends: libc6, libstdc++6, libgcc-s1, libx11-6, libxext6, libglib2.0-0t64 | libglib2.0-0, libgtk-4-1, libadwaita-1-0, ocl-icd-libopencl1 | libopencl1
Recommends: intel-opencl-icd
Suggests: chromium | google-chrome-stable
Maintainer: Clarit Maintainers <maintainer@clarit.invalid>
Description: Real-time AI video enhancement for Linux browsers
 Clarit is the Linux port of the Lucid video enhancer. It reconstructs
 supported, unprotected 144p-480p SDR video in the browser using OpenVINO
 and OpenCL, preserving Lucid's panel layout, quality presets, tuning
 ranges, defaults and persisted settings keys. The package includes the
 clarit-engine service, the clarit-ui control panel, bundled model assets,
 OpenCL kernels, the Clarit Companion browser extension, icons and activation
 entries. User configuration and state are never modified by the package.
EOF

cat > "$STAGE/DEBIAN/postinst" <<'EOF'
#!/bin/sh
set -e
# Only refresh desktop caches on a real root install; do not touch user config.
if [ -z "${DPKG_ROOT:-}" ] || [ "${DPKG_ROOT:-}" = "/" ]; then
    if command -v gtk-update-icon-cache >/dev/null 2>&1; then
        gtk-update-icon-cache -q -t -f /usr/share/icons/hicolor >/dev/null 2>&1 || true
    fi
    if command -v update-desktop-database >/dev/null 2>&1; then
        update-desktop-database -q /usr/share/applications >/dev/null 2>&1 || true
    fi
fi
exit 0
EOF
chmod 0755 "$STAGE/DEBIAN/postinst"

OUT="$DIST/clarit_${DEB_VERSION}_${ARCH}.deb"
if dpkg-deb --help 2>&1 | grep -q -- '--root-owner-group'; then
    dpkg-deb --root-owner-group --build "$STAGE" "$OUT" >/dev/null
else
    fakeroot dpkg-deb --build "$STAGE" "$OUT" >/dev/null
fi
ln -f "$OUT" "$DIST/clarit.deb"
echo "built $OUT ($(du -h "$OUT" | cut -f1)); hardlink $DIST/clarit.deb"
echo "built $ZIP ($(du -h "$ZIP" | cut -f1))"
(cd "$DIST" && sha256sum "clarit_${DEB_VERSION}_${ARCH}.deb" clarit.deb "clarit-companion-${VERSION}.zip" > SHA256SUMS)
echo "wrote $DIST/SHA256SUMS"
