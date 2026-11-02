{ lib, stdenv, cmake, ninja, qt6, source, iputils }:

stdenv.mkDerivation {
  pname = "lantern";
  version = builtins.elemAt (builtins.match ".*project\\(Lantern VERSION ([^ ]+) LANGUAGES.*"
    (builtins.readFile ../../CMakeLists.txt)) 0;
  src = lib.cleanSourceWith {
    src = source;
    filter = path: type:
      let name = baseNameOf path; in
      !(lib.hasInfix ".sync-conflict-" name)
      && !(builtins.elem name [ ".git" "build" "dist" "stage" "result" ])
      && !(lib.hasSuffix ".pkg.tar.zst" name)
      && !(lib.hasSuffix ".pkg.tar.xz" name);
  };
  postPatch = ''
    # Test doubles are generated at runtime, so patchShebangs cannot find them.
    substituteInPlace tests/scanner_test.cpp tests/ui_test.cpp \
      --replace-fail '#!/bin/sh' '#!${stdenv.shell}'
  '';
  nativeBuildInputs = [ cmake ninja qt6.wrapQtAppsHook ];
  buildInputs = [ qt6.qtbase qt6.qtwayland qt6.qtdeclarative ];
  cmakeFlags = [ "-DBUILD_TESTING=ON" ];
  doCheck = true;
  preCheck = ''
    export HOME="$TMPDIR/home"
    mkdir -p "$HOME"
    export TMPDIR=/tmp
    export QT_QPA_PLATFORM=offscreen
    export QT_QPA_PLATFORMTHEME=
    export QT_QUICK_CONTROLS_STYLE=Basic
    export QT_QUICK_BACKEND=software
    export QML2_IMPORT_PATH="${qt6.qtdeclarative}/lib/qt-6/qml"
  '';

  # Preserve NixOS's privileged ping wrapper when it is already on PATH.
  qtWrapperArgs = [ "--suffix" "PATH" ":" (lib.makeBinPath [ iputils ]) ];

  meta = {
    description = "IP scanner with hostnames and TCP ports";
    homepage = "https://github.com/seth-reee/Lantern";
    license = lib.licenses.mit;
    mainProgram = "lantern";
    platforms = [ "x86_64-linux" "aarch64-linux" ];
  };
}
