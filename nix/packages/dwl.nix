{
  lib,
  stdenv,
  fcft,
  installShellFiles,
  libdrm,
  libx11,
  libinput,
  libxcb,
  libxkbcommon,
  pixman,
  pkg-config,
  tllist,
  wayland,
  wayland-protocols,
  wayland-scanner,
  wlroots_0_20,
  libxcb-wm,
  xwayland,
  writeText,
  enableXWayland ? true,
  settings ? { },
  conf ? null,
  upstreamSrc ? ../../upstream/dwl,
}:

let
  dwlConfig = import ../lib/dwl-config.nix { inherit lib; };
  resolvedConf = if conf != null then conf else dwlConfig.renderConfig settings;
  configFile =
    if builtins.isPath resolvedConf || lib.isDerivation resolvedConf then
      resolvedConf
    else
      writeText "dwl-config.h" resolvedConf;
in
stdenv.mkDerivation {
  pname = "spread-dwl";
  version = "0.9";

  src = upstreamSrc;
  patches = import ../lib/patches.nix { inherit lib; } ../../patches/dwl;

  nativeBuildInputs = [
    installShellFiles
    pkg-config
    wayland-scanner
  ];

  buildInputs = [
    fcft
    libdrm
    libinput
    libxcb
    libxkbcommon
    pixman
    tllist
    wayland
    wayland-protocols
    wlroots_0_20
  ]
  ++ lib.optionals enableXWayland [
    libx11
    libxcb-wm
    xwayland
  ];

  preBuild = ''
    cp ${configFile} config.h
  '';

  postBuild = ''
    xml="$(pkg-config --variable=pkgdatadir wayland-protocols)/staging/ext-transient-seat/ext-transient-seat-v1.xml"
    vkxml="${wlroots_0_20.src}/protocol/virtual-keyboard-unstable-v1.xml"
    wayland-scanner client-header protocols/dwl-control-v1.xml dwl-control-client.h
    wayland-scanner client-header "$xml" transient-seat-client.h
    wayland-scanner private-code "$xml" transient-seat.c
    wayland-scanner client-header "$vkxml" virtual-keyboard-client.h
    wayland-scanner private-code "$vkxml" virtual-keyboard.c
    $CC -Wall -I. ${../../tools/dwlctl.c} dwl-control-v1-protocol.c transient-seat.c virtual-keyboard.c \
      $(pkg-config --cflags --libs wayland-client xkbcommon) -o dwlctl
  '';

  postInstall = ''
    install -Dm755 dwlctl "$out/bin/dwlctl"
  '';

  outputs = [
    "out"
    "man"
  ];

  makeFlags = [
    "PKG_CONFIG=${stdenv.cc.targetPrefix}pkg-config"
    "WAYLAND_SCANNER=wayland-scanner"
    "PREFIX=$(out)"
    "MANDIR=$(man)/share/man"
  ]
  ++ lib.optionals enableXWayland [
    ''XWAYLAND="-DXWAYLAND"''
    ''XLIBS="xcb xcb-icccm"''
  ];

  strictDeps = true;
  __structuredAttrs = true;

  passthru = {
    providedSessions = [ "dwl" ];
  };

  meta = {
    homepage = "https://codeberg.org/dwl/dwl";
    description = "Customized dwl build maintained from an ordered commit series";
    license = lib.licenses.gpl3Only;
    platforms = wayland.meta.platforms;
    mainProgram = "dwl";
  };
}
